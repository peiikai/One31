// shapes.h: the shapes of GDI as plain dots. Which dots belong to a line, an oval, a rounded box, a thick pen
// or a filled polygon, and which lines of a picture are kept when it is stretched.
//
// The rules come from drawing thousands of shapes with Microsoft's Windows and comparing
// (tools/probe/calls/draw.py, shapes.py). They look arbitrary in places, because the goal is the same dots as
// Windows, not the best looking ones. So do not tidy up a rounding or a ">" here without that comparison.
//
// Everything is pure arithmetic on whole dots, without DCs, colors or clipping. gdi.cpp uses it and does the
// painting. y grows downwards. A function argument `f` is called for each dot or run of dots.

#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace shapes {
typedef std::pair<int, int> Pt;
typedef std::vector<Pt> Path;

// products of coordinates do not fit into an int
typedef long long L;

// A line without its last dot. A dot exactly halfway goes to the side of the upper end.
template <class F> void line(int x0, int y0, int x1, int y1, F f) {
    // n steps along the longer direction, m along the shorter one
    int dx = x1 - x0, dy = y1 - y0, ax = abs(dx), ay = abs(dy), n = std::max(ax, ay), m = std::min(ax, ay),
        sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    bool wide = ax >= ay, up = dy < 0;
    for (int i = 0; i < n; i++) {
        // v: how far the line has moved in the shorter direction after t steps, rounded, a half rounded down.
        // A line that goes up is counted from its other end, so both directions give the same dots.
        int t = up ? n - i : i, v = (int)((2 * (L)t * m + n - 1) / (2 * (L)n));
        if (up) v = m - v;
        f(x0 + sx * (wide ? i : v), y0 + sy * (wide ? v : i));
    }
}

// One quarter of an oval with half axes a and b: how far each row y reaches (0 = the middle row, b = the
// top). It is traced from the top and from the side, and the two traces meet.
inline std::vector<int> quarter(int a, int b) {
    // From (0, b) step by step to the right, down to the place where the slope reaches 45 degrees.
    // The test asks whether the point one to the right and half a dot down is outside the oval; if so, y goes
    // down.
    auto trace = [](L a, L b) {
        Path p;
        L x = 0, y = b, A = a * a, B = b * b;
        p.push_back({0, (int)b});
        while (y > 0 && x < a && B * x < A * y) {
            if (4 * (B * (x + 1) * (x + 1) + A * (y * y - y) - A * B) + A > 0) y--;
            x++;
            p.push_back({(int)x, (int)y});
        }
        return p;
    };
    // The second trace is the same with x and y exchanged.
    Path p = trace(a, b), q = trace(b, a);
    for (Pt &c : q) std::swap(c.first, c.second);
    // Join them where they have a dot in common near their ends. No square corner may be left there.
    bool met = false;
    for (int i = std::max(0, (int)p.size() - 2); i < (int)p.size() && !met; i++)
        for (int j = std::max(0, (int)q.size() - 2); j < (int)q.size() && !met; j++)
            if (p[i] == q[j]) {
                met = true;
                p.resize(i + 1);
                q.resize(j + 1);
                Pt c = p[i];
                if (i && j && p[i - 1] == Pt{c.first - 1, c.second} &&
                    q[j - 1] == Pt{c.first, c.second - 1}) {
                    p.pop_back();
                    q.pop_back();
                }
            }
    // The widest dot of each row counts, and a row never reaches less far than the one above it.
    std::vector<int> r(b + 1, 0);
    for (auto *s : {&p, &q})
        for (Pt c : *s) r[c.second] = std::max(r[c.second], c.first);
    for (int y = b - 1; y >= 0; y--) r[y] = std::max(r[y], r[y + 1]);
    return r;
}

