#include <cmath>
#include <cstddef>
#include <string_view>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/path_data.hpp"
#include "test_framework.hpp"

namespace {

using ofd::PathSeg;

std::vector<PathSeg> parse(const char* data) { return ofd::parse_path_data(std::string_view(data)); }

// Arc control points are computed in double from float inputs, so they are compared
// within a hair of the exact value. A point the data commands the path to reach is
// snapped to that value and stays exact.
bool near(float actual, float expected, float tolerance = 1e-4f) {
  return std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <=
         static_cast<double>(tolerance);
}

std::size_t count(const std::vector<PathSeg>& segs, PathSeg::Kind kind) {
  std::size_t total = 0;
  for (const PathSeg& seg : segs) {
    if (seg.kind == kind) {
      ++total;
    }
  }
  return total;
}

}  // namespace

TEST(path_data_move_line_close) {
  const std::vector<PathSeg> segs = parse("M 10 20 L 30 40 Z");
  REQUIRE(segs.size() == std::size_t{3});
  CHECK_EQ(segs[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(segs[0].x[0], 10.0f);
  CHECK_EQ(segs[0].x[1], 20.0f);
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[1].x[0], 30.0f);
  CHECK_EQ(segs[1].x[1], 40.0f);
  CHECK_EQ(segs[2].kind, PathSeg::Kind::Close);

  // After a MoveTo, further coordinate pairs are LineTos (SVG/OFD convention), and a new
  // subpath may follow a Close directly.
  const std::vector<PathSeg> implicit = parse("M 10 20 30 40 Z M 1 2");
  REQUIRE(implicit.size() == std::size_t{4});
  CHECK_EQ(implicit[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(implicit[0].x[0], 10.0f);
  CHECK_EQ(implicit[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(implicit[1].x[0], 30.0f);
  CHECK_EQ(implicit[1].x[1], 40.0f);
  CHECK_EQ(implicit[2].kind, PathSeg::Kind::Close);
  CHECK_EQ(implicit[3].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(implicit[3].x[0], 1.0f);
  CHECK_EQ(implicit[3].x[1], 2.0f);
}

TEST(path_data_cubic_chain) {
  // Repeated parameter groups belong to the operator that is still open.
  const std::vector<PathSeg> segs = parse("M 0 0 C 1 2 3 4 5 6 7 8 9 10 11 12");
  REQUIRE(segs.size() == std::size_t{3});
  CHECK_EQ(segs[1].kind, PathSeg::Kind::CubicTo);
  CHECK_EQ(segs[1].x[0], 1.0f);
  CHECK_EQ(segs[1].x[1], 2.0f);
  CHECK_EQ(segs[1].x[2], 3.0f);
  CHECK_EQ(segs[1].x[3], 4.0f);
  CHECK_EQ(segs[1].x[4], 5.0f);
  CHECK_EQ(segs[1].x[5], 6.0f);
  CHECK_EQ(segs[2].kind, PathSeg::Kind::CubicTo);
  CHECK_EQ(segs[2].x[0], 7.0f);
  CHECK_EQ(segs[2].x[4], 11.0f);
  CHECK_EQ(segs[2].x[5], 12.0f);

  // `B` is the same cubic curve in OFD's spelling.
  const std::vector<PathSeg> shorthand = parse("M 0 0 B 1 2 3 4 5 6");
  REQUIRE(shorthand.size() == std::size_t{2});
  CHECK_EQ(shorthand[1].kind, PathSeg::Kind::CubicTo);
  CHECK_EQ(shorthand[1].x[0], 1.0f);
  CHECK_EQ(shorthand[1].x[1], 2.0f);
  CHECK_EQ(shorthand[1].x[2], 3.0f);
  CHECK_EQ(shorthand[1].x[3], 4.0f);
  CHECK_EQ(shorthand[1].x[4], 5.0f);
  CHECK_EQ(shorthand[1].x[5], 6.0f);
}

TEST(path_data_arc_approximated) {
  // A half turn is two quarter-turn cubics, and the arc ends exactly where the data
  // commands it to.
  const std::vector<PathSeg> half = parse("M 0 0 A 5 5 0 0 1 10 0");
  REQUIRE(half.size() == std::size_t{3});
  CHECK_EQ(half[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(count(half, PathSeg::Kind::CubicTo), std::size_t{2});
  // No single cubic may cover more than a quarter turn: the first one stops at the top
  // of the arc, (5, -5), rather than at the end point.
  CHECK(near(half[1].x[4], 5.0f));
  CHECK(near(half[1].x[5], -5.0f));
  CHECK_EQ(half[2].x[4], 10.0f);
  CHECK_EQ(half[2].x[5], 0.0f);

  // A quarter turn is a single cubic.
  const std::vector<PathSeg> quarter = parse("M 0 0 A 5 5 0 0 1 5 5");
  REQUIRE(quarter.size() == std::size_t{2});
  CHECK_EQ(count(quarter, PathSeg::Kind::CubicTo), std::size_t{1});
  CHECK_EQ(quarter[1].x[4], 5.0f);
  CHECK_EQ(quarter[1].x[5], 5.0f);
  // Halfway along, that cubic is on the circle: this quarter arc runs about (0, 5), so its
  // midpoint is 5 * (cos 45, sin 45) around it. The standard Bezier approximation of a
  // quarter circle is off by about 1e-3 of the radius, so the check allows 1e-2.
  const PathSeg& curve = quarter[1];
  const float mid_x = (3.0f * curve.x[0] + 3.0f * curve.x[2] + curve.x[4]) / 8.0f;
  const float mid_y = (3.0f * curve.x[1] + 3.0f * curve.x[3] + curve.x[5]) / 8.0f;
  CHECK(near(mid_x, 3.535534f, 1e-2f));
  CHECK(near(mid_y, 1.464466f, 1e-2f));

  // A zero radius is a straight line to the end point.
  const std::vector<PathSeg> flat = parse("M 0 0 A 0 5 0 0 1 10 0");
  REQUIRE(flat.size() == std::size_t{2});
  CHECK_EQ(flat[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(flat[1].x[0], 10.0f);
  CHECK_EQ(flat[1].x[1], 0.0f);
}

TEST(path_data_ignores_unknown_operator) {
  // X and Q are not implemented: each is dropped together with the numbers that follow
  // it, and the segments around them survive.
  const std::vector<PathSeg> segs = parse("M 0 0 X 1 2 L 10 0 Q 3 4 5 6 Z");
  REQUIRE(segs.size() == std::size_t{3});
  CHECK_EQ(segs[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[1].x[0], 10.0f);
  CHECK_EQ(segs[1].x[1], 0.0f);
  CHECK_EQ(segs[2].kind, PathSeg::Kind::Close);
}

TEST(path_data_rejects_odd_parameter_count) {
  // A group with fewer numbers than its operator needs is dropped whole.
  CHECK(parse("M 10").empty());
  CHECK_EQ(parse("M 0 0 L 10").size(), std::size_t{1});
  CHECK_EQ(parse("M 0 0 C 1 2 3 4 5").size(), std::size_t{1});
  CHECK_EQ(parse("M 0 0 A 5 5 0 0 1 10").size(), std::size_t{1});
  // ... including a group cut short by the next operator, which then starts on its own.
  const std::vector<PathSeg> interrupted = parse("M 0 0 L 10 V 20");
  REQUIRE(interrupted.size() == std::size_t{2});
  CHECK_EQ(interrupted[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(interrupted[1].x[0], 0.0f);
  CHECK_EQ(interrupted[1].x[1], 20.0f);
  // Numbers left over after a full group start another group; a lone one is dropped.
  CHECK_EQ(parse("M 0 0 L 10 20 30").size(), std::size_t{2});
}

TEST(path_data_horizontal_vertical_lines) {
  const std::vector<PathSeg> segs = parse("M 5 5 H 15 V 25");
  REQUIRE(segs.size() == std::size_t{3});
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[1].x[0], 15.0f);
  CHECK_EQ(segs[1].x[1], 5.0f);
  CHECK_EQ(segs[2].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[2].x[0], 15.0f);
  CHECK_EQ(segs[2].x[1], 25.0f);
}

TEST(path_data_compact_negative_numbers) {
  // A sign starts a number, so no separator is needed between two of them.
  const std::vector<PathSeg> segs = parse("M10-20L30-40");
  REQUIRE(segs.size() == std::size_t{2});
  CHECK_EQ(segs[0].x[0], 10.0f);
  CHECK_EQ(segs[0].x[1], -20.0f);
  CHECK_EQ(segs[1].x[0], 30.0f);
  CHECK_EQ(segs[1].x[1], -40.0f);
}

TEST(path_data_skips_garbage) {
  // Stray characters and numbers with no operator waiting for them cost themselves only.
  const std::vector<PathSeg> segs = parse("M 0 0 # 1 L 10 0 % %");
  REQUIRE(segs.size() == std::size_t{2});
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[1].x[0], 10.0f);
  CHECK_EQ(segs[1].x[1], 0.0f);
}

TEST(path_data_empty_input_is_empty) {
  CHECK(parse("").empty());
  CHECK(parse("   \t\r\n").empty());
  CHECK(parse("Z").size() == std::size_t{1});
}
