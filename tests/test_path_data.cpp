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

// Two segment chains agree segment by segment, coordinate by coordinate.
bool same_segments(const std::vector<PathSeg>& actual, const std::vector<PathSeg>& expected) {
  if (actual.size() != expected.size()) {
    return false;
  }
  for (std::size_t index = 0; index < actual.size(); ++index) {
    if (actual[index].kind != expected[index].kind) {
      return false;
    }
    for (int coordinate = 0; coordinate < 6; ++coordinate) {
      if (actual[index].x[coordinate] != expected[index].x[coordinate]) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

// OFD's `C` closes the subpath -- it is not a cubic curve, which is `B` -- and it carries no
// numbers. A document that ends a rounded rectangle with it gets its closing edge back; read as
// a cubic with six operands the close was dropped, and the last edge of every such shape was
// never drawn.
TEST(path_data_c_closes_the_subpath) {
  const std::vector<PathSeg> segs = parse("M 0 0 L 10 0 L 10 10 C");
  REQUIRE(segs.size() == std::size_t{4});
  CHECK_EQ(segs[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[2].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[3].kind, PathSeg::Kind::Close);

  // Each `C` closes the subpath open at the time, and a later move starts a new one.
  const std::vector<PathSeg> two = parse("M 0 0 L 1 1 C M 5 5 L 6 6 C");
  REQUIRE(two.size() == std::size_t{6});
  CHECK_EQ(two[2].kind, PathSeg::Kind::Close);
  CHECK_EQ(two[3].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(two[5].kind, PathSeg::Kind::Close);

}

// `Q` is a quadratic curve: one control point and the end point. A real manual sets 882 of
// them, and dropping them left holes in the shapes that carry them.
TEST(path_data_q_is_a_quadratic_curve) {
  const std::vector<PathSeg> segs = parse("M 0 0 Q 5 10 10 0");
  REQUIRE(segs.size() == std::size_t{2});
  CHECK_EQ(segs[1].kind, PathSeg::Kind::CubicTo);
  // Degree-elevated: c1 = p0 + 2/3(c - p0), c2 = p1 + 2/3(c - p1).
  CHECK(near(segs[1].x[0], 10.0f / 3.0f));
  CHECK(near(segs[1].x[1], 20.0f / 3.0f));
  CHECK(near(segs[1].x[2], 20.0f / 3.0f));
  CHECK(near(segs[1].x[3], 20.0f / 3.0f));
  CHECK_EQ(segs[1].x[4], 10.0f);
  CHECK_EQ(segs[1].x[5], 0.0f);
}

// `S` is the start point some generators write where others write `M`: a document's rule line
// opens with `S 0 0 L 156 0 C`. Read as an unknown operator, the line lost its start -- and a
// path with no MoveTo is a path a rasteriser draws nothing for.
TEST(path_data_s_starts_a_subpath) {
  const std::vector<PathSeg> segs = parse("S 0 0 L 156 0 C");
  REQUIRE(segs.size() == std::size_t{3});
  CHECK_EQ(segs[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(segs[0].x[0], 0.0f);
  CHECK_EQ(segs[0].x[1], 0.0f);
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[1].x[0], 156.0f);
  CHECK_EQ(segs[2].kind, PathSeg::Kind::Close);
}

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
  const std::vector<PathSeg> segs = parse("M 0 0 B 1 2 3 4 5 6 7 8 9 10 11 12");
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
  // An operator this build does not implement -- `X` here -- is dropped together with the
  // numbers that follow it, and the segments around it survive.
  const std::vector<PathSeg> segs = parse("M 0 0 X 1 2 L 10 0 Z");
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
  CHECK_EQ(parse("M 0 0 B 1 2 3 4 5").size(), std::size_t{1});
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

TEST(path_data_current_point_after_close) {
  // A Close puts the pen back on the subpath's start, so a horizontal line after it runs
  // from where the subpath began, not from the point the closed loop ended on.
  const std::vector<PathSeg> segs = parse("M 10 10 L 20 30 Z H 5 V 7");
  REQUIRE(segs.size() == std::size_t{5});
  CHECK_EQ(segs[2].kind, PathSeg::Kind::Close);
  CHECK_EQ(segs[3].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[3].x[0], 5.0f);
  CHECK_EQ(segs[3].x[1], 10.0f);
  CHECK_EQ(segs[4].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[4].x[0], 5.0f);
  CHECK_EQ(segs[4].x[1], 7.0f);

  // An arc after a Close is the arc from the subpath start, so it produces exactly the
  // segments the same arc produces from an open path.
  const std::vector<PathSeg> closed = parse("M 10 10 L 20 30 Z A 5 5 0 0 1 20 10");
  const std::vector<PathSeg> open = parse("M 10 10 A 5 5 0 0 1 20 10");
  REQUIRE(open.size() > std::size_t{1});
  REQUIRE(closed.size() == open.size() + std::size_t{2});
  CHECK(same_segments(std::vector<PathSeg>(closed.begin() + 3, closed.end()),
                      std::vector<PathSeg>(open.begin() + 1, open.end())));
}

TEST(path_data_consumes_unusable_numbers) {
  // A number the tokeniser matches but cannot use is consumed whole. Leaving the tail of
  // an overflowed literal behind (`1e999` -> `e999`) would turn `e` into an operator and
  // the digits after it into numbers of their own, which silently invents or swallows
  // segments. `-1.5e3`, `.5` and `1.` are ordinary numbers; `inf` and `nan` are not
  // numbers at all, because a letter is always tokenised as an operator.
  const std::vector<PathSeg> segs =
      parse("M 0 0 L -1.5e3 2 L .5 1. L 1e999 3 4 L inf 5 L nan 6");
  REQUIRE(segs.size() == std::size_t{4});
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[1].x[0], -1500.0f);
  CHECK_EQ(segs[1].x[1], 2.0f);
  CHECK_EQ(segs[2].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[2].x[0], 0.5f);
  CHECK_EQ(segs[2].x[1], 1.0f);
  // The overflowed number is gone, but the pair that follows it still belongs to the `L`.
  CHECK_EQ(segs[3].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[3].x[0], 3.0f);
  CHECK_EQ(segs[3].x[1], 4.0f);
}

TEST(path_data_arc_radius_underflow_stays_finite) {
  // A radius that underflows when squared makes the enlargement factor's operand
  // non-finite (NaN when a numerator is zero too, as here), so the arc has no usable
  // centre; a non-finite number must never reach the segments.
  const std::vector<PathSeg> segs = parse("M 0 0 A 1e-200 1e-200 0 0 1 10 0");
  REQUIRE(!segs.empty());
  for (const PathSeg& seg : segs) {
    for (int coordinate = 0; coordinate < 6; ++coordinate) {
      CHECK(std::isfinite(seg.x[coordinate]));
    }
  }
  // It falls back to the chord, so the path still reaches the point the data commands.
  REQUIRE(segs.size() == std::size_t{2});
  CHECK_EQ(segs[1].kind, PathSeg::Kind::LineTo);
  CHECK_EQ(segs[1].x[0], 10.0f);
  CHECK_EQ(segs[1].x[1], 0.0f);
}