// The edge dots of an oval or a rounded box in order, against the clock from the middle of the right side.
// l, t, w, h: the box around it. ew, eh: width and height of the oval that makes the corners; as large as the
// box for a full oval.
inline Path ring(int l, int t, int w, int h, int ew, int eh) {
    if (w <= 0 || h <= 0) return {};
    // r, bo: the last column and row that belong to the shape. a, b: half axes of the corners.
    int r = l + w - 1, bo = t + h - 1, a = ew >= w ? (w - 1) / 2 : std::max(0, ew) / 2,
        b = eh >= h ? (h - 1) / 2 : std::max(0, eh) / 2;
    // corners without a radius: a plain box
    if (!a || !b) return {{r, t}, {l, t}, {l, bo}, {r, bo}};
    std::vector<int> e = quarter(a, b);
    Path q;
    // q: one quarter dot by dot, from the top to the side
    for (int y = b; y >= 0; y--)
        for (int x = y == b ? 0 : std::min(e[y], e[y + 1] + 1); x <= e[y]; x++) q.push_back({x, y});
    Path p;
    // The four quarters are q mirrored: top right, top left, bottom left, bottom right. Every second one runs
    // backwards, so that the path goes around once.
    for (size_t i = q.size(); i--;) p.push_back({r - a + q[i].first, t + b - q[i].second});
    for (auto &c : q) p.push_back({l + a - c.first, t + b - c.second});
    for (size_t i = q.size(); i--;) p.push_back({l + a - q[i].first, bo - b + q[i].second});
    for (auto &c : q) p.push_back({r - a + c.first, bo - b + c.second});
    // neighbors share dots; keep each one once
    p.erase(std::unique(p.begin(), p.end()), p.end());
    while (p.size() > 1 && p.back() == p[0]) p.pop_back();
    return p;
}

// Fills polygons: f(y, from, to) for every run of dots. The right edge and the last row are left out.
// `ps` are the polygons, which count as one shape: where two overlap, `winding` (or else alternate) decides.
// Without `close` the side from the last point back to the first is missing. Only rows from `top` to before
// `bottom` are looked at.
template <class F>
void fill(const std::vector<Path> &ps, bool winding, bool close, int top, int bottom, F f) {
    if (bottom <= top) return;
    // For each row: where a side crosses it, and in which direction (1 down, -1 up).
    std::vector<std::vector<std::pair<int, int>>> rows(bottom - top);
    for (auto &p : ps)
        for (size_t i = 0; i + !close < p.size(); i++) {
            Pt u = p[i], v = p[(i + 1) % p.size()];
            int d = 1;
            if (u.second == v.second) continue;
            // always from the upper to the lower end, so a side has the same dots in both directions
            if (u.second > v.second) {
                std::swap(u, v);
                d = -1;
            }
            L dx = v.first - u.first, dy = v.second - u.second, ax = std::abs(dx);
            for (int y = std::max(u.second, top); y < std::min(v.second, bottom); y++) {
                L k = y - u.second, x = 0;
                if (k) {
                    // Steep: the nearest column, a half goes to the right. C++ rounds towards zero,
                    // so negative values need a formula of their own.
                    if (ax <= dy) {
                        L n = 2 * k * dx + dy;
                        x = n >= 0 ? n / (2 * dy) : -((-n + 2 * dy - 1) / (2 * dy));
                    } else {
                        // Flat: the side covers several dots per row. Take the place half a row further down.
                        x = ((2 * k + 1) * ax - 1) / (2 * dy);
                        if (dx < 0) x = -x;
                    }
                }
                rows[y - top].push_back({(int)(u.first + x), d});
            }
        }
    // Between two crossings the inside is where the sum of directions is not 0 (winding), or where the number
    // of crossings so far is odd (alternate).
    for (int y = top; y < bottom; y++) {
        auto &r = rows[y - top];
        std::sort(r.begin(), r.end());
        int n = 0;
        for (size_t i = 0; i + 1 < r.size(); i++) {
            n += winding ? r[i].second : 1;
            if ((winding ? n : n & 1) && r[i].first < r[i + 1].first) f(y, r[i].first, r[i + 1].first);
        }
    }
}

// The tip of a thick pen, `w` dots wide, as a polygon around 0,0: a square up to 5 dots, 16 corners from
// there on.
inline Path tip(int w) {
    int lo = -((w + 1) / 2), hi = w / 2;
    if (w < 6) return {{-hi, -hi}, {w - hi, -hi}, {w - hi, w - hi}, {-hi, w - hi}};
    double r = w / 2.0;
    // The numbers are sin 11.25, cos 33.75 and sin 33.75 degrees: 16 corners, 22.5 degrees apart.
    int m = (int)lround(r * .19509), X = (int)lround(r * .83147), Y = (int)lround(r * .55557);
    return {{hi, m}, {X, Y}, {Y, X}, {m, hi}, {-m, hi}, {-Y, X}, {-X, Y}, {lo, m}, {lo, -m}, {-X, -Y},
        {-Y, -X}, {-m, lo}, {m, lo}, {Y, -X}, {X, -Y}, {hi, -m}};
}

