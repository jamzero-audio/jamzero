#pragma once

#include <algorithm>
#include <array>
#include <cstddef>

namespace jamzero::dsp {

// A smooth curve over [-range, range] as a table of points and slopes read with cubic Hermite interpolation, continued by a straight line beyond.
// Zero falls on a point: a curve that passes through zero gives exactly zero there
template <size_t N>
class CurveTable {
public:
    static_assert(N % 2 == 0);
    struct Point {
        float y, slope;
    };

    // `curve(x)` gives the value and the slope; not real-time safe in cost
    template <typename Curve>
    void fill(float range, Curve curve) {
        perUnit_ = static_cast<float>(N / 2) / range;
        for (size_t i = 0; i <= N; ++i) {
            const Point p = curve((static_cast<float>(i) - static_cast<float>(N / 2)) / perUnit_);
            points_[i] = {p.y, p.slope / perUnit_};
        }
    }

    // Value and slope at x
    Point at(float x) const noexcept {
        const float place = x * perUnit_ + static_cast<float>(N / 2);
        const float inside = std::clamp(place, 0.0f, static_cast<float>(N));
        const int i = std::min(static_cast<int>(inside), static_cast<int>(N) - 1);
        const Point *p = &points_[static_cast<size_t>(i)];
        if (place != inside) {
            const Point& end = place < 0.0f ? points_[0] : points_[N];
            return {end.y + (place - inside) * end.slope, end.slope * perUnit_};
        }
        const float t = inside - static_cast<float>(i), rise = p[1].y - p[0].y;
        const float c2 = 3.0f * rise - 2.0f * p[0].slope - p[1].slope, c3 = p[0].slope + p[1].slope - 2.0f * rise;
        return {p[0].y + t * (p[0].slope + t * (c2 + t * c3)), (p[0].slope + t * (2.0f * c2 + t * 3.0f * c3)) * perUnit_};
    }

private:
    float perUnit_ = 1.0f;
    std::array<Point, N + 1> points_{};
};

}  // namespace jamzero::dsp
