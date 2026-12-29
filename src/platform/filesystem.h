// filesystem.h - virtual paths over game directories, read/write,
// directory listing, and file watching for hot reload (menus, shaders,
// materials, scripts). Paths use forward slashes, case-insensitive
// lookup on Windows via the OS.
#pragma once

#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // GetModuleFileNameW (ExeDir)
#endif

namespace ne::platform {

namespace fs = std::filesystem;

struct FileData {
    std::vector<uint8_t> bytes;
    bool Ok() const { return !bytes.empty(); }
    std::string Text() const {
        return std::string(bytes.begin(), bytes.end());
    }
};

class FileSystem {
public:
    // Search roots in priority order (mod dir first, then base game).
    void AddRoot(fs::path root) { m_roots.push_back(std::move(root)); }
    const std::vector<fs::path>& Roots() const { return m_roots; }

    // Resolve a virtual path ("ui_mp/lobby.menu") to a real path, or
    // empty if no root contains it.
    fs::path Resolve(const std::string& virtualPath) const {
        for (const auto& root : m_roots) {
            fs::path p = root / virtualPath;
            std::error_code ec;
            if (fs::is_regular_file(p, ec)) return p;
        }
        return {};
    }
    bool Exists(const std::string& vp) const { return !Resolve(vp).empty(); }

    FileData Read(const std::string& virtualPath) const {
        fs::path p = Resolve(virtualPath);
        if (p.empty()) return {};
        // Explicit wide path on Windows: some MinGW STLs lack
        // the C++17 fstream(std::filesystem::path) overload.
#ifdef _WIN32
        std::ifstream in(p, std::ios::binary | std::ios::ate);
#else
        std::ifstream in(p, std::ios::binary | std::ios::ate);
#endif
        if (!in) return {};
        FileData d;
        d.bytes.resize(size_t(in.tellg()));
        in.seekg(0);
        in.read(reinterpret_cast<char*>(d.bytes.data()),
                std::streamsize(d.bytes.size()));
        return d;
    }
    std::string ReadText(const std::string& vp) const { return Read(vp).Text(); }

    // Writes go to the first root (the writable mod/user dir).
    bool Write(const std::string& virtualPath, const void* data, size_t size) {
        if (m_roots.empty()) return false;
        fs::path p = m_roots.front() / virtualPath;
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
#ifdef _WIN32
        std::ofstream out(p,
                          std::ios::binary | std::ios::trunc);
#else
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
#endif
        if (!out) return false;
        out.write(static_cast<const char*>(data), std::streamsize(size));
        return bool(out);
    }
    bool WriteText(const std::string& vp, const std::string& text) {
        return Write(vp, text.data(), text.size());
    }

    // All virtual paths under a directory with an extension (".menu").
    std::vector<std::string> List(const std::string& dir,
                                  const std::string& ext = "") const {
        std::vector<std::string> out;
        for (const auto& root : m_roots) {
            std::error_code ec;
            for (auto& e : fs::recursive_directory_iterator(root / dir, ec)) {
                if (!e.is_regular_file(ec)) continue;
                if (!ext.empty() && e.path().extension() != ext) continue;
                out.push_back(fs::relative(e.path(), root, ec).generic_string());
            }
        }
        return out;
    }

    int64_t ModTime(const std::string& virtualPath) const {
        fs::path p = Resolve(virtualPath);
        if (p.empty()) return 0;
        std::error_code ec;
        auto t = fs::last_write_time(p, ec);
        return ec ? 0 : t.time_since_epoch().count();
    }

    // --- hot reload watching (poll-based; cheap, portable) ----------------
    using ChangeFn = std::function<void(const std::string& virtualPath)>;
    void Watch(const std::string& virtualPath, ChangeFn fn) {
        m_watches[virtualPath] = {ModTime(virtualPath), std::move(fn)};
    }
    void Unwatch(const std::string& vp) { m_watches.erase(vp); }
    // Call ~4x/sec. Fires callbacks for files whose mtime changed.
    void PollWatches() {
        for (auto& [path, w] : m_watches) {
            int64_t t = ModTime(path);
            if (t != 0 && t != w.mtime) {
                w.mtime = t;
                if (w.fn) w.fn(path);
            }
        }
    }

    static fs::path ExeDir() {
#ifdef _WIN32
        wchar_t buf[32768];
        DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(sizeof(buf) /
                                                        sizeof(buf[0])));
        if (n > 0 && n < sizeof(buf) / sizeof(buf[0]))
            return fs::path(buf).parent_path();
#else
        std::error_code ec;
        auto p = fs::read_symlink("/proc/self/exe", ec); // Linux dev
        if (!ec) return p.parent_path();
#endif
        return fs::current_path();
    }
    static std::string Extension(const std::string& path) {
        auto dot = path.find_last_of('.');
        auto slash = path.find_last_of('/');
        if (dot == std::string::npos ||
            (slash != std::string::npos && dot < slash)) return {};
        std::string ext = path.substr(dot);
        for (char& c : ext) c = char(std::tolower((unsigned char)c));
        return ext;
    }
    static std::string Stem(const std::string& path) {
        auto slash = path.find_last_of('/');
        std::string name = slash == std::string::npos
                               ? path : path.substr(slash + 1);
        auto dot = name.find_last_of('.');
        return dot == std::string::npos ? name : name.substr(0, dot);
    }

private:
    struct WatchEntry { int64_t mtime; ChangeFn fn; };
    std::vector<fs::path> m_roots;
    std::unordered_map<std::string, WatchEntry> m_watches;
};

} // namespace ne::platform
