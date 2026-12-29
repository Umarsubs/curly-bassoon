// audio_output.cpp - AudioEngine implementation.
//
// Windows: a render thread owns all WASAPI/COM objects (COM is
// initialized on that thread), opens the default render endpoint in
// shared mode requesting float32 stereo 48 kHz with
// AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | SRC_DEFAULT_QUALITY so the
// engine mixer format is accepted regardless of the device mix format,
// and pulls Mixer::Mix() on the buffer-ready event.
//
// Fallback (any WASAPI failure, device loss mid-run, or non-Windows):
// the same thread mixes into a scratch buffer and discards it at
// realtime pace. Voices still register, advance and expire; only the
// speakers are missing. Play() therefore never fails for lack of a
// device and nothing crashes on a machine with no audio hardware.
//
// Link (Windows): ole32 only (CoInitializeEx/CoCreateInstance).
// Interface IDs come from __uuidof (MSVC + MinGW-w64), and the float
// subtype GUID is spelled out below, so no uuid.lib / INITGUID needed.
#include <audio/audio_output.h>
#include <core/engine.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>     // CoInitializeEx/CoCreateInstance/CLSID
#include <mmreg.h>        // WAVEFORMATEXTENSIBLE
#include <mmdeviceapi.h>  // IMMDeviceEnumerator
#include <audioclient.h>  // IAudioClient / IAudioRenderClient
#endif

namespace ne::audio {

struct AudioEngine::Impl {
    Mixer mixer;
    SoundBank bank;
    std::mutex mutex;           // guards mixer vs render thread
    std::mutex lifecycleMutex;  // serializes Init/Shutdown
    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<bool> usingDevice{false};
    std::atomic<const char*> backend{"silent"};
    std::atomic<uint32_t> shotCounter{0};

    // Init() waits on this so usingDevice()/backendName() are already
    // settled when it returns.
    std::mutex setupMutex;
    std::condition_variable setupCv;
    bool setupDone = false;

    Impl() { mixer.sampleRate = 48000; }

    void SignalSetup() {
        {
            std::lock_guard<std::mutex> lock(setupMutex);
            setupDone = true;
        }
        setupCv.notify_all();
    }

    // Mix-and-discard at realtime pace (480 frames every 10 ms).
    void SilentLoop() {
        std::vector<float> scratch(480 * 2);
        auto next = std::chrono::steady_clock::now();
        while (running.load()) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                mixer.Mix(scratch.data(), 480);
            }
            next += std::chrono::milliseconds(10);
            const auto now = std::chrono::steady_clock::now();
            if (next < now) next = now;
            std::this_thread::sleep_until(next);
        }
    }

    void RenderThread();
#ifdef _WIN32
    bool WasapiLoop();
#endif
};

namespace {

#ifdef _WIN32

template <typename T>
struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    ~ComPtr() { if (p) p->Release(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    T** Addr() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, spelled out to avoid ksmedia GUIDs.
const GUID kSubtypeIeeeFloat = {0x00000003, 0x0000, 0x0010,
                                {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

#endif // _WIN32

} // namespace

#ifdef _WIN32

// Runs the WASAPI device until shutdown or device failure.
// Returns true if it exited because Shutdown() was requested,
// false if the caller should drop into the silent loop.
bool AudioEngine::Impl::WasapiLoop() {
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(coHr)) {
        Log(LogLevel::Warning,
            "audio: CoInitializeEx failed (hr=0x%08lx), silent fallback",
            static_cast<unsigned long>(coHr));
        return false;
    }
    struct ComGuard {
        ~ComGuard() { CoUninitialize(); }
    } comGuard;

    auto fail = [](const char* what, HRESULT hr) {
        Log(LogLevel::Warning, "audio: WASAPI %s failed (hr=0x%08lx), "
                               "silent fallback",
            what, static_cast<unsigned long>(hr));
        return false;
    };

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                  CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(enumerator.Addr()));
    if (FAILED(hr)) return fail("CoCreateInstance(MMDeviceEnumerator)", hr);

    ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.Addr());
    if (FAILED(hr)) return fail("GetDefaultAudioEndpoint", hr);

    ComPtr<IAudioClient> client;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(client.Addr()));
    if (FAILED(hr)) return fail("IMMDevice::Activate(IAudioClient)", hr);

