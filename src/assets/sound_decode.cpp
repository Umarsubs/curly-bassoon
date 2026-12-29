#include "sound_decode.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace ne::assets {
namespace {
uint32_t U32(const ff::Zone& z, uint32_t off) {
    uint32_t v = 0; z.ReadU32(off, v); return v;
}
std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
const int kSteps[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
const int kIndexMove[8] = {-1,-1,-1,-1,2,4,6,8};
int16_t ImaStep(int32_t& pred, int32_t& index, uint32_t code) {
    int step = kSteps[std::clamp(index, 0, 88)];
    int delta = step >> 3;
    if (code & 1) delta += step >> 2;
    if (code & 2) delta += step >> 1;
    if (code & 4) delta += step;
    pred = std::clamp(pred + ((code & 8) ? -delta : delta), -32768, 32767);
    index = std::clamp(index + kIndexMove[code & 7], 0, 88);
    return int16_t(pred);
}
bool DecodeIma(const uint8_t* data, size_t len, int channels,
               uint32_t blockSize, uint32_t framesClaim,
               std::vector<float>& mono, std::string& error) {
    if (channels < 1 || channels > 2 || blockSize <= uint32_t(4 * channels) ||
        blockSize > 65535) { error = "bad IMA block/channels"; return false; }
    uint32_t framesPerBlock = 1 + (blockSize - 4 * channels) / (4 * channels) * 8;
    size_t blocks = (len + blockSize - 1) / blockSize;
    size_t frames = blocks * framesPerBlock;
    if (framesClaim) frames = std::min<size_t>(frames, framesClaim);
    if (frames == 0 || frames > 48000 * 120) { error = "bad IMA frame count"; return false; }
    mono.assign(frames, 0.0f);
    size_t outFrame = 0;
    for (size_t b = 0; b < blocks && outFrame < frames; ++b) {
        const uint8_t* block = data + b * blockSize;
        size_t avail = std::min<size_t>(blockSize, len - b * blockSize);
        if (avail < size_t(4 * channels)) break;
        int32_t pred[2]{}, index[2]{};
        float sum = 0;
        for (int c = 0; c < channels; ++c) {
            pred[c] = int16_t(uint16_t(block[4*c] | (block[4*c+1] << 8)));
            index[c] = std::min<int>(block[4*c+2], 88);
            sum += pred[c] / 32768.0f;
        }
        mono[outFrame++] = sum / channels;
        size_t groups = (avail - 4 * channels) / (4 * channels);
        for (size_t g = 0; g < groups && outFrame < frames; ++g) {
            // Decode 8 frames; channel code groups are sequential.
            int16_t vals[2][8]{};
            for (int c = 0; c < channels; ++c) {
                const uint8_t* codes = block + 4*channels + g*4*channels + 4*c;
                for (int i = 0; i < 8; ++i)
                    vals[c][i] = ImaStep(pred[c], index[c],
                        (codes[i>>1] >> ((i&1)*4)) & 15);
            }
            for (int i = 0; i < 8 && outFrame < frames; ++i) {
                float s = 0;
                for (int c = 0; c < channels; ++c) s += vals[c][i] / 32768.0f;
                mono[outFrame++] = s / channels;
            }
        }
    }
    mono.resize(outFrame);
    return !mono.empty();
}
} // namespace

std::shared_ptr<DecodedSound> DecodeLoadedSound(
    const ff::Zone& zone, const ff::ZoneAsset& asset, std::string& error) {
    error.clear();
    if (asset.type != ff::AssetType::LoadedSound) {
        error = "not a loadedsound asset"; return nullptr;
    }
    uint32_t h = asset.headerOffset;
    if (uint64_t(h) + 44 > zone.Size()) { error = "truncated LoadedSound"; return nullptr; }
    auto out = std::make_shared<DecodedSound>();
    out->name = asset.name;
    uint32_t cursor = h + 44;
    uint32_t namePtr = U32(zone, h);
    if (namePtr == ff::kPtrFollow || namePtr == ff::kPtrTemp) {
        if (!zone.ReadCString(cursor, out->name)) { error = "bad inline sound name"; return nullptr; }
        cursor += uint32_t(out->name.size() + 1);
    } else if (namePtr) {
        uint32_t off = 0;
        if (zone.ResolvePtr(namePtr, off)) zone.ReadCString(off, out->name);
    }
    out->format = int32_t(U32(zone, h + 4));
    uint32_t dataLen = U32(zone, h + 12);
    out->sampleRate = int(U32(zone, h + 16));
    out->bits = int32_t(U32(zone, h + 20));
    out->channels = int32_t(U32(zone, h + 24));
    uint32_t frames = U32(zone, h + 28);
    uint32_t blockSize = U32(zone, h + 32);
    uint32_t dataPtr = U32(zone, h + 40);
    if (out->sampleRate < 4000 || out->sampleRate > 192000 ||
        out->channels < 1 || out->channels > 2 || dataLen == 0 ||
        dataLen > 64u * 1024 * 1024) {
        error = "implausible sound header rate/channels/length"; return nullptr;
    }
    uint32_t dataOff = cursor;
    if (dataPtr != ff::kPtrFollow && dataPtr != ff::kPtrTemp) {
        if (!dataPtr || !zone.ResolvePtr(dataPtr, dataOff)) {
            error = "sound data pointer unresolved"; return nullptr;
        }
    }
    if (uint64_t(dataOff) + dataLen > zone.Size()) {
        error = "sound data out of zone bounds"; return nullptr;
    }
    const uint8_t* data = zone.Data() + dataOff;
    if (out->format == 1 && out->bits == 16) {
        size_t count = dataLen / (2 * out->channels);
        if (frames) count = std::min<size_t>(count, frames);
        out->samples.resize(count);
        for (size_t i = 0; i < count; ++i) {
            float s = 0;
            for (int c = 0; c < out->channels; ++c) {
                size_t o = (i * out->channels + c) * 2;
                s += int16_t(uint16_t(data[o] | (data[o+1] << 8))) / 32768.0f;
            }
            out->samples[i] = s / out->channels;
        }
    } else if (out->format == 1 && out->bits == 8) {
        size_t count = dataLen / out->channels;
        if (frames) count = std::min<size_t>(count, frames);
        out->samples.resize(count);
        for (size_t i = 0; i < count; ++i) {
            float s = 0;
            for (int c = 0; c < out->channels; ++c)
                s += (int(data[i*out->channels+c]) - 128) / 128.0f;
            out->samples[i] = s / out->channels;
        }
    } else if (out->format == 17) {
        if (!DecodeIma(data, dataLen, out->channels, blockSize, frames,
                       out->samples, error)) return nullptr;
    } else {
        error = "unsupported sound format " + std::to_string(out->format) +
                " bits " + std::to_string(out->bits);
        return nullptr;
    }
    if (out->samples.empty()) { error = "decoded sound empty"; return nullptr; }
    return out;
}

std::shared_ptr<DecodedSound> FindLoadedSound(
    const ff::Zone& zone, const std::string& nameContains,
    std::string& error, std::string* report) {
    std::string needle = Lower(nameContains);
    int seen = 0;
    for (const auto& asset : zone.Assets()) {
        if (asset.type != ff::AssetType::LoadedSound) continue;
        ++seen;
        // Follow-pointer names are not resolved by zone enumeration;
        // decode those and match on the real inline name.
        if (!asset.name.empty() &&
            Lower(asset.name).find(needle) == std::string::npos) continue;
        std::string err;
        auto sound = DecodeLoadedSound(zone, asset, err);
        if (sound && Lower(sound->name).find(needle) != std::string::npos)
            return sound;
        if (sound) continue;
        if (report) *report += asset.name + ": " + err + "; ";
    }
    error = "no decodable loadedsound matching '" + nameContains + "' (" +
            std::to_string(seen) + " in zone)";
    return nullptr;
}
} // namespace ne::assets
