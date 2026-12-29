// frame_stats.h - rolling frame-time statistics + the F4 overlay
// text. Pure data (no renderer/window), so the maths and the exact
// overlay lines are unit-testable headless; the app feeds it one
// sample per presented frame and draws Lines() with the bitmap font.
//
// Percentiles come from a fixed ring of the last kCapacity frame
// times (sorted copy on demand - the overlay asks once per frame,
// 240 floats is nothing). "1% low" is the FPS equivalent of the
// worst-1% frame times, the number that actually feels like
// stutter, unlike the average.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace ne {

struct FrameSample {
    float dtSeconds = 0.0f;
    int drawCalls = 0;
    int triangles = 0;
    int culled = 0;
};

class FrameStatsTracker {
public:
    static constexpr int kCapacity = 240;

    bool visible = false; // F4 toggles; seeded from settings
    void Toggle() { visible = !visible; }

    // One presented frame. Non-finite / non-positive dt is ignored
    // (first frame, debugger pause); a hitch is kept but capped at
    // 1s so one alt-tab does not poison the window for 240 frames.
    void Push(float dtSeconds, int drawCalls = 0, int triangles = 0,
              int culled = 0) {
        if (!std::isfinite(dtSeconds) || dtSeconds <= 0.0f) return;
        FrameSample s;
        s.dtSeconds = std::min(dtSeconds, 1.0f);
        s.drawCalls = std::max(0, drawCalls);
        s.triangles = std::max(0, triangles);
        s.culled = std::max(0, culled);
        ring_[head_] = s;
        head_ = (head_ + 1) % kCapacity;
        if (count_ < kCapacity) ++count_;
        last_ = s;
        // Smoothed FPS for the headline number (fast enough to react,
        // slow enough to read): EMA over ~30 frames.
        float inst = 1.0f / s.dtSeconds;
        fpsEma_ = fpsEma_ <= 0.0f ? inst : fpsEma_ + (inst - fpsEma_) * 0.05f;
    }

    int SampleCount() const { return count_; }
    const FrameSample& Last() const { return last_; }
    float Fps() const { return fpsEma_; }
    float FrameMs() const { return last_.dtSeconds * 1000.0f; }

    float AvgMs() const {
        if (!count_) return 0.0f;
        double sum = 0;
        for (int i = 0; i < count_; ++i) sum += ring_[i].dtSeconds;
        return float(sum / count_ * 1000.0);
    }
    float AvgFps() const {
        float ms = AvgMs();
        return ms > 0.0f ? 1000.0f / ms : 0.0f;
    }
    // p in [0,100]: frame time that p% of frames beat (ms).
    float PercentileMs(float p) const {
        if (!count_) return 0.0f;
        float sorted[kCapacity];
        for (int i = 0; i < count_; ++i) sorted[i] = ring_[i].dtSeconds;
        std::sort(sorted, sorted + count_);
        float rank = std::clamp(p, 0.0f, 100.0f) / 100.0f *
                     float(count_ - 1);
        int lo = int(rank);
        int hi = std::min(lo + 1, count_ - 1);
        float frac = rank - float(lo);
        return (sorted[lo] * (1.0f - frac) + sorted[hi] * frac) * 1000.0f;
    }
    float P95Ms() const { return PercentileMs(95.0f); }
    float P99Ms() const { return PercentileMs(99.0f); }
    float WorstMs() const { return PercentileMs(100.0f); }
    // FPS of the average of the worst 1% of frames (at least one):
    // a single 100ms hitch in 100 frames reads as a 10 FPS low,
    // where an interpolated p99 would hide it between samples.
    float OnePercentLowFps() const {
        if (!count_) return 0.0f;
        float sorted[kCapacity];
        for (int i = 0; i < count_; ++i) sorted[i] = ring_[i].dtSeconds;
        std::sort(sorted, sorted + count_);
        int worst = std::max(1, (count_ + 99) / 100);
        double sum = 0;
        for (int i = 0; i < worst; ++i) sum += sorted[count_ - 1 - i];
        double avgMs = sum / worst * 1000.0;
        return avgMs > 0.0 ? float(1000.0 / avgMs) : 0.0f;
    }
    // Frame-time graph: last n samples, oldest first, normalised so
    // 33.3ms (30 FPS) = 1.0. The overlay draws these as bars.
    std::vector<float> GraphBars(int n = 60) const {
        std::vector<float> bars;
        int take = std::min(n, count_);
        bars.reserve((size_t)take);
        for (int i = take - 1; i >= 0; --i) {
            int idx = (head_ - 1 - i) % kCapacity;
            if (idx < 0) idx += kCapacity;
            bars.push_back(std::clamp(ring_[idx].dtSeconds / 0.0333f,
                                      0.0f, 1.5f));
        }
        return bars;
    }

    // Overlay lines (ASCII, uppercase-friendly for the 5x7 font).
    // extra is an optional caller line (resolution/quality summary).
    std::vector<std::string> Lines(const std::string& extra = "") const {
        return Lines(extra.empty()
                         ? std::vector<std::string>{}
                         : std::vector<std::string>{extra});
    }
    // Multi-line variant: caller lines appended verbatim (quality
    // summary, then the renderer's cull/memory perf lines).
    std::vector<std::string> Lines(
        const std::vector<std::string>& extraLines) const {
        std::vector<std::string> lines;
        char buf[160];
        std::snprintf(buf, sizeof(buf), "FPS %.0f  %.1f MS",
                      (double)Fps(), (double)FrameMs());
        lines.emplace_back(buf);
        std::snprintf(buf, sizeof(buf),
                      "AVG %.0f  P95 %.1f MS  1%% LOW %.0f",
                      (double)AvgFps(), (double)P95Ms(),
                      (double)OnePercentLowFps());
        lines.emplace_back(buf);
        std::snprintf(buf, sizeof(buf), "DRAW %d  TRI %dK  CULLED %d",
                      last_.drawCalls, last_.triangles / 1000,
                      last_.culled);
        lines.emplace_back(buf);
        for (const std::string& extra : extraLines)
            if (!extra.empty()) lines.push_back(extra);
        return lines;
    }

private:
    FrameSample ring_[kCapacity]{};
    int head_ = 0;
    int count_ = 0;
    FrameSample last_{};
    float fpsEma_ = 0.0f;
};

} // namespace ne
