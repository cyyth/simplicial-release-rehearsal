#include <catch2/catch_test_macros.hpp>

#include "../toolkit/src/base/series_shared.hpp"

using paperboat::toolkit::SeriesOutside;
using paperboat::toolkit::table_at;

TEST_CASE("Series table outside modes") {
  const std::vector<double> t{0, 1, 2}, v{0, 2, 6};
  REQUIRE(table_at(t, v, false, -1, SeriesOutside::Extrapolate) == -2);
  REQUIRE(table_at(t, v, false, 3, SeriesOutside::Hold, SeriesOutside::Extrapolate) == 10);
  REQUIRE(table_at(t, v, false, 3, SeriesOutside::Hold, SeriesOutside::Zero) == 0);
  REQUIRE(table_at(t, v, false, 2.5, SeriesOutside::Hold, SeriesOutside::Repeat) == 1);
  REQUIRE(table_at(t, v, true, 3, SeriesOutside::Hold, SeriesOutside::Extrapolate) == 6);
  const std::vector<double> te{0, 0, 1}, ve{1, 2, 3};
  REQUIRE(table_at(te, ve, false, 0) == 1);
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
