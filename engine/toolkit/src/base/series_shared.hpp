#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace paperboat::toolkit {

enum class SeriesOutside { Hold, Zero, Extrapolate, Repeat };

// Times are nondecreasing and values have the same size as times.
inline double table_at(const std::vector<double>& ts, const std::vector<double>& values, bool hold, double t,
                       SeriesOutside before = SeriesOutside::Hold, SeriesOutside after = SeriesOutside::Hold) {
  if (ts.empty()) return 0.0;
  if (std::isnan(t)) return values.front();
  if (t < ts.front() || t > ts.back()) {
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
    double remainder = std::fmod(t - ts.front(), span);
    if (remainder < 0) remainder += span;
    t = ts.front() + remainder;
    if (t >= ts.back()) t = ts.front();
  }
  if (!(t > ts.front())) return values.front();
  if (t >= ts.back()) return values.back();
  const auto k = static_cast<std::size_t>(std::upper_bound(ts.begin(), ts.end(), t) - ts.begin()) - 1;
  if (hold) return values[k];
  return values[k] + (t - ts[k]) * (values[k + 1] - values[k]) / (ts[k + 1] - ts[k]);
}

}  // namespace paperboat::toolkit
