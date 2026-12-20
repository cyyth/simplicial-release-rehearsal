#pragma once

#include <algorithm>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace paperboat::toolkit {

enum class SeriesOutside { Hold, Zero, Extrapolate, Repeat };

enum class TableUse { Series, SystemInput };

namespace detail {

template <std::size_t N>
inline std::bitset<N> subtract(const std::bitset<N>& a, const std::bitset<N>& b) {
  // A zero minus one generates a borrow. Equal bits propagate one.
  // Double the group width at each step to cross long runs of equal bits.
  auto borrow = ~a & b;
  auto propagate = ~(a ^ b);
  for (std::size_t width = 1; width < N; width *= 2) {
    borrow |= propagate & (borrow << width);
    propagate &= propagate << width;
  }
  return a ^ b ^ (borrow << 1);
}

template <std::size_t N>
inline std::bitset<N> binary64_units(double x) {
  using Bits = std::bitset<N>;
  // nan-ok: the overflow paths check every input for finiteness before converting to integer units.
  const auto bits = std::bit_cast<std::uint64_t>(x);
  const auto exponent = static_cast<std::size_t>((bits >> 52) & 2047);
  Bits magnitude(bits & ((1ULL << 52) - 1));
  if (exponent) {
    magnitude.set(52);
    magnitude <<= exponent - 1;
  }
  return x < 0 ? subtract(Bits{}, magnitude) : magnitude;
}

// A finite magnitude takes 2098 bits in units of the least subnormal.
// Leave room for a difference, one division shift and a sign bit.
inline double wrap_large_time(double t, double first, double last) {
  using Bits = std::bitset<2101>;
  auto units = binary64_units<2101>;
  const auto a = units(first), b = units(last), q = units(t);
  const bool left = t < first;
  auto distance = left ? subtract(a, q) : subtract(q, a);
  const auto period = subtract(b, a);
  // Binary long division of the absolute offset by the positive period.
  auto step = period;
  constexpr auto sign = Bits{}.size() - 1;
  while (!subtract(distance, step)[sign]) step <<= 1;
  while (step != period) {
    step >>= 1;
    auto rest = subtract(distance, step);
    if (!rest[sign]) distance = rest;
  }
  if (distance.none()) return first;
  // A negative offset wraps backwards from the last sample.
  auto result = left ? subtract(b, distance) : subtract(a, subtract({}, distance));
  const bool negative = result[sign];
  if (negative) result = subtract({}, result);
  // Keep the leading 54 bits and fold all remaining bits into one sticky
  // bit so the integer-to-double conversion rounds ties to even.
  std::size_t shift = 0;
  for (std::size_t n = std::bit_floor(sign); n; n >>= 1) {
    if ((result >> (shift + n + 53)).any()) shift += n;
  }
  const bool sticky = (result << (result.size() - shift)).any();
  const auto top = ((result >> shift).to_ullong() << 1) | sticky;
  const double rounded = std::ldexp(static_cast<double>(top), static_cast<int>(shift) - 1075);
  return negative ? -rounded : rounded;
}

// For finite inputs whose ordinary calculation overflows, compute
// ((t - a) * y1 - (t - b) * y0) / (b - a) exactly in units of 2^-1074.
// Products need twice the binary64 range plus room for differences and sign.
inline double large_linear(double a, double b, double y0, double y1, double t) {
  using Bits = std::bitset<4200>;
  constexpr auto sign = Bits{}.size() - 1;
  auto units = binary64_units<4200>;
  auto product = [&](const Bits& distance, double value) {
    const auto magnitude = units(std::abs(value));
    Bits result;
    for (std::size_t i = 0; i < 2098; ++i) {
      // a + b = ~(~a - b) in two's complement.
      if (magnitude[i]) result = ~subtract(~result, distance << i);
    }
    return value < 0 ? subtract(Bits{}, result) : result;
  };
  const auto left = units(a), right = units(b), query = units(t);
  const auto denominator = subtract(right, left);
  auto numerator = subtract(product(subtract(query, left), y1), product(subtract(query, right), y0));
  const bool negative = numerator[sign];
  if (negative) numerator = subtract(Bits{}, numerator);

  // Locate the leading quotient bit, then divide only for the 53 significant
  // bits. A subnormal stops at unit precision. The remainder decides ties.
  std::size_t high = 0;
  for (std::size_t step = 2048; step; step >>= 1) {
    if (high + step <= 2098 && !subtract(numerator, denominator << (high + step))[sign]) high += step;
  }
  if (high == 2098) return negative ? -INFINITY : INFINITY;
  const auto low = high > 52 ? high - 52 : 0;
  std::uint64_t significand = 0;
  for (auto i = high + 1; i > low; --i) {
    significand <<= 1;
    auto rest = subtract(numerator, denominator << (i - 1));
    if (!rest[sign]) {
      numerator = rest;
      ++significand;
    }
  }
  const auto half = subtract(numerator << 1, denominator << low);
  if (!half[sign] && (half.any() || (significand & 1))) ++significand;
  const double rounded = std::ldexp(static_cast<double>(significand), static_cast<int>(low) - 1074);
  return negative ? -rounded : rounded;
}

inline double series_linear(double a, double b, double y0, double y1, double t) {
  const double span = b - a;
  const bool after = t > b;
  const double result = (after ? y1 : y0) + (t - (after ? b : a)) * (y1 - y0) / span;
  if (std::isfinite(result) && std::isfinite(span)) return result;
  if (std::isfinite(a) && std::isfinite(b) && std::isfinite(t)) {
    if (std::isfinite(y0) && std::isfinite(y1)) return large_linear(a, b, y0, y1, t);
    if (std::isinf(span) && t > a && t < b) {
      const double fraction = (t / 2 - a / 2) / (b / 2 - a / 2);
      return y0 + fraction * (y1 - y0);
    }
  }
  return result;
}

}  // namespace detail

