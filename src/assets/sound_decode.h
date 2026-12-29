// sound_decode.h - CoD4 LoadedSound assets from fastfiles.
// Retail layout (44 bytes): name*, MssSound{format,dataPtr,dataLen,
// rate,bits,channels,samples,blockSize,initialPtr,data*}. Format 1
// PCM (8/16-bit), 17 IMA ADPCM (MS block layout). Output mono float.
#pragma once
#include "fastfile.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ne::assets {
struct DecodedSound {
    std::string name;
    std::vector<float> samples; // mono, -1..1
    int sampleRate = 0;
    int channels = 0;
    int format = 0;
    int bits = 0;
};
std::shared_ptr<DecodedSound> DecodeLoadedSound(
    const ff::Zone& zone, const ff::ZoneAsset& asset, std::string& error);
// Scan LoadedSound assets; nameContains is case-insensitive substring.
// Returns first decodable match; skipped reasons appended to report.
std::shared_ptr<DecodedSound> FindLoadedSound(
    const ff::Zone& zone, const std::string& nameContains,
    std::string& error, std::string* report = nullptr);
} // namespace ne::assets
