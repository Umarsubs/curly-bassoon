// spatial_grid.h - uniform 2D (XY, Z-up world) hash grid for
// broadphase partitioning: collision brushes (props/buildings),
// dynamic capsules (bots), render items. Header-only, no renderer
// dependency, headless-testable.
//
// An item is an int id + world Bounds, inserted into every cell its
// XY footprint overlaps. Items spanning too many cells, degenerate
// bounds (unset/point) and non-finite bounds go to an overflow list
// that every query returns - correctness never depends on bounds
// being sane, only speed does. Queries dedupe multi-cell items with
// a visit stamp (no per-query allocation beyond the caller's out
// vector) and count what they examined, so before/after candidate
// numbers are measurable instead of guessed.
//
// Queries are clipped to the occupied bounds first: a ray with
// maxDist 1e6 or a radius query over the whole map costs occupied
// cells, not empty space.
#pragma once

#include <core/math.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ne {

struct SpatialGridStats {
    int items = 0;        // live items (cells + overflow)
    int cells = 0;        // occupied cells
    int cellEntries = 0;  // id slots across all cells
    int overflow = 0;     // always-returned items
    int64_t queries = 0;
    int64_t cellsVisited = 0;
    int64_t candidatesExamined = 0; // cell entries seen, dupes incl.
    int64_t candidatesReturned = 0; // after dedupe
    float cellSize = 0.0f;
};

class SpatialGrid {
public:
    // Items covering more cells than this go to overflow (a terrain-
    // sized brush would otherwise pollute every cell it crosses).
    static constexpr int kMaxCellsPerItem = 64;

    explicit SpatialGrid(float cellSize = 16.0f) { Reset(cellSize); }

