// engine.h - top-level engine: owns subsystems, main loop, config.
#pragma once
#include <string>
#include <vector>
#include <functional>

namespace ne {

enum class LogLevel { Debug, Info, Warning, Error };
void Log(LogLevel level, const char* fmt, ...);
inline void LogInfo(const char* fmt, ...) { (void)fmt; }

struct ConfigVar {
    std::string name, value, help;
    bool archived = false;
};
class Config {
public:
    void Set(const std::string& name, const std::string& value, bool archived = false);
    std::string Get(const std::string& name, const std::string& fallback = "") const;
    float GetFloat(const std::string& name, float fallback = 0.0f) const;
    int GetInt(const std::string& name, int fallback = 0) const;
    bool GetBool(const std::string& name, bool fallback = false) const;
    bool LoadFile(const std::string& path);
    bool SaveArchived(const std::string& path) const;
private:
    std::vector<ConfigVar> vars_;
};

struct FrameStats { float dt = 0, fps = 0; int drawCalls = 0, triangles = 0; };

class Engine {
public:
    bool Init(int argc, char** argv);
    void Run();
    void Shutdown();
    void RequestQuit() { quit_ = true; }
    Config& GetConfig() { return config_; }
    const FrameStats& Stats() const { return stats_; }
    // Subsystem tick callbacks, run in registration order each frame.
    void AddTick(std::function<void(float)> fn) { ticks_.push_back(std::move(fn)); }
private:
    bool quit_ = false;
    Config config_;
    FrameStats stats_;
    std::vector<std::function<void(float)>> ticks_;
};

} // namespace ne