// A straight stroke of a thick pen from a to b as a polygon. q is the pen's tip(): half of its corners go
// around a, the other half around b. k is the corner where the half around a begins; it depends on the
// direction of the stroke.
inline Path stroke(const Path &q, Pt a, Pt b) {
    int dx = b.first - a.first, dy = b.second - a.second, n = q.size(), k;
    Path p;
    // no length: only the tip itself
    if (!dx && !dy) {
        for (Pt c : q) p.push_back({a.first + c.first, a.second + c.second});
        return p;
    }
    if (n == 4)
        k = dx >= 0 && dy < 0 ? 0 : dx > 0 ? 1 : dy > 0 ? 2 : 3;
    else {
        // o: the first corner of the quarter, by direction. Within it the slope selects one of four corners.
        int o = dx >= 0 && dy < 0 ? 0
                : dx > 0          ? 4
                : dy > 0          ? 8
                                  : 12,
            u = o % 8 ? abs(dy) : abs(dx), v = o % 8 ? abs(dx) : abs(dy);
        k = o + (u <= v ? 2 * u > v : 3 - (2 * v > u));
    }
    // The square lists its corners in another order than the tip with 16.
    if (n == 4) {
        static const int first[] = {2, 3, 0, 1};
        k = first[k];
    }
    for (int i = 0; i <= n / 2; i++) {
        Pt c = q[(k + i) % n];
        p.push_back({a.first + c.first, a.second + c.second});
    }
    for (int i = 0; i <= n / 2; i++) {
        Pt c = q[(k + n / 2 + i) % n];
        p.push_back({b.first + c.first, b.second + c.second});
    }
    return p;
}

// Lines of dots and dashes: units of 4 dots across or 3 dots down, counted on around the corners.
// Call begin() for each straight piece and then next() for each of its dots; it tells whether the dot is
// drawn. `style` is the pen style: 1 dash, 2 dot, 3 dash dot, 4 dash dot dot. Any other gives a solid line.
struct Dash {
    // the pattern, 8 units, 1 = drawn; null for a solid line
    const char *on;
    // The place in the pattern. A unit is 12, so a dot is 3 across and 4 down.
    int k = 0;

    Dash(int style) {
        static const char *s[] = {nullptr, "11100111", "10101010", "11100100", "11101010"};
        on = style > 0 && style < 5 ? s[style] : nullptr;
    }

    // wide: the piece goes more across than down
    void begin(bool wide) {
        step = wide ? 3 : 4;
        first = !wide;
    }

    bool next() {
        bool r = !on || on[k / 12 % 8] == '1';
        if (on) k += step - first;
        first = false;
        return r;
    }

    int step = 3;
    bool first = false;
};

// Stretching: s source lines become d lines. "Lines" are columns, or rows with `row`; Windows cuts the two
// differently. shrinkFrom: the first source line of piece i when shrinking.
inline int shrinkFrom(int i, int s, int d, bool row) {
    if (row) return (int)((2 * (L)i * s + d) / (2 * (L)d));
    // Columns: every piece gets s / d lines, and the remainder is spread over the pieces.
    int r = s % d;
    return s / d * i + (i ? (int)(((L)(i - 1) * r + d - 1) / d) : 0);
}

// The source line shown at place i when growing. For columns this is the reverse of shrinking: the last piece
// that begins at or before i.
inline int growFrom(int i, int s, int d, bool row) {
    if (row) return (int)(((2 * (L)i + 1) * s - (d & 1)) / (2 * (L)d));
    int lo = 0, hi = s - 1;
    while (lo < hi) {
        int m = (lo + hi + 1) / 2;
        if (shrinkFrom(m, d, s, false) <= i)
            lo = m;
        else
            hi = m - 1;
    }
    return lo;
}

// The source lines for place i, from first to before second. Growing gives one line; shrinking gives all
// lines that fall together.
inline std::pair<int, int> lines(int i, int s, int d, bool row) {
    // A difference of one line is not stretched: lines are copied, the last one is dropped or doubled.
    if (abs(s - d) <= 1) {
        int k = std::min(i, s - 1);
        return {k, k + 1};
    }
    if (s < d) {
        int k = growFrom(i, s, d, row);
        return {k, k + 1};
    }
    int a = std::min(shrinkFrom(i, s, d, row), s - 1), b = i + 1 < d ? shrinkFrom(i + 1, s, d, row) : s;
    return {a, std::max(a + 1, std::min(b, s))};
}
} // namespace shapes
