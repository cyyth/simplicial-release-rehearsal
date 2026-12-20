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

// A finite query and endpoints can still overflow when subtracted. Only on
// that path, reduce the exact binary64 times in units of the least subnormal.
// A finite magnitude takes 2098 bits. Leave room for a difference, one
// division shift and a sign bit. Round once, after translating back.
inline double wrap_large_time(double t, double first, double last) {
  using Bits = std::bitset<2101>;
  auto subtract = [](Bits a, Bits b) {
    while (b.any()) {
      const auto borrow = ~a & b;
      a ^= b;
      b = borrow << 1;
    }
    return a;
  };
  auto units = [&](double x) {
    // nan-ok: table_at checks that the repeat query and both endpoints are finite before reducing them.
    const auto bits = std::bit_cast<std::uint64_t>(x);
    const auto exponent = static_cast<std::size_t>((bits >> 52) & 2047);
    Bits magnitude(bits & ((1ULL << 52) - 1));
    if (exponent) {
      magnitude.set(52);
      magnitude <<= exponent - 1;
    }
    return x < 0 ? subtract({}, magnitude) : magnitude;
  };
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
          return left ? values[a] + (t - ts[a]) * (values[b] - values[a]) / (ts[b] - ts[a])
                      : values[b] + (t - ts[b]) * (values[b] - values[a]) / (ts[b] - ts[a]);
        }
      }
      return left ? values.front() : values.back();
    }
    if (ts.front() == ts.back()) return left ? values.front() : values.back();
    if (!std::isfinite(t)) throw std::invalid_argument("cannot repeat a non-finite time");
    const double span = ts.back() - ts.front();
    const double offset = t - ts.front();
    if ((!std::isfinite(span) || !std::isfinite(offset)) && std::isfinite(ts.front()) && std::isfinite(ts.back())) {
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
    if (std::isinf(ts[k + 1] - ts[k]) && std::isfinite(ts[k]) && std::isfinite(ts[k + 1])) {
      const double fraction = (t / 2 - ts[k] / 2) / (ts[k + 1] / 2 - ts[k] / 2);
      return values[k] + fraction * (values[k + 1] - values[k]);
    }
  }
  return values[k] + (t - ts[k]) * (values[k + 1] - values[k]) / (ts[k + 1] - ts[k]);
}

}  // namespace paperboat::toolkit