    void Reset(float cellSize) {
        cellSize_ = std::clamp(cellSize, 0.5f, 4096.0f);
        cells_.clear();
        bounds_.clear();
        present_.clear();
        inOverflow_.clear();
        overflow_.clear();
        stamps_.clear();
        stamp_ = 0;
        itemCount_ = 0;
        cellEntries_ = 0;
        occupied_ = {{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        ResetQueryStats();
    }
    void Clear() { Reset(cellSize_); }
    float CellSize() const { return cellSize_; }
    int ItemCount() const { return itemCount_; }
    bool Empty() const { return itemCount_ == 0; }
    Bounds OccupiedBounds() const { return occupied_; }

    // Cell size that puts ~1 item per cell for n items spread over
    // extent metres, clamped to sane broadphase sizes.
    static float AutoCellSize(float extentMeters, int itemCount) {
        if (itemCount <= 1 || !(extentMeters > 0.0f)) return 16.0f;
        float side = extentMeters / std::sqrt(float(itemCount));
        return std::clamp(side, 4.0f, 64.0f);
    }

    // Rebuild from dense bounds (id = index). cellSize <= 0 = auto
    // from the union extent. This is the static-world path: brushes
    // are added in bulk, the grid builds once on first query.
    void Rebuild(const std::vector<Bounds>& all, float cellSize = 0.0f) {
        Bounds uni{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        for (const Bounds& b : all)
            if (Sane(b)) Grow(uni, b);
        float extent = std::max(uni.maxs.x - uni.mins.x,
                                uni.maxs.y - uni.mins.y);
        Reset(cellSize > 0.0f
                  ? cellSize
                  : AutoCellSize(extent, int(all.size())));
        for (int i = 0; i < int(all.size()); ++i) Insert(i, all[i]);
    }

    void Insert(int id, const Bounds& b) {
        if (id < 0) return;
        if (id < int(present_.size()) && present_[id]) Remove(id);
        EnsureSlot(id);
        bounds_[id] = b;
        present_[id] = 1;
        ++itemCount_;
        if (!Sane(b)) { // degenerate / non-finite: always returned
            inOverflow_[id] = 1;
            overflow_.push_back(id);
            return;
        }
        Grow(occupied_, b);
        int x0, y0, x1, y1;
        CellRange(b, x0, y0, x1, y1);
        int64_t span = int64_t(x1 - x0 + 1) * int64_t(y1 - y0 + 1);
        if (span > kMaxCellsPerItem) {
            inOverflow_[id] = 1;
            overflow_.push_back(id);
            return;
        }
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                cells_[Key(x, y)].push_back(id);
                ++cellEntries_;
            }
    }

    void Remove(int id) {
        if (id < 0 || id >= int(present_.size()) || !present_[id])
            return;
        present_[id] = 0;
        --itemCount_;
        if (inOverflow_[id]) {
            inOverflow_[id] = 0;
            overflow_.erase(std::remove(overflow_.begin(),
                                         overflow_.end(), id),
                            overflow_.end());
            return;
        }
        int x0, y0, x1, y1;
        CellRange(bounds_[id], x0, y0, x1, y1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                auto it = cells_.find(Key(x, y));
                if (it == cells_.end()) continue;
                auto& v = it->second;
                auto before = v.size();
                v.erase(std::remove(v.begin(), v.end(), id), v.end());
                cellEntries_ -= int(before - v.size());
                if (v.empty()) cells_.erase(it);
            }
        // occupied_ only grows between rebuilds; a stale (larger)
        // clip box costs a few empty-cell visits, never correctness.
    }

    // Dynamic items (bots): move = remove + insert. Cheap at bot
    // counts; static worlds should Rebuild instead.
    void Update(int id, const Bounds& b) {
        Remove(id);
        Insert(id, b);
    }

    bool Contains(int id) const {
        return id >= 0 && id < int(present_.size()) && present_[id];
    }
    const Bounds* ItemBounds(int id) const {
        return Contains(id) ? &bounds_[id] : nullptr;
    }

    // ---- queries (out is cleared, ids deduped, order = cell order;
    // callers needing stable order sort) --------------------------

    void QueryAabb(const Bounds& box, std::vector<int>& out) const {
        BeginQuery(out);
        Bounds clipped;
        if (ClipToOccupied(box, clipped)) {
            int x0, y0, x1, y1;
            CellRange(clipped, x0, y0, x1, y1);
            int64_t range = int64_t(x1 - x0 + 1) * int64_t(y1 - y0 + 1);
            if (range <= int64_t(cells_.size()) * 4 + 1024) {
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x) VisitCell(x, y, out);
            } else {
                // Huge box, sparse grid: walk occupied cells instead
                // of hashing mostly-empty space.
                for (const auto& kv : cells_) {
                    int cx, cy;
                    Unkey(kv.first, cx, cy);
                    if (cx < x0 || cx > x1 || cy < y0 || cy > y1)
                        continue;
                    VisitEntries(kv.second, out);
                }
            }
        }
        FinishQuery(out);
    }

    void QueryPoint(Vec3 p, std::vector<int>& out) const {
        QueryAabb({{p.x, p.y, p.z}, {p.x, p.y, p.z}}, out);
    }

    // Items whose XY footprint comes within radius of center
    // (closest-point test, so big items count by their edge).
    void QueryRadius(Vec3 center, float radius,
                     std::vector<int>& out) const {
        radius = std::max(radius, 0.0f);
        QueryAabb({{center.x - radius, center.y - radius, center.z},
                   {center.x + radius, center.y + radius, center.z}},
                  out);
        // Overflow items stay (their bounds may be meaningless);
        // cell items get the exact circle test.
        float r2 = radius * radius;
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [&](int id) {
                                     if (inOverflow_[id]) return false;
                                     const Bounds& b = bounds_[id];
                                     float dx = std::max(
                                         {b.mins.x - center.x, 0.0f,
                                          center.x - b.maxs.x});
                                     float dy = std::max(
                                         {b.mins.y - center.y, 0.0f,
                                          center.y - b.maxs.y});
                                     return dx * dx + dy * dy > r2;
                                 }),
                  out.end());
    }

    // Items in cells the XY segment passes through (Amanatides-Woo
    // DDA), clipped to occupied bounds. pad > 0 widens the sweep
    // (capsule radius): sampled AABB queries along the segment.
    void QuerySegment(Vec3 a, Vec3 b, float pad,
                      std::vector<int>& out) const {
        BeginQuery(out);
        if (pad > 0.0f) {
            float len = (b - a).Length();
            int steps = int(std::clamp(len / (cellSize_ * 0.5f) + 1.0f,
                                       1.0f, 8192.0f));
            for (int i = 0; i <= steps; ++i) {
                Vec3 p = a + (b - a) * (float(i) / float(steps));
                Bounds box{{p.x - pad, p.y - pad, p.z},
                           {p.x + pad, p.y + pad, p.z}};
                Bounds clipped;
                if (!ClipToOccupied(box, clipped)) continue;
                int x0, y0, x1, y1;
                CellRange(clipped, x0, y0, x1, y1);
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x) VisitCell(x, y, out);
            }
            FinishQuery(out);
            return;
        }
        // Clip segment to occupied XY box (slab test) so a 1e6 m
        // ray only walks cells that exist.
        float t0 = 0.0f, t1 = 1.0f;
        const float o[2] = {a.x, a.y};
        const float d[2] = {b.x - a.x, b.y - a.y};
        const float lo[2] = {occupied_.mins.x, occupied_.mins.y};
        const float hi[2] = {occupied_.maxs.x, occupied_.maxs.y};
        bool ok = itemCount_ > int(overflow_.size());
        for (int i = 0; ok && i < 2; ++i) {
            if (std::fabs(d[i]) < 1e-9f) {
                if (o[i] < lo[i] || o[i] > hi[i]) ok = false;
                continue;
            }
            float ta = (lo[i] - o[i]) / d[i];
            float tb = (hi[i] - o[i]) / d[i];
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
            if (t0 > t1) ok = false;
        }
        if (ok) {
            Vec3 p0 = a + (b - a) * t0;
            Vec3 p1 = a + (b - a) * t1;
            int cx = CellOf(p0.x), cy = CellOf(p0.y);
            const int endX = CellOf(p1.x), endY = CellOf(p1.y);
            const float dx = p1.x - p0.x, dy = p1.y - p0.y;
            const int stepX = dx > 0 ? 1 : -1;
            const int stepY = dy > 0 ? 1 : -1;
            const float tDeltaX =
                std::fabs(dx) > 1e-9f ? cellSize_ / std::fabs(dx) : 1e30f;
            const float tDeltaY =
                std::fabs(dy) > 1e-9f ? cellSize_ / std::fabs(dy) : 1e30f;
            auto boundary = [&](float p, int cell, int step) {
                float edge = step > 0 ? float(cell + 1) * cellSize_
                                      : float(cell) * cellSize_;
                return edge - p; // signed distance along that axis
            };
            float tMaxX = std::fabs(dx) > 1e-9f
                              ? std::fabs(boundary(p0.x, cx, stepX) / dx)
                              : 1e30f;
            float tMaxY = std::fabs(dy) > 1e-9f
                              ? std::fabs(boundary(p0.y, cy, stepY) / dy)
                              : 1e30f;
            // Step cap: diagonal of occupied cells + slack. The clip
            // already bounds this; the cap is belt-and-braces.
            int maxSteps = std::abs(endX - cx) + std::abs(endY - cy) + 2;
            for (int s = 0; s <= maxSteps; ++s) {
                VisitCell(cx, cy, out);
                if (cx == endX && cy == endY) break;
                if (tMaxX < tMaxY) {
                    cx += stepX;
                    tMaxX += tDeltaX;
                } else {
                    cy += stepY;
                    tMaxY += tDeltaY;
                }
            }
        }
        FinishQuery(out);
    }

    SpatialGridStats Stats() const {
        SpatialGridStats s = stats_;
        s.items = itemCount_;
        s.cells = int(cells_.size());
        s.cellEntries = cellEntries_;
        s.overflow = int(overflow_.size());
        s.cellSize = cellSize_;
        return s;
    }
    void ResetQueryStats() const {
        stats_.queries = 0;
        stats_.cellsVisited = 0;
        stats_.candidatesExamined = 0;
        stats_.candidatesReturned = 0;
    }

