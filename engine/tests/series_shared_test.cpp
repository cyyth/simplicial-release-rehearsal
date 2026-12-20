#include <catch2/catch_test_macros.hpp>

#include "../toolkit/src/base/series_shared.hpp"

using paperboat::toolkit::SeriesOutside;
using paperboat::toolkit::table_at;
using paperboat::toolkit::TableUse;

TEST_CASE("Series table outside modes") {
  const std::vector<double> t{0, 1, 2}, v{0, 2, 6};
  REQUIRE(table_at(t, v, false, -1, SeriesOutside::Extrapolate) == -2);
  REQUIRE(table_at(t, v, false, 3, SeriesOutside::Hold, SeriesOutside::Extrapolate) == 10);
  REQUIRE(table_at(t, v, false, 3, SeriesOutside::Hold, SeriesOutside::Zero) == 0);
  REQUIRE(table_at(t, v, false, 2.5, SeriesOutside::Hold, SeriesOutside::Repeat) == 1);
  REQUIRE(table_at(t, v, true, 3, SeriesOutside::Hold, SeriesOutside::Extrapolate) == 6);
  const std::vector<double> te{0, 0, 1}, ve{1, 2, 3};
  REQUIRE(table_at(te, ve, false, std::nextafter(0., -1.)) == 1);
  REQUIRE(table_at(te, ve, false, 0) == 2);
  REQUIRE(table_at(te, ve, false, 2, SeriesOutside::Hold, SeriesOutside::Repeat) == 2);
  REQUIRE(table_at(te, ve, false, -1, SeriesOutside::Extrapolate) == 1);
}

TEST_CASE("Series table event and boundary rules") {
  const std::vector<double> t{0, 1, 1, 2, 2}, v{0, 2, 4, 6, 8};
  REQUIRE(table_at(t, v, false, 0.5) == 1);
  REQUIRE(table_at(t, v, true, 0.5) == 0);
  REQUIRE(table_at(t, v, false, 1) == 4);
  REQUIRE(table_at(t, v, true, 1) == 4);
  REQUIRE(table_at(t, v, false, 2) == 8);
  REQUIRE(table_at(t, v, false, 3, SeriesOutside::Hold, SeriesOutside::Extrapolate) == 8);
  REQUIRE(table_at(t, v, false, -0.5, SeriesOutside::Zero) == 0);
  REQUIRE(table_at(t, v, false, -0.5, SeriesOutside::Repeat) == 5);
  REQUIRE(table_at(t, v, false, 4, SeriesOutside::Hold, SeriesOutside::Repeat) == 0);
  REQUIRE(table_at({}, {}, false, 1) == 0);
  REQUIRE(table_at({1}, {3}, false, 2, SeriesOutside::Hold, SeriesOutside::Repeat) == 3);
}

TEST_CASE("Series table mode examples") {
  const std::vector<double> t{0, 1, 3}, v{2, 4, 10};
  REQUIRE(table_at(t, v, false, -0.1, SeriesOutside::Zero) == 0);
  REQUIRE(table_at(t, v, false, 3, SeriesOutside::Hold, SeriesOutside::Zero) == 10);
  REQUIRE(table_at(t, v, false, -2.5, SeriesOutside::Extrapolate) == -3);
  REQUIRE(table_at(t, v, false, 4, SeriesOutside::Hold, SeriesOutside::Extrapolate) == 13);
  REQUIRE(table_at(t, v, false, 3.5, SeriesOutside::Hold, SeriesOutside::Repeat) == 3);
  REQUIRE(table_at(t, v, false, 6, SeriesOutside::Hold, SeriesOutside::Repeat) == 2);
  REQUIRE(table_at(t, v, false, -1, SeriesOutside::Repeat) == 7);
}

