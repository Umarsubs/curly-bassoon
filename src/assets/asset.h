// asset.h - asset registry: typed handles, name lookup, async loading
// on a worker thread, hot-reload invalidation, reference lifetimes.
// Loaders register by extension; game code only holds Handle<T>.
#pragma once

#include "../platform/filesystem.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <typeindex>
#include <unordered_map>
#include <vector>

namespace ne::assets {

template <typename T>
struct Handle {
    uint32_t id = 0; // 0 = null
    bool Valid() const { return id != 0; }
    bool operator==(Handle o) const { return id == o.id; }
    bool operator!=(Handle o) const { return id != o.id; }
};

enum class LoadState : uint8_t { Empty, Loading, Ready, Failed };

struct AssetRecord {
    std::string name;                 // virtual path, the identity
    std::type_index type = typeid(void);
    std::atomic<LoadState> state{LoadState::Empty};
    std::shared_ptr<void> data;       // type-erased payload
    uint32_t generation = 0;          // bumped on hot reload
    std::string error;
};

class AssetRegistry {
public:
    using LoaderFn = std::function<std::shared_ptr<void>(
        const std::string& name, const platform::FileData& file,
        std::string& error)>;

    explicit AssetRegistry(platform::FileSystem& fs) : m_fs(fs) {
        m_worker = std::thread([this] { WorkerLoop(); });
    }
    ~AssetRegistry() {
        { std::lock_guard lk(m_mutex); m_quit = true; }
        m_cv.notify_all();
        if (m_worker.joinable()) m_worker.join();
    }
    AssetRegistry(const AssetRegistry&) = delete;
    AssetRegistry& operator=(const AssetRegistry&) = delete;

    template <typename T>
    void RegisterLoader(const std::string& extension,
                        std::function<std::shared_ptr<T>(
                            const std::string&, const platform::FileData&,
                            std::string&)> fn) {
        std::lock_guard lk(m_mutex);
        m_loaders[extension] = [fn](const std::string& n,
                                     const platform::FileData& f,
                                     std::string& e) -> std::shared_ptr<void> {
            return fn(n, f, e);
        };
        m_loaderTypes[extension] = std::type_index(typeid(T));
    }

    // Async load (returns immediately; poll State/Get).
    template <typename T>
    Handle<T> Load(const std::string& name) {
        uint32_t id = Intern(name, std::type_index(typeid(T)));
        QueueLoad(id);
        return {id};
    }
    // Blocking load (startup, lobby entry).
    template <typename T>
    Handle<T> LoadSync(const std::string& name) {
        Handle<T> h = Load<T>(name);
        while (State(h) == LoadState::Loading) std::this_thread::yield();
        return h;
    }

    template <typename T>
    std::shared_ptr<T> Get(Handle<T> h) const {
        std::lock_guard lk(m_mutex);
        if (!h.Valid() || h.id > m_records.size()) return nullptr;
        const AssetRecord& r = m_records[h.id - 1];
        if (r.state != LoadState::Ready) return nullptr;
        return std::static_pointer_cast<T>(r.data);
    }
    template <typename T>
    LoadState State(Handle<T> h) const {
        std::lock_guard lk(m_mutex);
        if (!h.Valid() || h.id > m_records.size()) return LoadState::Failed;
        return m_records[h.id - 1].state.load();
    }
    template <typename T>
    uint32_t Generation(Handle<T> h) const {
        std::lock_guard lk(m_mutex);
        return h.Valid() && h.id <= m_records.size()
                   ? m_records[h.id - 1].generation : 0;
    }

    // Hot reload: re-queue every asset whose file changed on disk.
    // Call from the filesystem watch callback.
    void Reload(const std::string& name) {
        std::lock_guard lk(m_mutex);
        auto it = m_byName.find(name);
        if (it == m_byName.end()) return;
        AssetRecord& r = m_records[it->second - 1];
        r.generation++;
        r.state = LoadState::Loading;
        m_queue.push(it->second);
        m_cv.notify_one();
    }
    void WatchAllForReload() {
        std::vector<std::string> names;
        { std::lock_guard lk(m_mutex);
          for (auto& [n, id] : m_byName) names.push_back(n); }
        for (auto& n : names)
            m_fs.Watch(n, [this](const std::string& p) { Reload(p); });
    }

    size_t Count() const {
        std::lock_guard lk(m_mutex);
        return m_records.size();
    }

private:
    uint32_t Intern(const std::string& name, std::type_index type) {
        std::lock_guard lk(m_mutex);
        auto it = m_byName.find(name);
        if (it != m_byName.end()) return it->second;
        m_records.emplace_back();
        AssetRecord& r = m_records.back();
        r.name = name; r.type = type;
        uint32_t id = uint32_t(m_records.size());
        m_byName[name] = id;
        return id;
    }
    void QueueLoad(uint32_t id) {
        std::lock_guard lk(m_mutex);
        AssetRecord& r = m_records[id - 1];
        if (r.state == LoadState::Ready || r.state == LoadState::Loading)
            return;
        r.state = LoadState::Loading;
        m_queue.push(id);
        m_cv.notify_one();
    }
    void WorkerLoop() {
        for (;;) {
            uint32_t id;
            {
                std::unique_lock lk(m_mutex);
                m_cv.wait(lk, [&] { return m_quit || !m_queue.empty(); });
                if (m_quit) return;
                id = m_queue.front(); m_queue.pop();
            }
            std::string name;
            { std::lock_guard lk(m_mutex); name = m_records[id - 1].name; }
            std::string ext = platform::FileSystem::Extension(name);
            LoaderFn loader;
            { std::lock_guard lk(m_mutex);
              auto it = m_loaders.find(ext);
              if (it != m_loaders.end()) loader = it->second; }
            std::string error;
            std::shared_ptr<void> data;
            if (!loader) {
                error = "no loader for extension " + ext;
            } else {
                platform::FileData file = m_fs.Read(name);
                if (!file.Ok() && !m_fs.Exists(name))
                    error = "file not found: " + name;
                else
                    data = loader(name, file, error);
            }
            std::lock_guard lk(m_mutex);
            AssetRecord& r = m_records[id - 1];
            r.data = std::move(data);
            r.error = std::move(error);
            r.state = r.data ? LoadState::Ready : LoadState::Failed;
        }
    }

    platform::FileSystem& m_fs;
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<AssetRecord> m_records; // deque: records hold std::atomic (non-movable), addresses stay stable
    std::unordered_map<std::string, uint32_t> m_byName;
    std::unordered_map<std::string, LoaderFn> m_loaders;
    std::unordered_map<std::string, std::type_index> m_loaderTypes;
    std::queue<uint32_t> m_queue;
    std::thread m_worker;
    bool m_quit = false;
};

} // namespace ne::assets
