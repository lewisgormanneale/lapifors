#include "unreal/tri_collision.h"

#include <algorithm>
#include <cmath>

namespace lapifors::unreal {

namespace {

Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

}  // namespace

void TriangleCollision::add(const Vec3& a, const Vec3& b, const Vec3& c, std::uint32_t tag, std::uint32_t owner) {
    const Vec3 n = cross(sub(b, a), sub(c, a));
    if (dot(n, n) < 1e-8f) return;  // degenerate
    const Vec3 lo{std::min({a[0], b[0], c[0]}), std::min({a[1], b[1], c[1]}), std::min({a[2], b[2], c[2]})};
    const Vec3 hi{std::max({a[0], b[0], c[0]}), std::max({a[1], b[1], c[1]}), std::max({a[2], b[2], c[2]})};
    tris_.push_back({a, b, c, tag, owner, lo, hi});
}

void TriangleCollision::build(float cell_size) {
    cell_ = cell_size;
    cells_.clear();
    seen_.assign(tris_.size(), 0);
    stamp_ = 0;
    if (tris_.empty()) {
        nx_ = ny_ = 0;
        return;
    }
    float max_x = -1e30f, max_y = -1e30f;
    min_x_ = min_y_ = 1e30f;
    for (const Tri& t : tris_)
        for (const Vec3* v : {&t.a, &t.b, &t.c}) {
            min_x_ = std::min(min_x_, (*v)[0]);
            min_y_ = std::min(min_y_, (*v)[1]);
            max_x = std::max(max_x, (*v)[0]);
            max_y = std::max(max_y, (*v)[1]);
        }
    nx_ = std::clamp(static_cast<int>((max_x - min_x_) / cell_) + 1, 1, 4096);
    ny_ = std::clamp(static_cast<int>((max_y - min_y_) / cell_) + 1, 1, 4096);
    cell_ = std::max(cell_, std::max((max_x - min_x_) / static_cast<float>(nx_), (max_y - min_y_) / static_cast<float>(ny_)) + 1);
    cells_.assign(static_cast<std::size_t>(nx_) * static_cast<std::size_t>(ny_), {});
    for (std::uint32_t i = 0; i < tris_.size(); ++i) {
        const Tri& t = tris_[i];
        const float lo_x = std::min({t.a[0], t.b[0], t.c[0]}), hi_x = std::max({t.a[0], t.b[0], t.c[0]});
        const float lo_y = std::min({t.a[1], t.b[1], t.c[1]}), hi_y = std::max({t.a[1], t.b[1], t.c[1]});
        const int x0 = std::clamp(static_cast<int>((lo_x - min_x_) / cell_), 0, nx_ - 1);
        const int x1 = std::clamp(static_cast<int>((hi_x - min_x_) / cell_), 0, nx_ - 1);
        const int y0 = std::clamp(static_cast<int>((lo_y - min_y_) / cell_), 0, ny_ - 1);
        const int y1 = std::clamp(static_cast<int>((hi_y - min_y_) / cell_), 0, ny_ - 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) cells_[static_cast<std::size_t>(y) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(x)].push_back(i);
    }
}

std::optional<BspHit> TriangleCollision::line_trace(const Vec3& start, const Vec3& end,
                                                    const std::function<bool(std::uint32_t)>& ignore_owner) const {
    if (cells_.empty()) return std::nullopt;
    const Vec3 dir = sub(end, start);
    if (++stamp_ == 0) {
        std::fill(seen_.begin(), seen_.end(), 0);
        stamp_ = 1;
    }
    const int x0 = std::clamp(static_cast<int>((std::min(start[0], end[0]) - min_x_) / cell_), 0, nx_ - 1);
    const int x1 = std::clamp(static_cast<int>((std::max(start[0], end[0]) - min_x_) / cell_), 0, nx_ - 1);
    const int y0 = std::clamp(static_cast<int>((std::min(start[1], end[1]) - min_y_) / cell_), 0, ny_ - 1);
    const int y1 = std::clamp(static_cast<int>((std::max(start[1], end[1]) - min_y_) / cell_), 0, ny_ - 1);
    // Outside the grid's area entirely: nothing to hit.
    if (std::max(start[0], end[0]) < min_x_ || std::min(start[0], end[0]) > min_x_ + cell_ * static_cast<float>(nx_) ||
        std::max(start[1], end[1]) < min_y_ || std::min(start[1], end[1]) > min_y_ + cell_ * static_cast<float>(ny_))
        return std::nullopt;
    // The segment's box, a little larger: a triangle outside it cannot be met.
    constexpr float kPad = 0.01f;
    Vec3 seg_lo, seg_hi;
    for (int k = 0; k < 3; ++k) {
        seg_lo[k] = std::min(start[k], end[k]) - kPad;
        seg_hi[k] = std::max(start[k], end[k]) + kPad;
    }
    float best = 2;
    Vec3 best_normal{};
    std::uint32_t best_tag = 0, best_owner = 0;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            for (std::uint32_t i : cells_[static_cast<std::size_t>(y) * static_cast<std::size_t>(nx_) + static_cast<std::size_t>(x)]) {
                if (seen_[i] == stamp_) continue;
                seen_[i] = stamp_;
                const Tri& t = tris_[i];
                if (t.hi[2] < seg_lo[2] || t.lo[2] > seg_hi[2] || t.hi[0] < seg_lo[0] || t.lo[0] > seg_hi[0] ||
                    t.hi[1] < seg_lo[1] || t.lo[1] > seg_hi[1])
                    continue;
                if (t.owner && ignore_owner && ignore_owner(t.owner)) continue;
                // Moller-Trumbore, both faces.
                const Vec3 e1 = sub(t.b, t.a), e2 = sub(t.c, t.a);
                const Vec3 p = cross(dir, e2);
                const float det = dot(e1, p);
                if (std::fabs(det) < 1e-9f) continue;
                const float inv = 1.0f / det;
                const Vec3 s = sub(start, t.a);
                const float u = dot(s, p) * inv;
                if (u < 0 || u > 1) continue;
                const Vec3 q = cross(s, e1);
                const float v = dot(dir, q) * inv;
                if (v < 0 || u + v > 1) continue;
                const float time = dot(e2, q) * inv;
                if (time < 0 || time > 1 || time >= best) continue;
                best = time;
                best_normal = cross(e1, e2);
                best_tag = t.tag;
                best_owner = t.owner;
            }
    if (best > 1) return std::nullopt;
    const float len = std::sqrt(dot(best_normal, best_normal));
    for (float& c : best_normal) c /= len;
    if (dot(best_normal, dir) > 0)
        for (float& c : best_normal) c = -c;
    BspHit hit;
    hit.time = best;
    hit.location = {start[0] + dir[0] * best, start[1] + dir[1] * best, start[2] + dir[2] * best};
    hit.normal = best_normal;
    hit.tag = best_tag;
    hit.owner = best_owner;
    return hit;
}

}  // namespace lapifors::unreal