    // Request exactly what the mixer renders; AUTOCONVERTPCM makes
    // WASAPI convert to the endpoint mix format if it differs.
    WAVEFORMATEXTENSIBLE fmt{};
    fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt.Format.nChannels = 2;
    fmt.Format.nSamplesPerSec = 48000;
    fmt.Format.wBitsPerSample = 32;
    fmt.Format.nBlockAlign = 2 * 32 / 8;
    fmt.Format.nAvgBytesPerSec = 48000 * fmt.Format.nBlockAlign;
    fmt.Format.cbSize =
        WORD(sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX));
    fmt.Samples.wValidBitsPerSample = 32;
    fmt.dwChannelMask = 0x1 | 0x2; // SPEAKER_FRONT_LEFT | FRONT_RIGHT
    fmt.SubFormat = kSubtypeIeeeFloat;

    const DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                              AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                              AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    // 20 ms buffer (REFERENCE_TIME is in 100 ns units).
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, 200000, 0,
                            &fmt.Format, nullptr);
    if (FAILED(hr)) return fail("IAudioClient::Initialize", hr);

    UINT32 bufferFrames = 0;
    hr = client->GetBufferSize(&bufferFrames);
    if (FAILED(hr) || bufferFrames == 0) return fail("GetBufferSize", hr);

    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return fail("CreateEvent", HRESULT_FROM_WIN32(GetLastError()));
    struct EventGuard {
        HANDLE h;
        ~EventGuard() { CloseHandle(h); }
    } eventGuard{event};

    hr = client->SetEventHandle(event);
    if (FAILED(hr)) return fail("SetEventHandle", hr);

    ComPtr<IAudioRenderClient> render;
    hr = client->GetService(__uuidof(IAudioRenderClient),
                            reinterpret_cast<void**>(render.Addr()));
    if (FAILED(hr)) return fail("GetService(IAudioRenderClient)", hr);

    // Prefill with silence so the endpoint starts clean.
    BYTE* data = nullptr;
    hr = render->GetBuffer(bufferFrames, &data);
    if (FAILED(hr)) return fail("prefill GetBuffer", hr);
    std::memset(data, 0, size_t(bufferFrames) * fmt.Format.nBlockAlign);
    hr = render->ReleaseBuffer(bufferFrames, AUDCLNT_BUFFERFLAGS_SILENT);
    if (FAILED(hr)) return fail("prefill ReleaseBuffer", hr);

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    hr = client->Start();
    if (FAILED(hr)) return fail("IAudioClient::Start", hr);

    usingDevice.store(true);
    backend.store("wasapi");
    SignalSetup();
    Log(LogLevel::Info, "audio: WASAPI shared float32 stereo 48 kHz, "
                        "%u-frame buffer",
        static_cast<unsigned>(bufferFrames));

    bool deviceLost = false;
    while (running.load()) {
        // 100 ms timeout so Shutdown() is noticed promptly.
        if (WaitForSingleObject(event, 100) != WAIT_OBJECT_0) continue;
        UINT32 padding = 0;
        hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) { deviceLost = true; break; }
        const UINT32 avail =
            padding < bufferFrames ? bufferFrames - padding : 0;
        if (avail == 0) continue;
        hr = render->GetBuffer(avail, &data);
        if (FAILED(hr)) { deviceLost = true; break; }
        {
            std::lock_guard<std::mutex> lock(mutex);
            mixer.Mix(reinterpret_cast<float*>(data),
                           static_cast<int>(avail));
        }
        hr = render->ReleaseBuffer(avail, 0);
        if (FAILED(hr)) { deviceLost = true; break; }
    }

    client->Stop();
    usingDevice.store(false);
    if (deviceLost && running.load()) {
        Log(LogLevel::Warning,
            "audio: WASAPI device lost (hr=0x%08lx), silent fallback",
            static_cast<unsigned long>(hr));
        return false;
    }
    return true;
}

#endif // _WIN32

void AudioEngine::Impl::RenderThread() {
#ifdef _WIN32
    if (WasapiLoop()) return;      // clean shutdown
    if (!running.load()) return;  // shutdown during failed setup
#endif
    usingDevice.store(false);
    backend.store("silent");
    SignalSetup();
    Log(LogLevel::Info, "audio: silent backend (mixing and discarding)");
    SilentLoop();
}

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}

AudioEngine::~AudioEngine() { Shutdown(); }

bool AudioEngine::Init() {
    std::lock_guard<std::mutex> lock(impl_->lifecycleMutex);
    if (impl_->thread.joinable()) return true; // already running
    {
        std::lock_guard<std::mutex> setupLock(impl_->setupMutex);
        impl_->setupDone = false;
    }
    impl_->running.store(true);
    impl_->thread = std::thread(&Impl::RenderThread, impl_.get());
    // Wait (bounded) for the backend choice to settle.
    std::unique_lock<std::mutex> setupLock(impl_->setupMutex);
    impl_->setupCv.wait_for(setupLock, std::chrono::seconds(5),
                            [&] { return impl_->setupDone; });
    return true; // silent fallback still counts as usable audio
}

void AudioEngine::Shutdown() {
    std::lock_guard<std::mutex> lock(impl_->lifecycleMutex);
    if (!impl_->thread.joinable()) return;
    impl_->running.store(false);
    impl_->thread.join();
    impl_->usingDevice.store(false);
    impl_->backend.store("silent");
}

bool AudioEngine::usingDevice() const { return impl_->usingDevice.load(); }

