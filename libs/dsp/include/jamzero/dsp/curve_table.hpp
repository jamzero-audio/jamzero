#pragma once

#include <array>
#include <cstddef>

namespace jamzero::dsp {

// A smooth curve over [-range, range] as cubic pieces (Hermite, from points and slopes), continued by a straight line beyond. Zero falls between
// two pieces: a curve that passes through zero gives exactly zero there
template <size_t N>
class CurveTable {
public:
    static_assert(N % 2 == 0);
    struct Point {
        float y, slope;
    };

    // `curve(x)` gives the value and the slope; not for the audio thread
    template <typename Curve>
    void fill(float range, Curve curve) {
        setRange(range);
        Point p = curve(place(0));
        for (size_t i = 0; i < N; ++i) {
            const Point q = curve(place(i + 1));
            setPiece(i, p, q);
            p = q;
        }
    }

    // The same one piece at a time: the range, then every piece from the curve at place(i) and place(i + 1)
    void setRange(float range) noexcept { perUnit_ = static_cast<float>(N / 2) / range; }
    float place(size_t i) const noexcept { return (static_cast<float>(i) - static_cast<float>(N / 2)) / perUnit_; }
    void setPiece(size_t i, Point p, Point q) noexcept {
        p.slope /= perUnit_;
        q.slope /= perUnit_;
        const float rise = q.y - p.y;
        pieces_[i] = {p.y, p.slope, 3.0f * rise - 2.0f * p.slope - q.slope, p.slope + q.slope - 2.0f * rise};
        if (i + 1 == N) end_ = q;
    }

    // Value and slope at x
    Point at(float x) const noexcept {
        const float place = x * perUnit_ + static_cast<float>(N / 2);
        if (place < 0.0f) return {pieces_[0].c0 + place * pieces_[0].c1, pieces_[0].c1 * perUnit_};
        if (place >= static_cast<float>(N)) return {end_.y + (place - static_cast<float>(N)) * end_.slope, end_.slope * perUnit_};
        const int i = static_cast<int>(place);
        const float t = place - static_cast<float>(i);
        const Piece& p = pieces_[static_cast<size_t>(i)];
        const float bend = t * p.c3, half = p.c2 + bend;
        return {p.c0 + t * (p.c1 + t * half), (p.c1 + t * (2.0f * half + bend)) * perUnit_};
    }

private:
    struct Piece {
        float c0, c1, c2, c3;
    };
    float perUnit_ = 1.0f;
    std::array<Piece, N> pieces_{};
    Point end_{};
};

}  // namespace jamzero::dsp
