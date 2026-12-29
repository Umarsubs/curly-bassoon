// timer.h - high-resolution clock, frame delta, fixed-step accumulator,
// FPS smoothing. All times in seconds (double for absolute, float delta).
#pragma once

#include <chrono>
#include <cstdint>

namespace ne::platform {

class Timer {
public:
    Timer() : m_start(Clock::now()), m_last(m_start) {}

    // Call once per frame. Returns clamped delta seconds.
    float Tick(float maxDelta = 0.1f) {
        auto now = Clock::now();
        double dt = std::chrono::duration<double>(now - m_last).count();
        m_last = now;
        m_elapsed = std::chrono::duration<double>(now - m_start).count();
        m_rawDelta = float(dt);
        m_delta = float(dt > maxDelta ? maxDelta : dt);
        // Exponential FPS smoothing.
        if (dt > 0) m_fps += (float(1.0 / dt) - m_fps) * 0.05f;
        ++m_frame;
        return m_delta;
    }

    double Elapsed() const { return m_elapsed; }
    float Delta() const { return m_delta; }
    float RawDelta() const { return m_rawDelta; }
    float Fps() const { return m_fps; }
    uint64_t Frame() const { return m_frame; }

    static double NowSeconds() {
        static const auto epoch = Clock::now();
        return std::chrono::duration<double>(Clock::now() - epoch).count();
    }

private:
    using Clock = std::chrono::steady_clock;
    Clock::time_point m_start, m_last;
    double m_elapsed = 0;
    float m_delta = 0, m_rawDelta = 0, m_fps = 60.0f;
    uint64_t m_frame = 0;
};

// Fixed-timestep simulation driver (physics/game logic at e.g. 60 Hz
// regardless of render rate, with interpolation alpha for rendering).
struct FixedStep {
    double step = 1.0 / 60.0;
    double accumulator = 0;
    int maxSteps = 5;

    // Returns how many fixed updates to run this frame; alpha() is the
    // render interpolation factor between the last two states.
    int Advance(double frameDelta) {
        accumulator += frameDelta;
        int steps = 0;
        while (accumulator >= step && steps < maxSteps) {
            accumulator -= step;
            ++steps;
        }
        if (steps == maxSteps) accumulator = 0; // spiral-of-death guard
        return steps;
    }
    float Alpha() const { return float(accumulator / step); }
};

// Scoped CPU profiler marker (cheap; feeds the debug overlay).
struct ScopedTimer {
    const char* name;
    double start;
    double* outMs;
    ScopedTimer(const char* n, double* out)
        : name(n), start(Timer::NowSeconds()), outMs(out) {}
    ~ScopedTimer() {
        if (outMs) *outMs = (Timer::NowSeconds() - start) * 1000.0;
    }
};

} // namespace ne::platform