private:
    static bool Sane(const Bounds& b) {
        return std::isfinite(b.mins.x) && std::isfinite(b.mins.y) &&
               std::isfinite(b.maxs.x) && std::isfinite(b.maxs.y) &&
               b.maxs.x > b.mins.x && b.maxs.y > b.mins.y &&
               b.maxs.x - b.mins.x < 1e7f && b.maxs.y - b.mins.y < 1e7f;
    }
    static void Grow(Bounds& uni, const Bounds& b) {
        uni.mins.x = std::min(uni.mins.x, b.mins.x);
        uni.mins.y = std::min(uni.mins.y, b.mins.y);
        uni.mins.z = std::min(uni.mins.z, b.mins.z);
        uni.maxs.x = std::max(uni.maxs.x, b.maxs.x);
        uni.maxs.y = std::max(uni.maxs.y, b.maxs.y);
        uni.maxs.z = std::max(uni.maxs.z, b.maxs.z);
    }
    void EnsureSlot(int id) {
        if (id < int(present_.size())) return;
        size_t n = size_t(id) + 1;
        bounds_.resize(n);
        present_.resize(n, 0);
        inOverflow_.resize(n, 0);
        stamps_.resize(n, 0);
    }
    int CellOf(float v) const {
        return int(std::floor(v / cellSize_));
    }
    void CellRange(const Bounds& b, int& x0, int& y0, int& x1,
                   int& y1) const {
        x0 = CellOf(b.mins.x);
        y0 = CellOf(b.mins.y);
        // maxs exactly on a boundary does not occupy the next cell.
        x1 = CellOf(b.maxs.x - 1e-4f);
        y1 = CellOf(b.maxs.y - 1e-4f);
        if (x1 < x0) x1 = x0;
        if (y1 < y0) y1 = y0;
    }
    static int64_t Key(int x, int y) {
        return (int64_t(uint32_t(x)) << 32) | uint32_t(y);
    }
    static void Unkey(int64_t k, int& x, int& y) {
        x = int(int32_t(uint32_t(k >> 32)));
        y = int(int32_t(uint32_t(k)));
    }
    bool ClipToOccupied(const Bounds& box, Bounds& out) const {
        if (itemCount_ <= int(overflow_.size())) return false;
        out.mins.x = std::max(box.mins.x, occupied_.mins.x);
        out.mins.y = std::max(box.mins.y, occupied_.mins.y);
        out.mins.z = box.mins.z;
        out.maxs.x = std::min(box.maxs.x, occupied_.maxs.x);
        out.maxs.y = std::min(box.maxs.y, occupied_.maxs.y);
        out.maxs.z = box.maxs.z;
        return out.maxs.x >= out.mins.x && out.maxs.y >= out.mins.y;
    }
    void BeginQuery(std::vector<int>& out) const {
        out.clear();
        ++stats_.queries;
        if (++stamp_ == 0) { // wrapped: reset all stamps
            std::fill(stamps_.begin(), stamps_.end(), 0);
            stamp_ = 1;
        }
    }
    void VisitEntries(const std::vector<int>& entries,
                      std::vector<int>& out) const {
        ++stats_.cellsVisited;
        stats_.candidatesExamined += int64_t(entries.size());
        for (int id : entries) {
            if (id < int(stamps_.size()) && stamps_[id] != stamp_) {
                stamps_[id] = stamp_;
                out.push_back(id);
            }
        }
    }
    void VisitCell(int x, int y, std::vector<int>& out) const {
        auto it = cells_.find(Key(x, y));
        if (it != cells_.end()) VisitEntries(it->second, out);
        else ++stats_.cellsVisited;
    }
    void FinishQuery(std::vector<int>& out) const {
        for (int id : overflow_) {
            ++stats_.candidatesExamined;
            if (stamps_[id] != stamp_) {
                stamps_[id] = stamp_;
                out.push_back(id);
            }
        }
        stats_.candidatesReturned += int64_t(out.size());
    }

    float cellSize_ = 16.0f;
    std::unordered_map<int64_t, std::vector<int>> cells_;
    std::vector<Bounds> bounds_;
    std::vector<char> present_, inOverflow_;
    std::vector<int> overflow_;
    Bounds occupied_{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
    int itemCount_ = 0;
    int cellEntries_ = 0;
    mutable std::vector<uint32_t> stamps_;
    mutable uint32_t stamp_ = 0;
    mutable SpatialGridStats stats_{};
};

} // namespace ne
