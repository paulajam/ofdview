#include "ofd/path_data.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/display_list.hpp"

namespace ofd {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = kPi / 2.0;

bool is_letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

// One token of a data string: an operator letter or a number. Everything else is a
// separator and never reaches the walker.
struct Token {
  bool is_operator{false};
  char op{0};
  double value{0};
};

// How many numbers an operator consumes; `C` and `Z` take none -- in OFD `C` closes the
// subpath, and a cubic curve is `B` -- and a letter this viewer does not implement is reported
// as -1 so the numbers after it can be skipped with it.
int arity(char op) {
  switch (op) {
    case 'M':
    case 'L':
      return 2;
    case 'S':
      return 2;
    case 'H':
    case 'V':
      return 1;
    case 'Q':
      return 4;
    case 'B':
      return 6;
    case 'A':
      return 7;
    case 'C':
    case 'Z':
      return 0;
    default:
      return -1;
  }
}

std::vector<Token> tokenize(std::string_view data) {
  std::vector<Token> tokens;
  const char* const begin = data.data();
  const char* const end = begin + data.size();
  const char* cursor = begin;
  while (cursor < end) {
    if (is_space(*cursor) || *cursor == ',') {
      ++cursor;
      continue;
    }
    if (is_letter(*cursor)) {
      tokens.push_back(Token{true, *cursor, 0.0});
      ++cursor;
      continue;
    }
    // A number needs no separator before it, so "10-20" is two numbers and so is
    // "M10 20L30 40". std::from_chars stops at the first character that cannot continue
    // a number, which is what splits an operator off the value before it.
    double value = 0.0;
    const std::from_chars_result result = std::from_chars(cursor, end, value);
    if (result.ptr != cursor) {
      // The span the number matched is consumed whether or not its value is usable. A
      // matched-but-unusable number is a literal such as `1e999` that overflows a double;
      // consuming only its first character instead would re-tokenize the rest of it --
      // `e999` becomes an operator followed by a number -- and silently break the path
      // around a number the data got wrong.
      if (result.ec == std::errc{} && std::isfinite(value)) {
        tokens.push_back(Token{false, 0, value});
      }
      cursor = result.ptr;
      continue;
    }
    // Not a number and not a letter: a stray character costs itself and nothing more.
    ++cursor;
  }
  return tokens;
}

// Builds the segment list while remembering the current point, which `H`, `V` and `A`
// need. Coordinates stay in the data's own units. The arc works in double because its
// trigonometry would otherwise lose where a long curve ends.
class Pen {
 public:
  void move_to(double px, double py) {
    PathSeg& seg = push(PathSeg::Kind::MoveTo);
    seg.x[0] = static_cast<float>(px);
    seg.x[1] = static_cast<float>(py);
    x_ = start_x_ = px;
    y_ = start_y_ = py;
  }

  void line_to(double px, double py) {
    PathSeg& seg = push(PathSeg::Kind::LineTo);
    seg.x[0] = static_cast<float>(px);
    seg.x[1] = static_cast<float>(py);
    x_ = px;
    y_ = py;
  }

  // A quadratic curve, degree-elevated to the cubic the display list carries: c1 = p0 + 2/3
  // (c - p0) and c2 = p1 + 2/3 (c - p1) describe the same curve exactly.
  void quadratic_to(double cx, double cy, double px, double py) {
    cubic_to(x_ + 2.0 / 3.0 * (cx - x_), y_ + 2.0 / 3.0 * (cy - y_), px + 2.0 / 3.0 * (cx - px),
             py + 2.0 / 3.0 * (cy - py), px, py);
  }

  void cubic_to(double x1, double y1, double x2, double y2, double px, double py) {
    PathSeg& seg = push(PathSeg::Kind::CubicTo);
    seg.x[0] = static_cast<float>(x1);
    seg.x[1] = static_cast<float>(y1);
    seg.x[2] = static_cast<float>(x2);
    seg.x[3] = static_cast<float>(y2);
    seg.x[4] = static_cast<float>(px);
    seg.x[5] = static_cast<float>(py);
    x_ = px;
    y_ = py;
  }