// Times are nondecreasing and values have the same size as times.
template <TableUse use = TableUse::Series>
inline double table_at(const std::vector<double>& ts, const std::vector<double>& values, bool hold, double t,
                       SeriesOutside before = SeriesOutside::Hold, SeriesOutside after = SeriesOutside::Hold) {
  if (ts.empty()) return 0.0;
  if constexpr (use == TableUse::SystemInput) {
    if (!(t > ts.front())) return values.front();
  } else if (t < ts.front() || t > ts.back()) {
    const bool left = t < ts.front();
    const auto mode = left ? before : after;
    if (mode == SeriesOutside::Zero) return 0.0;
    if (mode == SeriesOutside::Hold) return left ? values.front() : values.back();
    if (mode == SeriesOutside::Extrapolate) {
      if (!hold && ts.size() >= 2) {
        const std::size_t a = left ? 0 : ts.size() - 2;
        const std::size_t b = a + 1;
        if (ts[b] > ts[a]) {
          return detail::series_linear(ts[a], ts[b], values[a], values[b], t);
        }
      }
      return left ? values.front() : values.back();
    }
    if (ts.front() == ts.back()) return left ? values.front() : values.back();
    if (!std::isfinite(t)) throw std::invalid_argument("cannot repeat a non-finite time");
    if (!std::isfinite(ts.front()) || !std::isfinite(ts.back()))
      throw std::invalid_argument("repeat requires finite time endpoints");
    const double span = ts.back() - ts.front();
    const double offset = t - ts.front();
    if (!std::isfinite(span) || !std::isfinite(offset)) {
      t = detail::wrap_large_time(t, ts.front(), ts.back());
    } else {
      double remainder = std::fmod(offset, span);
      if (remainder < 0) remainder += span;
      t = ts.front() + remainder;
    }
    if (t >= ts.back()) t = ts.front();
  }
  if (std::isnan(t)) return values.front();
  if (t >= ts.back()) return values.back();
  const auto k = static_cast<std::size_t>(std::upper_bound(ts.begin(), ts.end(), t) - ts.begin()) - 1;
  if (hold) return values[k];
  // System inputs retain their original arithmetic, even at an interior knot.
  if constexpr (use == TableUse::Series) {
    if (t == ts[k]) return values[k];
    return detail::series_linear(ts[k], ts[k + 1], values[k], values[k + 1], t);
  }
  return values[k] + (t - ts[k]) * (values[k + 1] - values[k]) / (ts[k + 1] - ts[k]);
}

}  // namespace paperboat::toolkit