const char* AudioEngine::backendName() const { return impl_->backend.load(); }

Mixer& AudioEngine::mixer() { return impl_->mixer; }

const SoundBank& AudioEngine::bank() const { return impl_->bank; }

void AudioEngine::Duck(Bus bus, float gain, float seconds) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->mixer.Duck(bus, gain, seconds);
}

void AudioEngine::SetVolumes(float master, float music, float sfx,
                             float weapons, float ui) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto& buses = impl_->mixer.buses;
    buses[size_t(Bus::Master)].gain = Clamp(master, 0.0f, 1.5f);
    buses[size_t(Bus::Music)].gain = Clamp(music, 0.0f, 1.5f);
    buses[size_t(Bus::Sfx)].gain = Clamp(sfx, 0.0f, 1.5f);
    buses[size_t(Bus::Weapons)].gain = Clamp(weapons, 0.0f, 1.5f);
    buses[size_t(Bus::Ui)].gain = Clamp(ui, 0.0f, 1.5f);
}

void AudioEngine::SetListener(Vec3 pos, Vec3 forward, Vec3 up, Vec3 velocity) {
    if (forward.Length() < 1e-4f) forward = {1, 0, 0};
    if (up.Length() < 1e-4f) up = {0, 0, 1};
    forward = forward.Normalized();
    Vec3 right = forward.Cross(up.Normalized());
    if (right.Length() < 1e-4f) { // forward parallel to up: pick another up
        up = std::abs(forward.z) < 0.9f ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
        right = forward.Cross(up);
    }
    right = right.Normalized();
    up = right.Cross(forward).Normalized();

    std::lock_guard<std::mutex> lock(impl_->mutex);
    Listener& lis = impl_->mixer.listener;
    lis.position = pos;
    lis.forward = forward;
    lis.up = up;
    lis.right = right;
    lis.velocity = velocity;
}

bool AudioEngine::SetSoundBuffer(SoundId id, SoundBuffer buffer) {
    if (size_t(id) >= size_t(SoundId::Count) || buffer.samples.empty() ||
        buffer.sampleRate <= 0) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->bank.buffers[size_t(id)] = std::move(buffer);
    return true;
}
uint32_t AudioEngine::Play(SoundId id, Bus bus, Vec3 pos, float volume,
                           float pitch, bool positional, float priority) {
    if (size_t(id) >= size_t(SoundId::Count)) return 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->mixer.Play(&impl_->bank.Get(id), bus, pos, volume, pitch,
                             positional, priority);
}

uint32_t AudioEngine::PlayUi(SoundId id, float volume) {
    return Play(id, Bus::Ui, Vec3{}, volume, 1.0f, false, 2.0f);
}

uint32_t AudioEngine::PlayLoop(SoundId id, Bus bus, float volume) {
    return Play(id, bus, Vec3{}, Clamp(volume, 0.0f, 1.5f), 1.0f,
                false, 9.0f);
}

void AudioEngine::SetVoiceVolume(uint32_t voiceId, float volume) {
    if (!voiceId) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (Source* src = impl_->mixer.Find(voiceId))
        src->volume = Clamp(volume, 0.0f, 1.5f);
}

void AudioEngine::StopVoice(uint32_t voiceId) {
    if (!voiceId) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->mixer.Stop(voiceId);
}

bool AudioEngine::VoicePlaying(uint32_t voiceId) {
    if (!voiceId) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->mixer.Find(voiceId) != nullptr;
}

uint32_t AudioEngine::PlayGunshot(int weaponId, Vec3 pos, bool localPlayer,
                                  float volume) {
    SoundId id = SoundId::GunshotAR;
    switch (weaponId) {
        case 1: id = SoundId::GunshotSMG; break;
        case 2: id = SoundId::GunshotSniper; break;
        case 3: id = SoundId::GunshotShotgun; break;
        case 4: id = SoundId::GunshotPistol; break;
        case 99: id = SoundId::GunshotBot; break;
        default: break; // 0 and anything unknown: AR
    }
    // Small deterministic pitch variation so repeated shots do not
    // sound like the same sample retriggered.
    const uint32_t n = impl_->shotCounter.fetch_add(1);
    const float frac = float((n * 2654435761u) >> 8) / 16777216.0f; // 0..1
    const float pitch = 0.97f + 0.06f * frac;
    if (localPlayer)
        return Play(id, Bus::Weapons, pos, volume, pitch, false, 10.0f);
    return Play(id, Bus::Weapons, pos, 0.9f * volume, pitch, true, 5.0f);
}

void AudioEngine::PushVoiceSamples(uint32_t senderId,
                                   const float* samples, int count,
                                   int sampleRate, float gain) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->mixer.PushVoiceSamples(senderId, samples, count, sampleRate,
                                  gain);
}

void AudioEngine::ClearVoiceStream(uint32_t senderId) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->mixer.ClearVoiceStream(senderId);
}

} // namespace ne::audio
