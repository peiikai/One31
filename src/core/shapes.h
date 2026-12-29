// The shapes of GDI as plain dots: which dots belong to a line, an oval, a rounded box, a thick pen or a filled polygon.
// The rules come from drawing thousands of shapes with Microsoft's Windows and comparing (tools/probe/calls/draw.py, shapes.py).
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
typedef long long L;

// a line without its last dot; a dot exactly halfway goes to the side of the upper end
template <class F> void line(int x0, int y0, int x1, int y1, F f) {
    int dx = x1 - x0, dy = y1 - y0, ax = abs(dx), ay = abs(dy), n = std::max(ax, ay), m = std::min(ax, ay),
        sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    bool wide = ax >= ay, up = dy < 0;
    for (int i = 0; i < n; i++) {
        int t = up ? n - i : i, v = (int)((2 * (L)t * m + n - 1) / (2 * (L)n));
        if (up) v = m - v;
        f(x0 + sx * (wide ? i : v), y0 + sy * (wide ? v : i));
    }
}

// one quarter of an oval with half axes a and b: how far row y (0 = middle) reaches. Traced from the top and from the side; the two meet
inline std::vector<int> quarter(int a, int b) {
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
    Path p = trace(a, b), q = trace(b, a);
    for (Pt &c : q) std::swap(c.first, c.second);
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
            } // no square corner where they meet
    std::vector<int> r(b + 1, 0);
    for (auto *s : {&p, &q})
        for (Pt c : *s) r[c.second] = std::max(r[c.second], c.first);
    for (int y = b - 1; y >= 0; y--) r[y] = std::max(r[y], r[y + 1]);
    return r;
}

// the edge dots of an oval or a rounded box in order, against the clock from the middle of the right side; ew, eh: the oval of the corners
inline Path ring(int l, int t, int w, int h, int ew, int eh) {
    if (w <= 0 || h <= 0) return {};
    int r = l + w - 1, bo = t + h - 1, a = ew >= w ? (w - 1) / 2 : std::max(0, ew) / 2,
        b = eh >= h ? (h - 1) / 2 : std::max(0, eh) / 2;
    if (!a || !b) return {{r, t}, {l, t}, {l, bo}, {r, bo}};
    std::vector<int> e = quarter(a, b);
    Path q;
    for (int y = b; y >= 0; y--)
        for (int x = y == b ? 0 : std::min(e[y], e[y + 1] + 1); x <= e[y]; x++) q.push_back({x, y});
    Path p;
    for (size_t i = q.size(); i--;) p.push_back({r - a + q[i].first, t + b - q[i].second});
    for (auto &c : q) p.push_back({l + a - c.first, t + b - c.second});
    for (size_t i = q.size(); i--;) p.push_back({l + a - q[i].first, bo - b + q[i].second});
    for (auto &c : q) p.push_back({r - a + c.first, bo - b + c.second});
    p.erase(std::unique(p.begin(), p.end()), p.end());
    while (p.size() > 1 && p.back() == p[0]) p.pop_back();
    return p;
}

// filled polygons: f(y, from, to) for every run of dots; the right edge and the last row are left out
template <class F>
void fill(const std::vector<Path> &ps, bool winding, bool close, int top, int bottom, F f) {
    if (bottom <= top) return;
    std::vector<std::vector<std::pair<int, int>>> rows(bottom - top);
    for (auto &p : ps)
        for (size_t i = 0; i + !close < p.size(); i++) {
            Pt u = p[i], v = p[(i + 1) % p.size()];
            int d = 1;
            if (u.second == v.second) continue;
            if (u.second > v.second) {
                std::swap(u, v);
                d = -1;
            }
            L dx = v.first - u.first, dy = v.second - u.second, ax = std::abs(dx);
            for (int y = std::max(u.second, top); y < std::min(v.second, bottom); y++) {
                L k = y - u.second, x = 0;
                if (k) {
                    if (ax <= dy) {
                        L n = 2 * k * dx + dy;
                        x = n >= 0 ? n / (2 * dy) : -((-n + 2 * dy - 1) / (2 * dy));
                    } else {
                        x = ((2 * k + 1) * ax - 1) / (2 * dy);
                        if (dx < 0) x = -x;
                    }
                }
                rows[y - top].push_back({(int)(u.first + x), d});
            }
        }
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

// the tip of a thick pen: a square up to 5 dots, 16 corners from there on
inline Path tip(int w) {
    int lo = -((w + 1) / 2), hi = w / 2;
    if (w < 6) return {{-hi, -hi}, {w - hi, -hi}, {w - hi, w - hi}, {-hi, w - hi}};
    double r = w / 2.0;
    int m = (int)lround(r * .19509), X = (int)lround(r * .83147), Y = (int)lround(r * .55557);
    return {{hi, m}, {X, Y}, {Y, X}, {m, hi}, {-m, hi}, {-Y, X}, {-X, Y}, {lo, m}, {lo, -m}, {-X, -Y},
        {-Y, -X}, {-m, lo}, {m, lo}, {Y, -X}, {X, -Y}, {hi, -m}};
}

// a straight stroke of a thick pen as a polygon
inline Path stroke(const Path &q, Pt a, Pt b) {
    int dx = b.first - a.first, dy = b.second - a.second, n = q.size(), k;
    Path p;
    if (!dx && !dy) {
        for (Pt c : q) p.push_back({a.first + c.first, a.second + c.second});
        return p;
    }
    if (n == 4)
        k = dx >= 0 && dy < 0 ? 0 : dx > 0 ? 1 : dy > 0 ? 2 : 3; // the corners a square leaves behind
    else {
        int o = dx >= 0 && dy < 0 ? 0
                : dx > 0          ? 4
                : dy > 0          ? 8
                                  : 12,
            u = o % 8 ? abs(dy) : abs(dx), v = o % 8 ? abs(dx) : abs(dy);
        k = o + (u <= v ? 2 * u > v : 3 - (2 * v > u));
    }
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

// lines of dots and dashes: units of 4 dots across or 3 dots down, counted on around the corners
struct Dash {
    const char *on;
    int k = 0;

    Dash(int style) {
        static const char *s[] = {nullptr, "11100111", "10101010", "11100100", "11101010"};
        on = style > 0 && style < 5 ? s[style] : nullptr;
    }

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

// stretching: the first source line of piece i when s lines become d (columns and rows are cut differently when shrinking)
inline int shrinkFrom(int i, int s, int d, bool row) {
    if (row) return (int)((2 * (L)i * s + d) / (2 * (L)d));
    int r = s % d;
    return s / d * i + (i ? (int)(((L)(i - 1) * r + d - 1) / d) : 0);
}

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

inline std::pair<int, int> lines(int i, int s, int d, bool row) {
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