TEST_CASE("Series exact samples retain their bits independently of the next row") {
  const std::vector<double> t{0, 1, 2};
  const auto payload = std::bit_cast<double>(std::uint64_t{0x7ff8000000000123});
  for (const auto& y : std::vector<std::vector<double>>{
           {1, -0., 2}, {1, -1e308, 1e308}, {1, 2, NAN}, {1, 2, INFINITY}, {1, payload, INFINITY}}) {
    for (double q : {1., 3., -1.}) {
      const auto v = table_at(t, y, false, q, SeriesOutside::Repeat, SeriesOutside::Repeat);
      CHECK(std::bit_cast<std::uint64_t>(v) == std::bit_cast<std::uint64_t>(y[1]));
    }
  }

  // Existing system runs keep the interior arithmetic, including 0 * infinity.
  CHECK_FALSE(std::signbit(table_at<TableUse::SystemInput>(t, {1, -0., 2}, false, 1)));
  CHECK(std::isnan(table_at<TableUse::SystemInput>(t, {1, -1e308, 1e308}, false, 1)));
  CHECK(std::isnan(table_at<TableUse::SystemInput>(t, {1, 2, INFINITY}, false, 1)));
  CHECK(std::signbit(table_at<TableUse::SystemInput>(t, {1, -0., 2}, true, 1)));
  CHECK(table_at<TableUse::SystemInput>({NAN}, {7}, false, 2) == 7);
}

TEST_CASE("Series event lookup uses numeric time order at either sign of zero") {
  for (bool hold : {false, true}) {
    for (double zero : {-0., 0.}) {
      const std::vector<double> t{-1, zero, -zero, 1}, y{1, 2, 4, 8};
      CHECK(table_at({-1, zero, 1}, {1, 2, 3}, hold, -zero) == 2);
      CHECK(table_at(t, y, hold, std::nextafter(zero, -1.)) == (hold ? 1 : 2));
      CHECK(table_at(t, y, hold, -zero) == 4);
      CHECK(table_at(t, y, hold, std::nextafter(zero, 1.)) == 4);
      CHECK(table_at(t, y, hold, 2, SeriesOutside::Hold, SeriesOutside::Repeat) == 4);
      CHECK(table_at({zero, zero, 1}, {1, 2, 3}, hold, -zero) == 2);
      CHECK(table_at({zero, zero, 1}, {1, 2, 3}, hold, -1, SeriesOutside::Repeat) == 2);
    }
  }
}

TEST_CASE("Series repeat reduces overflowing finite differences before lookup") {
  constexpr double h = 0x1p1023;
  auto repeat = [](double a, double b, double q) {
    return table_at({a, b}, {0, 1}, false, q, SeriesOutside::Repeat, SeriesOutside::Repeat);
  };
  CHECK(repeat(-h, -h / 4, h) == 2. / 3);
  CHECK(repeat(h, 1.75 * h, -h) == 1. / 3);
  CHECK(repeat(-h, -h / 2, h) == 0);
  CHECK(repeat(h, 1.5 * h, -h) == 0);
  // A rounded span would lose the tiny endpoint and miss the event at -1.
  CHECK(table_at({-h, -1, -1, 1}, {0, 1, 2, 3}, false, h, SeriesOutside::Hold, SeriesOutside::Repeat) == 2);
  // The small endpoint also decides which way a halfway sum rounds.
  const double knot = std::nextafter(-1.25 * h, 0.);
  CHECK(table_at({-1.75 * h, knot, knot, -1}, {1, 2, 4, 8}, true, std::nextafter(h / 2, h), SeriesOutside::Hold,
                 SeriesOutside::Repeat) == 4);
  CHECK(repeat(-h, h, 0) == 0.5);
  CHECK(repeat(-h, h, 1.5 * h) == 0.25);
  CHECK(repeat(-h, h, -1.5 * h) == 0.75);
  for (double q : {h, -h}) {
    const std::vector<double> t =
        q > 0 ? std::vector<double>{-h, -h / 2, -h / 2, -h / 4} : std::vector<double>{h, 1.25 * h, 1.25 * h, 1.75 * h};
    auto held = [&](double x) {
      return table_at(t, {0, 1, 2, 3}, true, x, SeriesOutside::Repeat, SeriesOutside::Repeat);
    };
    CHECK(held(std::nextafter(q, -INFINITY)) == 0);
    CHECK(held(q) == 2);
    CHECK(held(std::nextafter(q, INFINITY)) == 2);
    CHECK(table_at({t.front(), t.back()}, {0, 1}, true, q, SeriesOutside::Repeat, SeriesOutside::Repeat) == 0);
  }
}
