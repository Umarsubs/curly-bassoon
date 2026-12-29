// cod_xanim.h - retail XAnimParts, kept in retail in-memory layout
// and evaluated by a faithful port of KisakCOD XAnimCalcParts.
// No conversion to per-bone keyframe tracks: the packed arrays are
// consumed exactly as retail consumes them, in category order.
//
// Sources (read, not guessed):
//  KisakCOD src/xanim/xanim.h:55-186      struct layouts/sizes
//  KisakCOD src/xanim/xanim_calc.cpp:251  XAnimCalcParts<T>
//           :1455 XAnimWeightedAccumLerpedTrans, :1474 AccumTrans
//           :1482 XAnim_GetTimeIndex, :1547 CalcPosDeltaDuring
//           :1655 CalcRotDeltaDuring, :1735 XAnim_SetTime
//           :1850 XAnim_CalcDeltaForTime, :9 Short2LerpAsVec2
//  KisakCOD src/universal/com_math.cpp:3088 Vec3Accum
//  unlinker_pc src/cod4/load/load_xanim.cpp Load_XAnimParts order
#pragma once
#include "cod_pose_math.h"
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ne::cod {

// XAnimParts (xanim.h:155, sizeof 0x58) with its arrays owned.
// Pointer fields become vectors holding the exact streamed bytes.
struct XAnimDeltaTrans {           // XAnimPartTrans, xanim.h:83
    bool present = false;
    uint16_t size = 0;             // keys-1; 0 = frame0 only
    bool smallTrans = false;
    float mins[3] = {};            // u.frames.mins / u.frame0
    float sizeVec[3] = {};         // u.frames.size (pre-scaled)
    std::vector<uint8_t> indicesByte;    // size+1, numframes<256
    std::vector<uint16_t> indicesShort;  // size+1, numframes>=256
    std::vector<uint8_t> framesByte;     // 3*(size+1), smallTrans
    std::vector<uint16_t> framesShort;   // 3*(size+1)
};
struct XAnimDeltaQuat {            // XAnimDeltaPartQuat, xanim.h:137
    bool present = false;
    uint16_t size = 0;
    int16_t frame0[2] = {};        // u.frame0 when size==0
    std::vector<uint8_t> indicesByte;
    std::vector<uint16_t> indicesShort;
    std::vector<int16_t> frames;   // 2*(size+1) XQuat2
};
struct XAnimParts {
    std::string name;
    uint16_t dataByteCount = 0, dataShortCount = 0, dataIntCount = 0;
    uint16_t randomDataByteCount = 0, randomDataIntCount = 0;
    uint16_t numframes = 0;
    bool bLoop = false, bDelta = false;
    uint8_t boneCount[10] = {};
    uint8_t notifyCount = 0;
    uint32_t randomDataShortCount = 0, indexCount = 0;
    float framerate = 30.0f, frequency = 0.0f;
    std::vector<uint16_t> names;          // script-string indices
    std::vector<std::string> partNames;   // resolved names[]
    std::vector<uint8_t> dataByte;
    std::vector<int16_t> dataShort;
    std::vector<int32_t> dataInt;         // floats bit-cast, as retail
    std::vector<int16_t> randomDataShort;
    std::vector<uint8_t> randomDataByte;
    std::vector<int32_t> randomDataInt;
    std::vector<uint8_t> indicesByte;     // indexCount, numframes<256
    std::vector<uint16_t> indicesShort;   // indexCount, numframes>=256
    bool hasDelta = false;                // deltaPart != NULL
    XAnimDeltaTrans deltaTrans;
    XAnimDeltaQuat deltaQuat;
};

// Consumption audit: cursors after one CalcParts pass vs header
// counts. Retail consumes every array exactly (randomDataInt is
// loaded but never read by XAnimCalcParts, xanim_calc.cpp:323).
struct XAnimAudit {
    size_t dataByte = 0, dataShort = 0, dataInt = 0;
    size_t randomDataShort = 0, randomDataByte = 0, indices = 0;
    bool overrun = false;
    int badBone = 0;  // trans bone byte >= boneCount[9]
    int rotCategory[128];   // per anim part, -1 = none
    int transCategory[128];
    XAnimAudit() {
        for (int i = 0; i < 128; ++i)
            rotCategory[i] = transCategory[i] = -1;
    }
    bool Exact(const XAnimParts& p) const {
        return !overrun && dataByte == p.dataByteCount &&
               dataShort == p.dataShortCount &&
               dataInt == p.dataIntCount &&
               randomDataShort == p.randomDataShortCount &&
               randomDataByte == p.randomDataByteCount &&
               indices == p.indexCount;
    }
};

struct XAnimTime { float time = 0, frameFrac = 0; int frameIndex = 0; };
// XAnim_SetTime, xanim_calc.cpp:1735.
inline void XAnimSetTime(float time, int frameCount, XAnimTime& t) {
    t.time = time;
    t.frameFrac = float(frameCount) * time;
    t.frameIndex = int(t.frameFrac);
}

// XAnim_GetTimeIndex, xanim_calc.cpp:1482: find index with
// indices[index] <= frameIndex < indices[index+1] (table has
// tableSize+1 entries), frac linear in frame space. Retail's
// search assumes a valid sorted table; this is the same result
// with bounds kept (malformed tables clamp instead of reading OOB).
template <typename T>
inline void XAnimGetTimeIndex(const XAnimTime& animTime,
                              const T* indices, int tableSize,
                              int& keyFrameIndex, float& frac) {
    if (tableSize <= 0) { keyFrameIndex = 0; frac = 0.0f; return; }
    int index = int(float(tableSize) * animTime.time);
    if (index < 0) index = 0;
    if (index > tableSize - 1) index = tableSize - 1;
    while (index > 0 && animTime.frameIndex < int(indices[index]))
        --index;
    while (index < tableSize - 1 &&
           animTime.frameIndex >= int(indices[index + 1]))
        ++index;
    float lo = float(indices[index]), hi = float(indices[index + 1]);
    frac = hi > lo ? (animTime.frameFrac - lo) / (hi - lo) : 0.0f;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    keyFrameIndex = index;
}

// XAnimWeightedAccumLerpedTrans, xanim_calc.cpp:1455:
// frameVec = mins + size*lerp(from,to) (Vec3Accum, com_math.cpp:3088;
// size is pre-scaled by the linker, from/to are raw byte/short keys).
inline void WeightedAccumLerpedTrans(const float from[3],
                                     const float to[3], float frac,
                                     float weight, const float* dataInt,
                                     float transScale,
                                     DObjAnimMat& total) {
    for (int i = 0; i < 3; ++i) {
        float lerp = from[i] + frac * (to[i] - from[i]);
        float frameVec = dataInt[3 + i] * lerp + dataInt[i];
        total.trans[i] += weight * frameVec * transScale;
    }
    total.transWeight += weight;
}
// XAnimWeightedAccumTrans, xanim_calc.cpp:1474.
inline void WeightedAccumTrans(float weight, const float* dataInt,
                               float transScale, DObjAnimMat& total) {
    for (int i = 0; i < 3; ++i)
        total.trans[i] += weight * dataInt[i] * transScale;
    total.transWeight += weight;
}

inline bool PartIgnored(const uint32_t ignoreBits[4], int bone) {
    return bone >= 0 && bone < 128 &&
           (ignoreBits[bone >> 5] & (0x80000000u >> (bone & 31))) != 0;
}

// XAnimCalcParts<T>, xanim_calc.cpp:251-775. T = uint8_t when
// numframes < 256 else uint16_t (caller, :807/:815). animToModel
// has boneCount[9] entries (127 = unmatched part). rotTransArray
// is accumulated into (caller cleared it: XAnimClearRotTransArray).
// transScale converts retail inches to skeleton units; retail
// itself works in inches throughout, scale=1 there.
template <typename T>
inline void XAnimCalcPartsT(const XAnimParts& parts,
                            const uint8_t* animToModel, float time,
                            float weightScale, float transScale,
                            DObjAnimMat* rotTransArray,
                            const uint32_t ignoreBits[4],
                            XAnimAudit* audit) {
    const uint8_t* dataByte = parts.dataByte.data();
    const int16_t* dataShort = parts.dataShort.data();
    const int32_t* dataInt = parts.dataInt.data();
    const int16_t* randomDataShort = parts.randomDataShort.data();
    const uint8_t* randomDataByte = parts.randomDataByte.data();
    const T* indices = nullptr;
    if constexpr (sizeof(T) == 1)
        indices = reinterpret_cast<const T*>(parts.indicesByte.data());
    else
        indices = reinterpret_cast<const T*>(parts.indicesShort.data());
    const uint8_t* dataByte0 = dataByte;
    const int16_t* dataShort0 = dataShort;
    const int32_t* dataInt0 = dataInt;
    const int16_t* randShort0 = randomDataShort;
    const uint8_t* randByte0 = randomDataByte;
    const T* indices0 = indices;
    auto over = [&](bool bad) { if (audit && bad) audit->overrun = true; };
    // Bounds guards: retail trusts the linker; we must not read OOB
    // on malformed data. Guards never trigger on valid retail parts.
    auto byteOk = [&](size_t n) {
        bool ok = size_t(dataByte - dataByte0) + n <= parts.dataByte.size();
        over(!ok); return ok;
    };
    auto shortOk = [&](size_t n) {
        bool ok = size_t(dataShort - dataShort0) + n <= parts.dataShort.size();
        over(!ok); return ok;
    };
    auto intOk = [&](size_t n) {
        bool ok = size_t(dataInt - dataInt0) + n <= parts.dataInt.size();
        over(!ok); return ok;
    };
    auto randShortOk = [&](size_t n) {
        bool ok = size_t(randomDataShort - randShort0) + n <=
                  parts.randomDataShort.size();
        over(!ok); return ok;
    };
    auto randByteOk = [&](size_t n) {
        bool ok = size_t(randomDataByte - randByte0) + n <=
                  parts.randomDataByte.size();
        over(!ok); return ok;
    };

    XAnimTime animTime;
    XAnimSetTime(time, parts.numframes, animTime);
    int animPartIndex = 0;
    int size = parts.boneCount[0];

    // Category 0: identity rotation, quat[3] += weightScale.
    while (animPartIndex < size) {
        int modelPartIndex = animToModel[animPartIndex];
        if (audit && animPartIndex < 128)
            audit->rotCategory[animPartIndex] = 0;
        if (!PartIgnored(ignoreBits, modelPartIndex))
            rotTransArray[modelPartIndex].quat[3] += weightScale;
        ++animPartIndex;
    }

    // Shared animated-track index-table walk (categories 1,2,5,6):
    // tableSize from dataShort; coarse table + indices array when
    // tableSize>=64 in short mode, else inline byte/short indices.
    auto indexTable = [&](int tableSize, int modelPartIndex,
                          int& keyFrameIndex, float& frac) -> bool {
        if (tableSize >= 64 && sizeof(T) > 1) {
            int finalTableSize = ((tableSize - 1) >> 8) + 1;
            const T* coarse = reinterpret_cast<const T*>(dataShort);
            if (!shortOk(size_t(finalTableSize) + 1)) return false;
            dataShort += finalTableSize + 1;
            size_t idxUsed = size_t(indices - indices0);
            over(idxUsed + size_t(tableSize) + 1 > parts.indexCount);
            if (PartIgnored(ignoreBits, modelPartIndex)) {
                indices += tableSize + 1;
                return false;
            }
            XAnimTime coarseTime = animTime;
            int tmpKeyIndex = 0;
            float coarseFrac = 0.0f;
            XAnimGetTimeIndex<T>(coarseTime, coarse, finalTableSize,
                                 tmpKeyIndex, coarseFrac);
            tmpKeyIndex <<= 8;
            int tableDelta = tableSize - tmpKeyIndex;
            if (tableDelta < 0) tableDelta = 0;
            if (tableDelta > 256) tableDelta = 256;
            XAnimGetTimeIndex<T>(animTime, indices + tmpKeyIndex,
                                 tableDelta, keyFrameIndex, frac);
            keyFrameIndex += tmpKeyIndex;
            indices += tableSize + 1;
            return true;
        }
        const T* pIndices;
        if constexpr (sizeof(T) == 1) {
            pIndices = reinterpret_cast<const T*>(dataByte);
            if (!byteOk(size_t(tableSize) + 1)) return false;
            dataByte += tableSize + 1;
        } else {
            pIndices = reinterpret_cast<const T*>(dataShort);
            if (!shortOk(size_t(tableSize) + 1)) return false;
            dataShort += tableSize + 1;
        }
        if (PartIgnored(ignoreBits, modelPartIndex)) return false;
        XAnimGetTimeIndex<T>(animTime, pIndices, tableSize,
                             keyFrameIndex, frac);
        return true;
    };

    // Category 1: animated quat (z,w) from randomDataShort pairs.
    size += parts.boneCount[1];
    while (animPartIndex < size) {
        int modelPartIndex = animToModel[animPartIndex];
        if (audit && animPartIndex < 128)
            audit->rotCategory[animPartIndex] = 1;
        if (!shortOk(1)) return;
        int tableSize = uint16_t(*dataShort++);
        int keyFrameIndex = 0; float frac = 0.0f;
        if (indexTable(tableSize, modelPartIndex, keyFrameIndex, frac) &&
            randShortOk(size_t(2 * keyFrameIndex) + 4)) {
            const int16_t* frame = &randomDataShort[2 * keyFrameIndex];
            float fromVec[4] = {0, 0, frame[0] * (1.0f / 32767.0f),
                                frame[1] * (1.0f / 32767.0f)};
            float toVec[4] = {0, 0, frame[2] * (1.0f / 32767.0f),
                              frame[3] * (1.0f / 32767.0f)};
            float* result = rotTransArray[modelPartIndex].quat;
            float scale1 = weightScale * frac;
            float scale0 = weightScale - scale1;
            for (int i = 0; i < 4; ++i)
                result[i] += scale0 * fromVec[i] + scale1 * toVec[i];
        }
        ++animPartIndex;
        randomDataShort += 2 * tableSize + 2;
    }

    // Category 2: animated quat (x,y,z,w), 4 shorts per key.
    size += parts.boneCount[2];
    while (animPartIndex < size) {
        int modelPartIndex = animToModel[animPartIndex];
        if (audit && animPartIndex < 128)
            audit->rotCategory[animPartIndex] = 2;
        if (!shortOk(1)) return;
        int tableSize = uint16_t(*dataShort++);
        int keyFrameIndex = 0; float frac = 0.0f;
        if (indexTable(tableSize, modelPartIndex, keyFrameIndex, frac) &&
            randShortOk(size_t(4 * keyFrameIndex) + 8)) {
            const int16_t* frame = &randomDataShort[4 * keyFrameIndex];
            float* result = rotTransArray[modelPartIndex].quat;
            float scale1 = weightScale * frac;
            float scale0 = weightScale - scale1;
            for (int i = 0; i < 4; ++i)
                result[i] += scale0 * (frame[i] * (1.0f / 32767.0f)) +
                             scale1 * (frame[4 + i] * (1.0f / 32767.0f));
        }
        ++animPartIndex;
        randomDataShort += 4 * tableSize + 4;
    }

    // Category 3: static quat (z,w) in dataShort.
    size += parts.boneCount[3];
    while (animPartIndex < size) {
        int modelPartIndex = animToModel[animPartIndex];
        if (audit && animPartIndex < 128)
            audit->rotCategory[animPartIndex] = 3;
        if (!shortOk(2)) return;
        if (!PartIgnored(ignoreBits, modelPartIndex)) {
            float* quat = rotTransArray[modelPartIndex].quat;
            quat[2] += weightScale * (dataShort[0] * (1.0f / 32767.0f));
            quat[3] += weightScale * (dataShort[1] * (1.0f / 32767.0f));
        }
        ++animPartIndex;
        dataShort += 2;
    }

    // Category 4: static quat (x,y,z,w) in dataShort.
    size += parts.boneCount[4];
    while (animPartIndex < size) {
        int modelPartIndex = animToModel[animPartIndex];
        if (audit && animPartIndex < 128)
            audit->rotCategory[animPartIndex] = 4;
        if (!shortOk(4)) return;
        if (!PartIgnored(ignoreBits, modelPartIndex)) {
            float* quat = rotTransArray[modelPartIndex].quat;
            for (int i = 0; i < 4; ++i)
                quat[i] += weightScale *
                           (dataShort[i] * (1.0f / 32767.0f));
        }
        ++animPartIndex;
        dataShort += 4;
    }

    // Translation categories restart: bone index byte per track.
    animPartIndex = 0;
    size = parts.boneCount[5];

    // Category 5: animated trans, byte keys in randomDataByte.
    while (animPartIndex < size) {
        if (!byteOk(1) || !shortOk(1)) return;
        int part = *dataByte++;
        int modelPartIndex = part < parts.boneCount[9]
                                 ? animToModel[part] : 127;
        if (audit) {
            if (part >= parts.boneCount[9]) ++audit->badBone;
            else audit->transCategory[part] = 5;
        }
        int tableSize = uint16_t(*dataShort++);
        int keyFrameIndex = 0; float frac = 0.0f;
        bool calc = indexTable(tableSize, modelPartIndex,
                               keyFrameIndex, frac);
        if (calc && intOk(6) && randByteOk(size_t(3 * keyFrameIndex) + 6)) {
            const uint8_t* v = &randomDataByte[3 * keyFrameIndex];
            float from[3] = {float(v[0]), float(v[1]), float(v[2])};
            float to[3] = {float(v[3]), float(v[4]), float(v[5])};
            float minsSize[6];
            std::memcpy(minsSize, dataInt, sizeof minsSize);
            WeightedAccumLerpedTrans(from, to, frac, weightScale,
                                     minsSize, transScale,
                                     rotTransArray[modelPartIndex]);
        }
        ++animPartIndex;
        dataInt += 6;
        randomDataByte += 3 * tableSize + 3;
    }

    // Category 6: animated trans, ushort keys in randomDataShort.
    size += parts.boneCount[6];
    while (animPartIndex < size) {
        if (!byteOk(1) || !shortOk(1)) return;
        int part = *dataByte++;
        int modelPartIndex = part < parts.boneCount[9]
                                 ? animToModel[part] : 127;
        if (audit) {
            if (part >= parts.boneCount[9]) ++audit->badBone;
            else audit->transCategory[part] = 6;
        }
        int tableSize = uint16_t(*dataShort++);
        int keyFrameIndex = 0; float frac = 0.0f;
        bool calc = indexTable(tableSize, modelPartIndex,
                               keyFrameIndex, frac);
        if (calc && intOk(6) &&
            randShortOk(size_t(3 * keyFrameIndex) + 6)) {
            const uint16_t* v = reinterpret_cast<const uint16_t*>(
                &randomDataShort[3 * keyFrameIndex]);
            float from[3] = {float(v[0]), float(v[1]), float(v[2])};
            float to[3] = {float(v[3]), float(v[4]), float(v[5])};
            float minsSize[6];
            std::memcpy(minsSize, dataInt, sizeof minsSize);
            WeightedAccumLerpedTrans(from, to, frac, weightScale,
                                     minsSize, transScale,
                                     rotTransArray[modelPartIndex]);
        }
        ++animPartIndex;
        dataInt += 6;
        randomDataShort += 3 * tableSize + 3;
    }

    // Category 7: static trans, 3 dataInt floats.
    size += parts.boneCount[7];
    while (animPartIndex < size) {
        if (!byteOk(1)) return;
        int part = *dataByte;
        int modelPartIndex = part < parts.boneCount[9]
                                 ? animToModel[part] : 127;
        if (audit) {
            if (part >= parts.boneCount[9]) ++audit->badBone;
            else audit->transCategory[part] = 7;
        }
        if (!PartIgnored(ignoreBits, modelPartIndex) && intOk(3)) {
            float v[3];
            std::memcpy(v, dataInt, sizeof v);
            WeightedAccumTrans(weightScale, v, transScale,
                               rotTransArray[modelPartIndex]);
        }
        ++animPartIndex;
        ++dataByte;
        dataInt += 3;
    }

    // Category 8: no translation, transWeight += weightScale.
    size += parts.boneCount[8];
    while (animPartIndex < size) {
        if (!byteOk(1)) return;
        int part = *dataByte;
        int modelPartIndex = part < parts.boneCount[9]
                                 ? animToModel[part] : 127;
        if (audit) {
            if (part >= parts.boneCount[9]) ++audit->badBone;
            else audit->transCategory[part] = 8;
        }
        if (!PartIgnored(ignoreBits, modelPartIndex))
            rotTransArray[modelPartIndex].transWeight += weightScale;
        ++animPartIndex;
        ++dataByte;
    }

    if (audit) {
        audit->dataByte = size_t(dataByte - dataByte0);
        audit->dataShort = size_t(dataShort - dataShort0);
        audit->dataInt = size_t(dataInt - dataInt0);
        audit->randomDataShort = size_t(randomDataShort - randShort0);
        audit->randomDataByte = size_t(randomDataByte - randByte0);
        audit->indices = size_t(indices - indices0);
    }
}

// XAnimCalcLeaf dispatch, xanim_calc.cpp:807/:815.
inline void XAnimCalcParts(const XAnimParts& parts,
                           const uint8_t* animToModel, float time,
                           float weightScale, float transScale,
                           DObjAnimMat* rotTransArray,
                           const uint32_t ignoreBits[4],
                           XAnimAudit* audit = nullptr) {
    if (parts.numframes >= 256)
        XAnimCalcPartsT<uint16_t>(parts, animToModel, time, weightScale,
                                  transScale, rotTransArray, ignoreBits,
                                  audit);
    else
        XAnimCalcPartsT<uint8_t>(parts, animToModel, time, weightScale,
                                 transScale, rotTransArray, ignoreBits,
                                 audit);
}

// XAnim_CalcDeltaForTime, xanim_calc.cpp:1850 (+ CalcPosDeltaDuring
// :1547, CalcRotDeltaDuring :1655, Entire variants :1400s).
// rotDelta is raw XQuat2 scale (z,w)*32767; posDelta inches.
inline void XAnimCalcDeltaForTime(const XAnimParts& parts, float time,
                                  float rotDelta[2], float posDelta[3]) {
    const XAnimDeltaTrans& trans = parts.deltaTrans;
    const XAnimDeltaQuat& quat = parts.deltaQuat;
    bool entire = time == 1.0f || parts.numframes == 0;
    // Pos delta.
    if (!parts.hasDelta || !trans.present) {
        posDelta[0] = posDelta[1] = posDelta[2] = 0.0f;
    } else if (trans.size == 0 || entire) {
        if (trans.size == 0) {
            for (int i = 0; i < 3; ++i) posDelta[i] = trans.mins[i];
        } else {
            // Entire: last key.
            size_t last = trans.size;
            for (int i = 0; i < 3; ++i) {
                float key = trans.smallTrans
                    ? float(trans.framesByte[3 * last + i])
                    : float(trans.framesShort[3 * last + i]);
                posDelta[i] = trans.sizeVec[i] * key + trans.mins[i];
            }
        }
    } else {
        XAnimTime animTime;
        XAnimSetTime(time, parts.numframes, animTime);
        int keyFrameIndex = 0; float frac = 0.0f;
        if (parts.numframes >= 256)
            XAnimGetTimeIndex<uint16_t>(animTime,
                trans.indicesShort.data(), trans.size,
                keyFrameIndex, frac);
        else
            XAnimGetTimeIndex<uint8_t>(animTime,
                trans.indicesByte.data(), trans.size,
                keyFrameIndex, frac);
        for (int i = 0; i < 3; ++i) {
            float from = trans.smallTrans
                ? float(trans.framesByte[3 * size_t(keyFrameIndex) + i])
                : float(trans.framesShort[3 * size_t(keyFrameIndex) + i]);
            float to = trans.smallTrans
                ? float(trans.framesByte[3 * size_t(keyFrameIndex + 1) + i])
                : float(trans.framesShort[3 * size_t(keyFrameIndex + 1) + i]);
            float lerp = frac * (to - from) + from;
            posDelta[i] = trans.sizeVec[i] * lerp + trans.mins[i];
        }
    }
    // Rot delta.
    if (!parts.hasDelta || !quat.present) {
        rotDelta[0] = 0.0f; rotDelta[1] = 32767.0f;
    } else if (quat.size == 0) {
        rotDelta[0] = float(quat.frame0[0]);
        rotDelta[1] = float(quat.frame0[1]);
    } else if (entire) {
        rotDelta[0] = float(quat.frames[2 * size_t(quat.size)]);
        rotDelta[1] = float(quat.frames[2 * size_t(quat.size) + 1]);
    } else {
        XAnimTime animTime;
        XAnimSetTime(time, parts.numframes, animTime);
        int keyFrameIndex = 0; float frac = 0.0f;
        if (parts.numframes >= 256)
            XAnimGetTimeIndex<uint16_t>(animTime,
                quat.indicesShort.data(), quat.size,
                keyFrameIndex, frac);
        else
            XAnimGetTimeIndex<uint8_t>(animTime,
                quat.indicesByte.data(), quat.size,
                keyFrameIndex, frac);
        // Short2LerpAsVec2, xanim_calc.cpp:9.
        for (int i = 0; i < 2; ++i) {
            float from = float(quat.frames[2 * size_t(keyFrameIndex) + i]);
            float to = float(quat.frames[2 * size_t(keyFrameIndex + 1) + i]);
            rotDelta[i] = frac * (to - from) + from;
        }
    }
}

} // namespace ne::cod