  // Closes the current subpath. The pen returns to where that subpath started, as the
  // geometry does, so `M 10 10 L 20 30 Z H 5` draws its horizontal line from (10, 10)
  // rather than from the last point of the closed loop.
  void close() {
    push(PathSeg::Kind::Close);
    x_ = start_x_;
    y_ = start_y_;
  }

  // Appends the ellipse arc that runs from the current point to (px, py) as cubic
  // Beziers of at most a quarter turn each (endpoint-to-center conversion from SVG's
  // implementation notes). A zero radius degenerates to a line and a zero-length chord to
  // nothing, as SVG prescribes.
  void arc_to(double rx, double ry, double rotation_deg, bool large_arc, bool sweep, double px,
              double py);

  std::vector<PathSeg> take() { return std::move(segs_); }

  double x() const { return x_; }
  double y() const { return y_; }

 private:
  // Appends a segment of `kind` with every coordinate 0, so a Close never carries a stale
  // control point and a caller only has to write the values it has.
  PathSeg& push(PathSeg::Kind kind) {
    PathSeg seg;
    seg.kind = kind;
    segs_.push_back(seg);
    return segs_.back();
  }

  std::vector<PathSeg> segs_;
  double x_{0};
  double y_{0};
  // Where the current subpath started: `close()` moves the pen back here.
  double start_x_{0};
  double start_y_{0};
};

void Pen::arc_to(double rx, double ry, double rotation_deg, bool large_arc, bool sweep, double px,
                 double py) {
  rx = std::abs(rx);
  ry = std::abs(ry);
  if (rx == 0.0 || ry == 0.0) {
    line_to(px, py);
    return;
  }
  const double dx = (x_ - px) / 2.0;
  const double dy = (y_ - py) / 2.0;
  if (dx == 0.0 && dy == 0.0) {
    return;
  }

  const double phi = rotation_deg * kPi / 180.0;
  const double cos_phi = std::cos(phi);
  const double sin_phi = std::sin(phi);
  const double x1p = cos_phi * dx + sin_phi * dy;
  const double y1p = -sin_phi * dx + cos_phi * dy;

  // Radii too small to span the chord are enlarged until they fit, as SVG prescribes.
  // A radius small enough to underflow when squared makes lambda non-finite instead: inf
  // when both terms divide by zero, NaN as soon as one numerator is zero too. Neither the
  // enlargement nor the centre derived from the enlarged radii is usable then, so the arc
  // falls back to its chord -- which is what an arc of that radius looks like on a page
  // anyway. The second check catches an enlargement that overflows instead.
  const double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
  if (!std::isfinite(lambda)) {
    line_to(px, py);
    return;
  }
  if (lambda > 1.0) {
    const double grow = std::sqrt(lambda);
    rx *= grow;
    ry *= grow;
  }
  if (!std::isfinite(rx) || !std::isfinite(ry)) {
    line_to(px, py);
    return;
  }

  const double rx2 = rx * rx;
  const double ry2 = ry * ry;
  const double denominator = rx2 * y1p * y1p + ry2 * x1p * x1p;
  double coefficient = 0.0;
  if (denominator > 0.0) {
    const double numerator = rx2 * ry2 - rx2 * y1p * y1p - ry2 * x1p * x1p;
    coefficient = std::sqrt(std::max(0.0, numerator / denominator));
    // The two possible centers differ in sign; the flags pick between the arc that takes
    // the shorter way round and the one that takes the longer.
    if (large_arc == sweep) {
      coefficient = -coefficient;
    }
  }
  const double cxp = coefficient * rx * y1p / ry;
  const double cyp = -coefficient * ry * x1p / rx;
  const double cx = cos_phi * cxp - sin_phi * cyp + (x_ + px) / 2.0;
  const double cy = sin_phi * cxp + cos_phi * cyp + (y_ + py) / 2.0;

  // The arc's start angle and extent, in the ellipse's own parameter space.
  const double ux = (x1p - cxp) / rx;
  const double uy = (y1p - cyp) / ry;
  const double vx = (-x1p - cxp) / rx;
  const double vy = (-y1p - cyp) / ry;
  const double start = std::atan2(uy, ux);
  double extent = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
  if (sweep != (extent > 0.0)) {
    extent += extent > 0.0 ? -2.0 * kPi : 2.0 * kPi;
  }

  const int segments =
      std::max(1, static_cast<int>(std::ceil(std::abs(extent) / kHalfPi)));
  const double step = extent / segments;
  // Control-point offset for one segment: the standard 4/3 tan(step/4) factor.
  const double alpha = 4.0 / 3.0 * std::tan(step / 4.0);

  for (int index = 0; index < segments; ++index) {
    const double t1 = start + step * index;
    const double t2 = t1 + step;
    const double start_x = cx + rx * cos_phi * std::cos(t1) - ry * sin_phi * std::sin(t1);
    const double start_y = cy + rx * sin_phi * std::cos(t1) + ry * cos_phi * std::sin(t1);
    const double end_x = cx + rx * cos_phi * std::cos(t2) - ry * sin_phi * std::sin(t2);
    const double end_y = cy + rx * sin_phi * std::cos(t2) + ry * cos_phi * std::sin(t2);
    const double start_slope_x = -rx * cos_phi * std::sin(t1) - ry * sin_phi * std::cos(t1);
    const double start_slope_y = -rx * sin_phi * std::sin(t1) + ry * cos_phi * std::cos(t1);
    const double end_slope_x = -rx * cos_phi * std::sin(t2) - ry * sin_phi * std::cos(t2);
    const double end_slope_y = -rx * sin_phi * std::sin(t2) + ry * cos_phi * std::cos(t2);
    // The last segment ends exactly on the commanded point instead of on the point the
    // trigonometry rounds to, so a parsed arc connects to whatever follows it.
    const bool last = index + 1 == segments;
    cubic_to(start_x + alpha * start_slope_x, start_y + alpha * start_slope_y,
             end_x - alpha * end_slope_x, end_y - alpha * end_slope_y, last ? px : end_x,
             last ? py : end_y);
  }
}

std::vector<PathSeg> walk(std::string_view data) {
  const std::vector<Token> tokens = tokenize(data);
  Pen pen;
  // The operator still waiting for numbers, or 0 when the next number belongs to nothing.
  char op = 0;
  std::size_t index = 0;
  while (index < tokens.size()) {
    const Token& token = tokens[index];
    if (token.is_operator) {
      ++index;
      if (token.op == 'Z' || token.op == 'C') {
        // `C` is OFD's close, the way `h` closes a subpath in PDF; `B` is the cubic.
        pen.close();
        op = 0;
      } else {
        // An operator this viewer does not implement is skipped, and so are the numbers
        // after it, because nothing is left waiting for them.
        op = arity(token.op) > 0 ? token.op : 0;
      }
      continue;
    }
    if (op == 0) {
      ++index;
      continue;
    }
    const int need = arity(op);
    double values[7] = {};
    int got = 0;
    while (got < need && index < tokens.size() && !tokens[index].is_operator) {
      values[got] = tokens[index].value;
      ++got;
      ++index;
    }
    if (got < need) {
      // A group with too few numbers, or one cut short by the next operator, is dropped
      // whole: half a segment would land somewhere the data never described.
      op = 0;
      continue;
    }
    switch (op) {
      case 'M':
      case 'S':
        // `S` is the start point some generators write for `M`, the way a Founders
        // document opens its rule lines with `S 0 0 L 156 0 C`.
        pen.move_to(values[0], values[1]);
        op = 'L';  // further pairs after a MoveTo are LineTos, as in SVG
        break;
      case 'L':
        pen.line_to(values[0], values[1]);
        break;
      case 'H':
        pen.line_to(values[0], pen.y());
        break;
      case 'V':
        pen.line_to(pen.x(), values[0]);
        break;
      case 'Q':
        pen.quadratic_to(values[0], values[1], values[2], values[3]);
        break;
      case 'B':
        pen.cubic_to(values[0], values[1], values[2], values[3], values[4], values[5]);
        break;
      case 'A':
        pen.arc_to(values[0], values[1], values[2], values[3] != 0.0, values[4] != 0.0,
                   values[5], values[6]);
        break;
      default:
        break;  // unreachable: `op` only ever holds an implemented operator
    }
  }
  return pen.take();
}

}  // namespace

std::vector<PathSeg> parse_path_data(std::string_view data) { return walk(data); }

}  // namespace ofd
