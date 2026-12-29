// fastfile.cpp - CoD4 .ff zone reader. See fastfile.h for format notes.
#include <assets/fastfile.h>

#include <cstring>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

#if defined(__has_include)
#  if __has_include(<zlib.h>)
#    define NE_HAVE_ZLIB 1
#    include <zlib.h>
#  endif
#endif

namespace ne::assets::ff {
namespace {

uint32_t LoadU32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

// --- self-contained zlib (RFC 1950) / DEFLATE (RFC 1951) inflater -----
// Used when zlib.h is not available at build time (e.g. the Windows
// MinGW toolchain Charles builds with has no zlib), so .ff zones open
// with no external dependency. Stored, fixed-Huffman and
// dynamic-Huffman blocks; preset dictionaries are rejected (retail
// zones never use them). All reads bounds-checked, output capped at
// maxOut (zip-bomb guard), Adler-32 verified.

struct BitReader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;      // next byte to pull into the bit buffer
    uint32_t bitbuf = 0; // pending bits, LSB first
    int bitcnt = 0;

    // Read `need` (<= 16) bits, LSB-first as DEFLATE packs them.
    bool Bits(int need, uint32_t& out) {
        while (bitcnt < need) {
            if (pos >= size) return false;
            bitbuf |= uint32_t(data[pos++]) << bitcnt;
            bitcnt += 8;
        }
        out = bitbuf & ((1u << need) - 1u);
        bitbuf >>= need;
        bitcnt -= need;
        return true;
    }
    void AlignToByte() {
        int drop = bitcnt % 8;
        bitbuf >>= drop;
        bitcnt -= drop;
    }
};

struct Huffman {
    uint16_t counts[16] = {};      // codes per length (index 0 unused)
    std::vector<uint16_t> symbols; // symbols sorted by (length, symbol)
    bool empty = true;
};

bool BuildHuffman(const uint8_t* lengths, size_t count, Huffman& h,
                  bool allowEmpty, const char* what, std::string& error) {
    h = Huffman{};
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        if (lengths[i] > 15) {
            error = std::string("invalid code length in ") + what;
            return false;
        }
        h.counts[lengths[i]]++;
        if (lengths[i]) ++total;
    }
    h.counts[0] = 0;
    if (total == 0) {
        if (allowEmpty) return true; // e.g. distance code with no matches
        error = std::string("empty Huffman code in ") + what;
        return false;
    }
    // Over-subscribed / incomplete check (puff.c style): `left` is the
    // number of unassigned code slots at each length. A single code is
    // allowed to be incomplete (one distance code of length 1, etc.).
    int left = 1;
    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= h.counts[len];
        if (left < 0) {
            error = std::string("over-subscribed Huffman code in ") + what;
            return false;
        }
    }
    if (left > 0 && total != 1) {
        error = std::string("incomplete Huffman code in ") + what;
        return false;
    }
    uint16_t offs[16] = {};
    for (int len = 1; len < 15; ++len)
        offs[len + 1] = offs[len] + h.counts[len];
    h.symbols.assign(total, 0);
    for (size_t i = 0; i < count; ++i)
        if (lengths[i]) h.symbols[offs[lengths[i]]++] = uint16_t(i);
    h.empty = false;
    return true;
}

// Decode one symbol, or -1 with `error` set.
int DecodeSymbol(BitReader& br, const Huffman& h, const char* what,
                 std::string& error) {
    if (h.empty) {
        error = std::string("match uses empty Huffman code in ") + what;
        return -1;
    }
    int code = 0;  // code bits read so far
    int first = 0; // first canonical code of the current length
    int index = 0; // index of first symbol of the current length
    for (int len = 1; len <= 15; ++len) {
        uint32_t bit;
        if (!br.Bits(1, bit)) {
            error = "truncated zlib stream in fastfile";
            return -1;
        }
        code |= int(bit);
        int count = h.counts[len];
        if (code - first < count)
            return h.symbols[size_t(index + (code - first))];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    error = std::string("invalid Huffman code in ") + what;
    return -1;
}

struct Inflater {
    BitReader br;
    size_t maxOut;
    std::vector<uint8_t>& out;
    size_t start; // out.size() on entry; distances/Adler cover the rest
    std::string& error;
    bool raw = false; // raw DEFLATE (zip entry): no zlib hdr/Adler

    bool Fail(const char* msg) { error = msg; return false; }
    bool Bits(int need, uint32_t& v) {
        if (br.Bits(need, v)) return true;
        return Fail("truncated zlib stream in fastfile");
    }
    bool RoomFor(size_t add) {
        if (add <= maxOut && out.size() <= maxOut - add) return true;
        return Fail("inflated zone exceeds size cap");
    }

    bool StoredBlock() {
        br.AlignToByte();
        uint32_t len, nlen;
        if (!Bits(16, len) || !Bits(16, nlen)) return false;
        if (len != (~nlen & 0xFFFFu))
            return Fail("corrupt stored block length in fastfile");
        if (!RoomFor(len)) return false;
        for (uint32_t i = 0; i < len; ++i) {
            uint32_t byte;
            if (!Bits(8, byte)) return false;
            out.push_back(uint8_t(byte));
        }
        return true;
    }

    bool CompressedBlock(const Huffman& lit, const Huffman& dist) {
        static const uint16_t kLenBase[29] = {
            3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
            35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const uint8_t kLenExtra[29] = {
            0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
            3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const uint16_t kDistBase[30] = {
            1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
            257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
            8193, 12289, 16385, 24577};
        static const uint8_t kDistExtra[30] = {
            0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
            7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int sym = DecodeSymbol(br, lit, "literal/length code", error);
            if (sym < 0) return false;
            if (sym < 256) {
                if (!RoomFor(1)) return false;
                out.push_back(uint8_t(sym));
                continue;
            }
            if (sym == 256) return true; // end of block
            if (sym > 285)
                return Fail("invalid length symbol in fastfile");
            uint32_t extra;
            if (!Bits(kLenExtra[sym - 257], extra)) return false;
            size_t length = size_t(kLenBase[sym - 257]) + extra;
            int dsym = DecodeSymbol(br, dist, "distance code", error);
            if (dsym < 0) return false;
            if (dsym > 29)
                return Fail("invalid distance symbol in fastfile");
            if (!Bits(kDistExtra[dsym], extra)) return false;
            size_t distance = size_t(kDistBase[dsym]) + extra;
            if (distance > out.size() - start)
                return Fail("distance too far back in fastfile");
            if (!RoomFor(length)) return false;
            for (size_t i = 0; i < length; ++i)
                out.push_back(out[out.size() - distance]);
        }
    }

    bool FixedBlock() {
        uint8_t litLengths[288], distLengths[32];
        for (int i = 0; i < 144; ++i) litLengths[i] = 8;
        for (int i = 144; i < 256; ++i) litLengths[i] = 9;
        for (int i = 256; i < 280; ++i) litLengths[i] = 7;
        for (int i = 280; i < 288; ++i) litLengths[i] = 8;
        for (int i = 0; i < 32; ++i) distLengths[i] = 5;
        Huffman lit, dist;
        if (!BuildHuffman(litLengths, 288, lit, false,
                          "fixed literal/length code", error) ||
            !BuildHuffman(distLengths, 32, dist, false,
                          "fixed distance code", error))
            return false;
        return CompressedBlock(lit, dist);
    }

    bool DynamicBlock() {
        uint32_t v;
        if (!Bits(5, v)) return false;
        size_t hlit = v + 257;
        if (!Bits(5, v)) return false;
        size_t hdist = v + 1;
        if (!Bits(4, v)) return false;
        size_t hclen = v + 4;
        if (hlit > 288 || hdist > 32)
            return Fail("invalid dynamic Huffman table size in fastfile");
        static const uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10,
                                           5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        uint8_t codeLengths[19] = {};
        for (size_t i = 0; i < hclen; ++i) {
            if (!Bits(3, v)) return false;
            codeLengths[kOrder[i]] = uint8_t(v);
        }
        Huffman codeLen;
        if (!BuildHuffman(codeLengths, 19, codeLen, false,
                          "code-length code", error))
            return false;
        std::vector<uint8_t> lengths(hlit + hdist, 0);
        size_t idx = 0;
        while (idx < lengths.size()) {
            int sym = DecodeSymbol(br, codeLen, "code-length code", error);
            if (sym < 0) return false;
            if (sym < 16) {
                lengths[idx++] = uint8_t(sym);
                continue;
            }
            size_t repeat;
            uint8_t fill;
            if (sym == 16) {
                if (idx == 0)
                    return Fail("repeat with no previous code length "
                                "in fastfile");
                if (!Bits(2, v)) return false;
                repeat = 3 + v;
                fill = lengths[idx - 1];
            } else if (sym == 17) {
                if (!Bits(3, v)) return false;
                repeat = 3 + v;
                fill = 0;
            } else if (sym == 18) {
                if (!Bits(7, v)) return false;
                repeat = 11 + v;
                fill = 0;
            } else {
                return Fail("invalid code-length symbol in fastfile");
            }
            if (repeat > lengths.size() - idx)
                return Fail("code lengths overrun table in fastfile");
            while (repeat--) lengths[idx++] = fill;
        }
        if (lengths[256] == 0)
            return Fail("missing end-of-block code in fastfile");
        Huffman lit, dist;
        if (!BuildHuffman(lengths.data(), hlit, lit, false,
                          "literal/length code", error) ||
            !BuildHuffman(lengths.data() + hlit, hdist, dist, true,
                          "distance code", error))
            return false;
        return CompressedBlock(lit, dist);
    }

    bool Run() {
        if (raw) {
            br.pos = 0;
        } else {
        if (br.size < 2) return Fail("truncated zlib stream in fastfile");
        uint32_t cmf = br.data[0], flg = br.data[1];
        if (((cmf << 8) + flg) % 31 != 0)
            return Fail("corrupt zlib header in fastfile");
        if ((cmf & 0x0Fu) != 8)
            return Fail("unsupported zlib compression method in fastfile");
        if ((cmf >> 4) > 7)
            return Fail("invalid zlib window size in fastfile");
        if (flg & 0x20u)
            return Fail("preset dictionary zlib stream not supported");
        br.pos = 2;
        }
        // Reserve a sane first chunk without trusting the stream: the
        // cap is 512 MB, zones are a few MB.
        size_t want = br.size * 3 + 65536;
        if (want > (16u << 20)) want = 16u << 20;
        if (want > maxOut) want = maxOut;
        if (out.capacity() < start + want) out.reserve(start + want);

        for (;;) {
            uint32_t bfinal, btype;
            if (!Bits(1, bfinal) || !Bits(2, btype)) return false;
            bool ok;
            if (btype == 0) ok = StoredBlock();
            else if (btype == 1) ok = FixedBlock();
            else if (btype == 2) ok = DynamicBlock();
            else return Fail("invalid DEFLATE block type in fastfile");
            if (!ok) return false;
            if (bfinal) break;
        }
        if (raw) return true;
        // Adler-32 of the inflated bytes, big-endian, byte-aligned.
        br.AlignToByte();
        uint32_t storedAdler = 0;
        for (int i = 0; i < 4; ++i) {
            uint32_t byte;
            if (!Bits(8, byte)) return false;
            storedAdler = (storedAdler << 8) | byte;
        }
        uint32_t a = 1, b = 0;
        size_t i = start;
        while (i < out.size()) {
            size_t chunk = out.size() - i;
            if (chunk > 5552) chunk = 5552; // defer mod, no overflow
            for (size_t j = 0; j < chunk; ++j) {
                a += out[i++];
                b += a;
            }
            a %= 65521;
            b %= 65521;
        }
        if (((b << 16) | a) != storedAdler)
            return Fail("zlib Adler-32 mismatch in fastfile");
        return true;
    }
};

bool BuiltinInflateBytes(const uint8_t* data, size_t size, size_t maxOut,
                         std::vector<uint8_t>& out, std::string& error) {
    if (!data && size) {
        error = "truncated zlib stream in fastfile";
        return false;
    }
    Inflater inflater{BitReader{data, size}, maxOut, out, out.size(),
                      error};
    return inflater.Run();
}

} // namespace

InflateFn BuiltinInflate() { return &BuiltinInflateBytes; }

bool InflateRawDeflate(const uint8_t* data, size_t size, size_t maxOut,
                       std::vector<uint8_t>& out, std::string& error) {
    if (!data && size) {
        error = "truncated deflate stream";
        return false;
    }
    Inflater inflater{BitReader{data, size}, maxOut, out, out.size(),
                      error, true};
    return inflater.Run();
}


const char* AssetTypeName(AssetType type) {
    // Retail g_assetNames (KisakCOD db_registry.cpp), ids 0..32.
    static const char* kNames[] = {
        "xmodelpieces", "physpreset", "xanim", "xmodel", "material",
        "techset", "image", "sound", "sndcurve", "loaded_sound",
        "col_map_sp", "col_map_mp", "com_map", "game_map_sp",
        "game_map_mp", "map_ents", "gfx_map", "lightdef", "ui_map",
        "font", "menufile", "menu", "localize", "weapon",
        "snddriverglobals", "fx", "impactfx", "aitype", "mptype",
        "character", "xmodelalias", "rawfile", "stringtable"};
    uint32_t id = uint32_t(type);
    return id < 33 ? kNames[id] : "unknown";
}

bool Zone::ReadU32(uint32_t offset, uint32_t& out) const {
    if (size_t(offset) + 4 > m_image.size()) return false;
    out = LoadU32(m_image.data() + offset);
    return true;
}
bool Zone::ReadBytes(uint32_t offset, void* dst, size_t count) const {
    if (size_t(offset) + count > m_image.size()) return false;
    std::memcpy(dst, m_image.data() + offset, count);
    return true;
}
const ZoneAsset* Zone::ResolveAlias(uint32_t fixup,
                                    AssetType type) const {
    uint32_t block = 0, pos = 0;
    if (!DecodeBlockAlias(fixup, block, pos)) return nullptr;
    // Slot must lie inside its block (XFile header block sizes);
    // a recorded slot always does, this guards corrupt fixups.
    if (m_header.blockSize[block] && pos >= m_header.blockSize[block])
        return nullptr;
    auto it = m_aliasSlots.find(fixup);
    if (it == m_aliasSlots.end()) return nullptr;
    if (type != AssetType::Count && it->second.type != type)
        return nullptr;
    return &it->second;
}
bool Zone::ResolvePtr(uint32_t fixup, uint32_t& offset) const {
    // Block alias -> recorded asset header (see header). Anything
    // else has no stream offset; fail so decoders fall back instead
    // of reading shifted garbage.
    const ZoneAsset* asset = ResolveAlias(fixup, AssetType::Count);
    if (!asset || !asset->headerOffset) return false;
    offset = asset->headerOffset;
    return true;
}
bool Zone::ResolveAliasTarget(uint32_t fixup, AliasTarget& out) const {
    uint32_t block = 0, pos = 0;
    if (!DecodeBlockAlias(fixup, block, pos)) return false;
    auto it = m_aliasTargets.find(fixup);
    if (it == m_aliasTargets.end()) return false;
    out = it->second; return true;
}
bool Zone::ResolveAliasTarget(uint32_t fixup, const char* tag,
                              AliasTarget& out) const {
    if (!ResolveAliasTarget(fixup, out)) return false;
    return tag && out.tag == tag;
}
bool Zone::ReadCString(uint32_t offset, std::string& out) const {
    if (offset >= m_image.size()) return false;
    const char* begin = reinterpret_cast<const char*>(m_image.data() + offset);
    size_t maxLen = m_image.size() - offset;
    size_t len = 0;
    while (len < maxLen && begin[len] != '\0') {
        unsigned char c = (unsigned char)begin[len];
        if (c < 0x20 || c > 0x7E) return false;
        ++len;
        if (len > 512) return false;
    }
    if (len == maxLen) return false;
    out.assign(begin, len);
    return true;
}
const ZoneAsset* Zone::Find(const std::string& name, AssetType type) const {
    for (const auto& a : m_assets)
        if (a.type == type && a.name == name) return &a;
    return nullptr;
}

namespace {

// ---- stream walker ----------------------------------------------------
// Mirrors KisakCOD db_load.cpp Load_* order/sizes for the asset types
// in lobby/common zones, tracking the stream cursor AND zone block
// positions. Block simulation follows unlinker_pc zone_stream.cpp:
// asset structs allocate in temp (rewound after each asset-pointer
// load), nested data in virtual, xmodel verts in vertex (7) and
// triIndices in index (8), image loadDefs / loaded-sound data in
// temp. Every Skip() is one AllocLoad chunk: align the current
// block (3 unless annotated: strings/bytes 0, shorts 1, packed
// verts/nodes/constants 15), then advance it. That lets the walker
// place alias slots (the handle field an asset was first loaded
// through) in the virtual block and record them by their
// ((block<<28)|pos)+1 fixup, so later alias references -- xmodel
// materialHandles like 0x4000fc45 -- resolve to the recorded
// material. Follow (-1/-2) fields consume inline bytes; block-alias
// fields consume none; unconditional AllocLoad fields consume
// whenever non-null.
struct Walker {
    const Zone& zone;
    uint32_t cur = 0; // dataPos: inflated-image read cursor
    bool ok = true;
    std::string fail;
    std::vector<ZoneAsset>* nested = nullptr;
    std::map<uint32_t, ZoneAsset>* aliasSlots = nullptr;
    std::map<uint32_t, AliasTarget>* aliasTargets = nullptr;
    // Exact retail block simulation (unlinker zone_stream.cpp
    // StreamState): positions[9], tempPeak (TEMP high-water,
    // CheckEnd compares it with blockSize[0]), tempMemoryPosition
    // (next TEMP object address; Pop rewinds positions[TEMP] but
    // never this), current block (starts TEMP), open-block stack
    // {oldBlock, positions[openedBlock]}.
    uint32_t blockPos[kBlockCount] = {};
    uint32_t tempPeak = 0;
    uint64_t tempMemory = 0;
    uint64_t runtimeQueued[kBlockCount] = {}; // blocks 2/3 bytes
    int block = 0; // TEMP
    std::vector<std::pair<int, uint32_t>> blockStack;
    bool structTemp = false; // first Skip is the asset struct
    bool structVirtual = true; // Load_X pushes VIRTUAL after it
    uint32_t lastAllocPos = 0;
    size_t aliasResolved = 0, aliasUnresolved = 0;
    std::string firstDivergence;
    static constexpr uint32_t kUnknownSlot = 0xFFFFFFFFu;
    struct AllocChunk { uint32_t streamStart, bytes, blockPos; int block; };
    std::vector<AllocChunk> allocs;
    uint32_t SlotPosForField(uint32_t field) const {
        size_t lo = 0, hi = allocs.size();
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (allocs[mid].streamStart <= field) lo = mid + 1;
            else hi = mid;
        }
        if (lo == 0) return kUnknownSlot;
        const AllocChunk& ch = allocs[lo - 1];
        if (ch.block != 4 || field + 4 > ch.streamStart + ch.bytes)
            return kUnknownSlot;
        return ch.blockPos + (field - ch.streamStart);
    }
    // --- exact DB_* primitives (zone_stream.cpp) ---
    void MoveTo(uint64_t pos) {
        if (pos > 0xFFFFFFFFull) pos = 0xFFFFFFFFull;
        uint32_t hdr = zone.Header().blockSize[block];
        if (firstDivergence.empty() && hdr && pos > hdr) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                "block %d pos %llu exceeds header %u at stream %u",
                block, (unsigned long long)pos, hdr, cur);
            firstDivergence = buf;
        }
        blockPos[block] = uint32_t(pos);
        if (block == 0 && blockPos[0] > tempPeak)
            tempPeak = blockPos[0];
    }
    void PushBlock(int b) { // DB_PushStreamPos
        blockStack.push_back({block, blockPos[b]});
        block = b;
    }
    void PopBlock() { // DB_PopStreamPos: only TEMP rewinds
        auto prev = blockStack.back(); blockStack.pop_back();
        if (block == 0) blockPos[0] = prev.second;
        block = prev.first;
    }
    uint32_t AllocHere(uint32_t align) { // DB_AllocStreamPos
        MoveTo((uint64_t(blockPos[block]) + align) & ~uint64_t(align));
        if (block == 0)
            tempMemory = (tempMemory + align) & ~uint64_t(align);
        lastAllocPos = blockPos[block];
        return lastAllocPos;
    }
    // Load_Stream(true, bytes) in current block. Runtime blocks
    // 1-3 consume no inflated bytes (2/3 queue for after the
    // walk); positions still advance (zone_stream.cpp:260-285).
    bool StreamBytes(uint64_t bytes) {
        bool runtime = block >= 1 && block <= 3;
        if (!runtime && uint64_t(cur) + bytes > zone.Size())
            return Fail("stream overrun");
        uint32_t streamStart = cur;
        int chunkBlock = block;
        uint32_t chunkPos = lastAllocPos;
        MoveTo(uint64_t(blockPos[block]) + bytes);
        if (block == 0) tempMemory += bytes;
        if (runtime) {
            if (block != 1) runtimeQueued[block] += bytes;
        } else {
            if (bytes)
                allocs.push_back({streamStart, uint32_t(bytes),
                                  chunkPos, chunkBlock});
            cur += uint32_t(bytes);
        }
        return true;
    }
    // DB_InsertPointer: fresh 4-byte VIRTUAL slot, before data.
    uint32_t InsertVirtualSlot() {
        PushBlock(4);
        uint32_t slot = AllocHere(3);
        MoveTo(uint64_t(blockPos[4]) + 4);
        PopBlock();
        return slot;
    }
    bool Fail(const char* why) {
        if (fail.empty()) fail = why;
        ok = false; return false;
    }
    uint8_t U8(uint32_t o) const {
        return o < zone.Size() ? zone.Data()[o] : 0;
    }
    uint16_t U16(uint32_t o) const {
        return o + 2 <= zone.Size()
                   ? uint16_t(zone.Data()[o] | (zone.Data()[o + 1] << 8))
                   : 0;
    }
    uint32_t U32(uint32_t o) const {
        uint32_t v = 0; zone.ReadU32(o, v); return v;
    }
    float F32(uint32_t o) const {
        uint32_t b = U32(o); float f; std::memcpy(&f, &b, 4); return f;
    }
    bool Room(uint64_t bytes) {
        if (uint64_t(cur) + bytes > zone.Size())
            return Fail("stream overrun");
        return true;
    }
    // One AllocLoad chunk: DB_AllocStreamPos(align) then
    // Load_Stream(true, bytes) in the current block. The asset
    // struct chunk streams in TEMP (handler pushed TEMP), then
    // Load_X pushes VIRTUAL for nested data (structVirtual;
    // StringTable is the exception, nested stays TEMP).
    bool Skip(uint64_t bytes, uint32_t align = 3) {
        if (structTemp) {
            structTemp = false;
            AllocHere(align);
            if (!StreamBytes(bytes)) return false;
            if (structVirtual) PushBlock(4);
            return true;
        }
        AllocHere(align);
        return StreamBytes(bytes);
    }
    bool SkipIn(int allocBlock, uint64_t bytes, uint32_t align = 3) {
        PushBlock(allocBlock);
        bool okSkip = Skip(bytes, align);
        PopBlock();
        return okSkip;
    }
    // Runtime-block array: Alloc + Load_Stream in block 1/2/3
    // (no inflated bytes; 2/3 queued). Follow-only.
    bool RuntimeBytes(uint32_t field, uint64_t bytes,
                      uint32_t align = 3, int rtBlock = 1) {
        if (U32(field) != kPtrFollow) return true;
        return SkipIn(rtBlock, bytes, align);
    }
    // XString: follow-only (load_custom.cpp LoadStringPointer);
    // inserted/alias consume no bytes.
    bool XString(uint32_t field, std::string* out = nullptr) {
        if (U32(field) == kPtrFollow) {
            std::string str;
            if (!zone.ReadCString(cur, str))
                return Fail("inline string unreadable");
            if (out) *out = str;
            return Skip(str.size() + 1, 0); // DB_LoadString align 0
        }
        return true;
    }
    // Plain array field: follow-only inline; alias/null none.
    // (unconditional kept for call-site compat; no caller sets it)
    bool Array(uint32_t field, uint64_t bytes, bool unconditional,
               uint32_t* at = nullptr, uint32_t align = 3,
               uint32_t* blockAt = nullptr, int allocBlock = -1) {
        uint32_t v = U32(field);
        if (at) *at = cur;
        if (v == 0) return true;
        if (v == kPtrFollow || unconditional) {
            bool okSkip = allocBlock >= 0
                              ? SkipIn(allocBlock, bytes, align)
                              : Skip(bytes, align);
            if (blockAt) *blockAt = lastAllocPos;
            return okSkip;
        }
        return true; // alias (incl. inserted on plain field)
    }
    void RegisterAlias(uint32_t slotPos, AssetType type,
                       const char* tag, uint32_t header,
                       const std::string& name, bool topLevel) {
        if (slotPos == kUnknownSlot) return;
        uint32_t fixup = BlockAliasFixup(4, slotPos);
        ZoneAsset asset; asset.name = name; asset.type = type;
        asset.headerOffset = header; asset.aliasFixup = fixup;
        if (aliasSlots) (*aliasSlots)[fixup] = asset;
        if (aliasTargets) {
            AliasTarget t; t.fixup = fixup; t.block = 4;
            t.slotPos = slotPos; t.type = type; t.tag = tag;
            t.streamOffset = header; t.headerOffset = header;
            t.name = name; t.topLevel = topLevel;
            (*aliasTargets)[fixup] = t;
        }
    }
    // DB_ConvertOffsetToAlias: slot must already be loaded
    // (pos+4 <= positions[block]), block != TEMP, tag must match.
    // Recorded-slot type mismatch is a hard walk failure;
    // unrecorded slot (placement unmodelled) is counted, not
    // fatal, so enumeration survives approximate loaders.
    bool ConvertAlias(uint32_t fixup, AssetType type,
                      const char* tag) {
        uint32_t blk = 0, pos = 0;
        if (!DecodeBlockAlias(fixup, blk, pos)) {
            ++aliasUnresolved; return true;
        }
        if (uint64_t(pos) + 4 > blockPos[blk] && aliasTargets) {
            ++aliasUnresolved;
            if (firstDivergence.empty()) {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                    "alias 0x%08x slot block%u pos%u not yet loaded "
                    "(pos %u) expected %s at stream %u",
                    fixup, blk, pos, blockPos[blk], tag, cur);
                firstDivergence = buf;
            }
            return true;
        }
        if (aliasTargets) {
            auto it = aliasTargets->find(fixup);
            if (it != aliasTargets->end()) {
                if (it->second.type != type) {
                    char buf[192];
                    std::snprintf(buf, sizeof(buf),
                        "alias 0x%08x type mismatch: slot is %s, "
                        "expected %s at stream %u",
                        fixup, it->second.tag.c_str(), tag, cur);
                    return Fail(buf);
                }
                ++aliasResolved; return true;
            }
        }
        ++aliasUnresolved;
        return true;
    }
    bool PtrAsset(AssetType type, uint32_t field,
                  uint32_t slotPos = kUnknownSlot);
};

bool SkipImage(Walker& w, uint32_t base);
bool SkipMaterial(Walker& w, uint32_t base);
bool SkipTechSet(Walker& w, uint32_t base);
bool SkipPhysPreset(Walker& w, uint32_t base);

bool SkipImage(Walker& w, uint32_t base) { // GfxImage 36
    if (!w.Skip(36)) return false;
    if (!w.XString(base + 32)) return false;      // name
    uint32_t tex = w.U32(base + 4);               // texture.loadDef
    if (tex == kPtrFollow || tex == kPtrTemp) {
        if (!w.Room(16)) return false;
        uint32_t resourceSize = w.U32(w.cur + 12);
        if (resourceSize > 256u * 1024 * 1024) return w.Fail("image resourceSize implausible");
        // loadDef allocates in temp (Load_GfxTextureLoad pushes
        // temp), so its bytes never advance the virtual block --
        // but an inserted (-2) loadDef still allocates its alias
        // slot in virtual first (DB_InsertPointer,
        // load_r_image.cpp:21-25). The GfxImage struct lives in
        // temp, so retail marks inline loadDefs -2; skipping the
        // slot drifted virtual by 4 per image.
        if (tex == kPtrTemp) w.InsertVirtualSlot();
        return w.SkipIn(0, 16ull + resourceSize);
    }
    return true;
}

bool SkipTechnique(Walker& w) { // MaterialTechnique: 8 + passes + name
    // KisakCOD Load_MaterialTechnique: 8-byte header (name, flags,
    // passCount u16 @+6), passArray[passCount] inline (20B each:
    // vertexDecl, vertexShader, pixelShader, arg counts, args),
    // then technique name string.
    if (!w.Room(8)) return false;
    uint32_t base = w.cur;
    uint32_t passCount = w.U16(base + 6);
    if (passCount > 16) return w.Fail("technique passCount implausible");
    if (!w.Skip(8)) return false;
    uint32_t passes = w.cur;
    if (!w.Skip(20ull * passCount)) return false;
    for (uint32_t i = 0; i < passCount; ++i) {
        uint32_t pass = passes + 20 * i;
        // vertexDecl: follow = inline 100B MaterialVertexDeclaration.
        if (w.U32(pass) == kPtrFollow) {
            if (!w.Skip(100)) return false;
        }
        for (int s = 0; s < 2; ++s) { // vertex/pixel shader ptrs @+4/+8
            uint32_t shader = w.U32(pass + 4 + 4 * s);
            if (shader == kPtrFollow) { // retail: ==-1 only
                // Material{Vertex,Pixel}Shader 16B: name, prog{ptr,
                // loadDef{program, programSize u16, loadForRenderer}};
                // then name string, then program DWORDs if non-null.
                if (!w.Room(16)) return false;
                uint32_t sb = w.cur;
                uint32_t prog = w.U32(sb + 8);
                uint32_t progSize = w.U16(sb + 12);
                if (progSize > 1u << 20) return w.Fail("shader programSize implausible");
                if (!w.Skip(16)) return false;
                if (!w.XString(sb)) return false;
                if (prog) if (!w.Skip(4ull * progSize)) return false;
            }
        }
        // args: following only (load_r_material.cpp:307-318), 8B each; type 1/7 with
        // follow literalConst streams 4 floats after the array.
        uint32_t argCount = w.U8(pass + 12) + w.U8(pass + 13) +
                            w.U8(pass + 14);
        if (argCount > 256) return w.Fail("shader argCount implausible");
        if (w.U32(pass + 16) == kPtrFollow) {
            uint32_t args = w.cur;
            if (!w.Skip(8ull * argCount)) return false;
            for (uint32_t a = 0; a < argCount; ++a) {
                uint32_t type = w.U16(args + 8 * a);
                if ((type == 1 || type == 7) &&
                    w.U32(args + 8 * a + 4) == kPtrFollow)
                    if (!w.Skip(16)) return false;
            }
        }
    }
    return w.XString(base); // technique name
}


bool SkipTechSet(Walker& w, uint32_t base) { // 148 + name + techniques
    // KisakCOD: TECHNIQUE_COUNT=34, techniques[34] inside the 148B
    // struct at +12; Load_MaterialTechniquePtrArray(0,34) streams
    // only follow techniques, no extra pointer array in the stream.
    if (!w.Skip(148)) return false;
    if (!w.XString(base)) return false;
    for (int i = 0; i < 34; ++i) {
        uint32_t v = w.U32(base + 12 + 4 * i);
        if (v == kPtrFollow || v == kPtrTemp)
            if (!SkipTechnique(w)) return false;
    }
    return true;
}

bool SkipMaterial(Walker& w, uint32_t base) { // Material 80
    uint32_t texCount = w.U8(base + 58), constCount = w.U8(base + 59),
             bitsCount = w.U8(base + 60);
    if (texCount > 64 || constCount > 64 || bitsCount > 64)
        return w.Fail("material counts implausible");
    if (!w.Skip(80)) return false;
    if (!w.XString(base)) return false; // info.name
    if (!w.PtrAsset(AssetType::TechniqueSet, base + 64)) return false;
    uint32_t table = 0, tableBlockPos = Walker::kUnknownSlot;
    if (!w.Array(base + 68, 12ull * texCount, false, &table, 3,
                 &tableBlockPos))
        return false;
    if (w.U32(base + 68) == kPtrFollow) { // textureTable follow-only
        for (uint32_t i = 0; i < texCount; ++i) {
            uint32_t entry = table + 12 * i;
            uint8_t semantic = w.U8(entry + 7);
            uint32_t img = w.U32(entry + 8);
            if (img == kPtrFollow || img == kPtrTemp) {
                if (semantic == 11) { // water_t 68 + arrays + image
                    if (!w.Room(68)) return false;
                    uint32_t water = w.cur;
                    // water_t: writable0 H0@4 wTerm@8 M@12 N@16 image@64
                    uint32_t m = w.U32(water + 12), n = w.U32(water + 16);
                    if (n > 1024 || m > 1024) return w.Fail("water dims implausible");
                    if (!w.Skip(68)) return false;
                    if (w.U32(water + 4)) if (!w.Skip(8ull * n * m)) return false;
                    if (w.U32(water + 8)) if (!w.Skip(4ull * n * m)) return false;
                    if (!w.PtrAsset(AssetType::Image, water + 64))
                        return false;
                } else if (!w.PtrAsset(
                               AssetType::Image, entry + 8,
                               tableBlockPos == Walker::kUnknownSlot
                                   ? Walker::kUnknownSlot
                                   : tableBlockPos + 12 * i + 8))
                    return false;
            }
        }
    }
    // AllocLoad_MaterialConstantDef aligns 15.
    if (!w.Array(base + 72, 32ull * constCount, false, nullptr, 15))
        return false;
    if (!w.Array(base + 76, 8ull * bitsCount, false)) return false;
    return true;
}

bool SkipPhysPreset(Walker& w, uint32_t base) { // 44 + 2 strings
    // PhysPreset: name@0 ... sndAliasPrefix@28 (xanim.h). Reading
    // +40 missed the inline prefix string and desynced the walk.
    return w.Skip(44) && w.XString(base) && w.XString(base + 28);
}

bool SkipXAnim(Walker& w, uint32_t base) { // XAnimParts 88
    uint32_t dataByte = w.U16(base + 4), dataShort = w.U16(base + 6),
             dataInt = w.U16(base + 8), randByte = w.U16(base + 10),
             randInt = w.U16(base + 12), numFrames = w.U16(base + 14);
    uint32_t boneTotal = w.U8(base + 27), notify = w.U8(base + 28);
    uint32_t randShort = w.U32(base + 32);
    if (boneTotal > 128 || randShort > 1u << 22) return w.Fail("xanim counts implausible");
    if (!w.Skip(88)) return false;
    if (!w.XString(base)) return false;
    if (!w.Array(base + 48, 2ull * boneTotal, false, nullptr, 1))
        return false; // AllocLoad_ScriptString align 1
    if (!w.Array(base + 80, 8ull * notify, false)) return false;
    if (w.U32(base + 84) == kPtrFollow) { // deltaPart 8 + trans + quat
        if (!w.Room(8)) return false;
        uint32_t delta = w.cur;
        if (!w.Skip(8)) return false;
        if (w.U32(delta)) { // XAnimPartTrans: 4 + data
            if (!w.Room(4)) return false;
            uint16_t size = w.U16(w.cur);
            bool small = w.U8(w.cur + 2) != 0;
            if (!w.Skip(4)) return false;
            if (size == 0) { if (!w.Skip(12)) return false; }
            else {
                // frames header 28 (min/size floats + ptrs), indices,
                // then frame vectors.
                if (!w.Skip(28)) return false;
                if (!w.Skip(numFrames >= 256 ? 2ull * (size + 1)
                                             : uint64_t(size + 1),
                            numFrames >= 256 ? 1 : 0))
                    return false;
                if (!w.Skip((small ? 3ull : 6ull) * (size + 1),
                            small ? 0 : 1))
                    return false;
            }
        }
        if (w.U32(delta + 4)) { // delta quat: 4 + data
            if (!w.Room(4)) return false;
            uint16_t size = w.U16(w.cur);
            if (!w.Skip(4)) return false;
            if (size == 0) { if (!w.Skip(4)) return false; }
            else {
                if (!w.Skip(numFrames >= 256 ? 2ull * (size + 1)
                                             : uint64_t(size + 1),
                            numFrames >= 256 ? 1 : 0))
                    return false;
                if (!w.Skip(4ull * (size + 1), 1)) return false;
            }
        }
    }
    if (!w.Array(base + 52, dataByte, false, nullptr, 0)) return false;
    if (!w.Array(base + 56, 2ull * dataShort, false, nullptr, 1))
        return false;
    if (!w.Array(base + 60, 4ull * dataInt, false)) return false;
    if (!w.Array(base + 64, 2ull * randShort, false, nullptr, 1))
        return false;
    if (!w.Array(base + 68, randByte, false, nullptr, 0)) return false;
    if (!w.Array(base + 72, 4ull * randInt, false)) return false;
    // Load_XAnimIndices: indexCount bytes (numframes<256) or shorts,
    // streamed when the indices pointer is non-null.
    uint32_t indexCount = w.U32(base + 36);
    if (indexCount > 1u << 22) return w.Fail("xanim indexCount implausible");
    if (w.U32(base + 76) == kPtrFollow)
        return w.Skip(uint64_t(indexCount) * (numFrames >= 256 ? 2 : 1),
                      numFrames >= 256 ? 1 : 0);
    return true;
}

bool SkipXModel(Walker& w, uint32_t base) { // XModel 220
    uint32_t numBones = w.U8(base + 4), numRoot = w.U8(base + 5),
             numSurfs = w.U8(base + 6);
    int32_t numColl = int32_t(w.U32(base + 156));
    if (numBones > 128 || numRoot > numBones || numSurfs > 64 ||
        numColl < 0 || numColl > 256)
        return w.Fail("xmodel counts implausible");
    uint32_t nonRoot = numBones - numRoot;
    if (!w.Skip(220)) return false;
    if (!w.XString(base)) return false;
    if (!w.Array(base + 8, 2ull * numBones, false, nullptr, 1))
        return false; // boneNames ScriptString align 1
    if (!w.Array(base + 12, nonRoot, false, nullptr, 0)) return false;
    if (!w.Array(base + 16, 8ull * nonRoot, false, nullptr, 1))
        return false; // quats short align 1
    if (!w.Array(base + 20, 16ull * nonRoot, false)) return false;
    if (!w.Array(base + 24, numBones, false, nullptr, 0)) return false;
    if (!w.Array(base + 28, 32ull * numBones, false)) return false;
    uint32_t surfs = 0;
    if (!w.Array(base + 32, 56ull * numSurfs, false, &surfs)) return false;
    if (w.U32(base + 32) == kPtrFollow) { // surfs follow-only
        for (uint32_t s = 0; s < numSurfs; ++s) {
            uint32_t sb = surfs + 56 * s;
            uint32_t vertCount = w.U16(sb + 2), triCount = w.U16(sb + 4);
            uint32_t blend = 0;
            const uint32_t mult[4] = {1, 3, 5, 7};
            for (int k = 0; k < 4; ++k) {
                int16_t c = int16_t(w.U16(sb + 16 + 2 * k));
                if (c < 0) return w.Fail("xmodel blend count negative");
                blend += mult[k] * uint32_t(c);
            }
            uint32_t vertListCount = w.U32(sb + 32);
            if (vertListCount > 4096) return w.Fail("xmodel vertListCount implausible");
            if (!w.Array(sb + 24, 2ull * blend, false, nullptr, 1))
                return false; // vertsBlend align 1
            // verts0: vertex block (7), AllocLoad align 15.
            if (!w.Array(sb + 28, 32ull * vertCount, false, nullptr,
                         15, nullptr, 7))
                return false;
            uint32_t vertList = 0;
            if (!w.Array(sb + 36, 12ull * vertListCount, false, &vertList))
                return false;
            if (w.U32(sb + 36) == kPtrFollow) { // vertList follow-only
                for (uint32_t v = 0; v < vertListCount; ++v) {
                    uint32_t tree = w.U32(vertList + 12 * v + 8);
                    if (tree == kPtrFollow) { // retail: ==-1 only
                        if (!w.Room(40)) return false;
                        uint32_t tb = w.cur;
                        // XSurfaceCollisionTree (xanim.h): trans[3]@0
                        // scale[3]@12 nodeCount@24 nodes@28
                        // leafCount@32 leafs@36. Old +32/+36/+24/+28
                        // reading desynced every later surface/material.
                        uint32_t nodes = w.U32(tb + 24),
                                 leafs = w.U32(tb + 32);
                        if (nodes > 65536 || leafs > 65536)
                            return w.Fail("collision tree counts implausible");
                        if (!w.Skip(40)) return false;
                        if (w.U32(tb + 28)) // nodes align 15
                            if (!w.Skip(16ull * nodes, 15)) return false;
                        if (w.U32(tb + 36)) // leafs align 1
                            if (!w.Skip(2ull * leafs, 1)) return false;
                    }
                }
            }
            // triIndices: index block (8), AllocLoad align 15.
            if (!w.Array(sb + 12, 6ull * triCount, false, nullptr,
                         15, nullptr, 8))
                return false;
        }
    }
    uint32_t handles = 0, handlesBlockPos = Walker::kUnknownSlot;
    if (!w.Array(base + 36, 4ull * numSurfs, false, &handles, 3,
                 &handlesBlockPos))
        return false;
    if (w.U32(base + 36) == kPtrFollow) { // handles follow-only
        // materialHandles array is in virtual; entry s is the alias
        // slot later xmodels reference as ((4<<28)|(pos+4s))+1.
        for (uint32_t s = 0; s < numSurfs; ++s)
            if (!w.PtrAsset(AssetType::Material, handles + 4 * s,
                            handlesBlockPos == Walker::kUnknownSlot
                                ? Walker::kUnknownSlot
                                : handlesBlockPos + 4 * s))
                return false;
    }
    uint32_t coll = 0;
    if (!w.Array(base + 152, 44ull * uint32_t(numColl), false, &coll))
        return false;
    if (w.U32(base + 152) == kPtrFollow) { // collSurfs follow-only
        for (int32_t i = 0; i < numColl; ++i) {
            uint32_t cb = coll + 44 * i;
            // XModelCollSurf_s: collTris@0 numCollTris@4, tri 48B;
            // streamed only when following (Load_XModelCollSurf).
            if (w.U32(cb) == kPtrFollow) {
                uint32_t tris = w.U32(cb + 4);
                if (tris > 1u << 20) return w.Fail("xmodel collTris implausible");
                if (!w.Skip(48ull * tris)) return false;
            }
        }
    }
    if (!w.Array(base + 164, 40ull * numBones, false)) return false;
    if (!w.PtrAsset(AssetType::PhysPreset, base + 212)) return false;
    uint32_t geoms = w.U32(base + 216);
    if (geoms == kPtrFollow) { // physGeoms follow-only
        // PhysGeomList 44: count@0 geoms@4; PhysGeomInfo 68: brush@0.
        if (!w.Room(44)) return false;
        uint32_t gb = w.cur;
        uint32_t count = w.U32(gb);
        if (count > 1024) return w.Fail("physGeom count implausible");
        if (!w.Skip(44)) return false;
        if (w.U32(gb + 4)) {
            uint32_t infos = w.cur;
            if (!w.Skip(68ull * count)) return false;
            for (uint32_t i = 0; i < count; ++i) {
                if (w.U32(infos + 68 * i) != kPtrFollow) continue;
                // BrushWrapper 80: numsides@28 sides@32
                // baseAdjacentSide@44 totalEdgeCount@68 planes@72.
                if (!w.Room(80)) return false;
                uint32_t bb = w.cur;
                uint32_t sides = w.U32(bb + 28);
                int32_t edges = int32_t(w.U32(bb + 68));
                if (sides > 4096 || edges < 0 || edges > 65536)
                    return w.Fail("brush wrapper counts implausible");
                if (!w.Skip(80)) return false;
                if (w.U32(bb + 32)) { // sides: 12B each + follow planes
                    uint32_t sideArr = w.cur;
                    if (!w.Skip(12ull * sides)) return false;
                    for (uint32_t si = 0; si < sides; ++si)
                        if (w.U32(sideArr + 12 * si) == kPtrFollow)
                            if (!w.Skip(20)) return false; // cplane_s
                }
                if (w.U32(bb + 44)) if (!w.Skip(uint64_t(edges), 0)) return false;
                if (w.U32(bb + 72) == kPtrFollow)
                    if (!w.Skip(20ull * sides)) return false; // cplane_s
            }
        }
    }
    return true;
}


// ---- additional asset types (unlinker_pc cod4 load_*.cpp) -----------
// Pointer rules (src/core/zone_stream.h:97-106): 0=null,
// 0xFFFFFFFF=following (inline next), 0xFFFFFFFE=inserted (alias
// assets only, also inline), else offset alias (no stream bytes).
// Asset-pointer slots accept follow+inserted (PtrAsset); plain
// pointers accept follow only. Arrays: whole array first, then
// per-element trailing data in index order.

bool SkipSound(Walker& w, uint32_t base); // fwd (menu focusSound)
bool SkipFx(Walker& w, uint32_t base);    // fwd (weapon/impact)

bool SkipSound(Walker& w, uint32_t base) { // snd_alias_list_t 12
    // load_com_sndalias.cpp:342-370; snd_alias_t 92 (SZ:188-189)
    int32_t count = int32_t(w.U32(base + 8));
    if (count < 0 || count > 4096) return w.Fail("snd alias count implausible");
    if (!w.Skip(12) || !w.XString(base)) return false;
    if (w.U32(base + 4) == kPtrFollow) { // head, follow-only
        uint32_t aliases = w.cur;
        if (!w.Skip(92ull * uint32_t(count))) return false;
        for (int32_t i = 0; i < count; ++i) {
            uint32_t a = aliases + 92 * i;
            // aliasName/subtitle/secondary/chain strings SND:251-258
            for (int s = 0; s < 4; ++s)
                if (!w.XString(a + 4 * s)) return false;
            if (w.U32(a + 16) == kPtrFollow) { // SoundFile 12
                if (!w.Room(12)) return false;
                uint32_t sf = w.cur;
                uint8_t type = w.U8(sf);
                if (!w.Skip(12)) return false;
                if (type == 1) { // SAT_LOADED
                    if (!w.PtrAsset(AssetType::LoadedSound, sf + 4))
                        return false;
                } else { // streamed dir/name strings
                    if (!w.XString(sf + 4) || !w.XString(sf + 8))
                        return false;
                }
            }
            if (!w.PtrAsset(AssetType::SoundCurve, a + 72)) return false;
            if (w.U32(a + 88) == kPtrFollow) { // SpeakerMap 408
                uint32_t sm = w.cur;
                if (!w.Skip(408) || !w.XString(sm + 4)) return false;
            }
        }
    }
    return true;
}

bool SkipFxVisualSlot(Walker& w, uint32_t slot, uint8_t elemType) {
    // load_fx_effect.cpp:271-293
    if (elemType == 5) return w.PtrAsset(AssetType::XModel, slot);
    if (elemType == 10 || elemType == 8) return w.XString(slot);
    if (elemType == 6 || elemType == 7) return true;
    return w.PtrAsset(AssetType::Material, slot);
}

bool SkipFx(Walker& w, uint32_t base) { // FxEffectDef 32
    // load_fx_effect.cpp:557-595; FxElemDef 252 (SZ:28,30)
    int32_t n = int32_t(w.U32(base + 16)) + int32_t(w.U32(base + 20)) +
                int32_t(w.U32(base + 24));
    if (n < 0 || n > 4096) return w.Fail("fx elem count implausible");
    if (!w.Skip(32) || !w.XString(base)) return false;
    if (w.U32(base + 28) != kPtrFollow) return true; // elemDefs
    uint32_t elems = w.cur;
    if (!w.Skip(252ull * uint32_t(n))) return false;
    for (int32_t i = 0; i < n; ++i) {
        uint32_t e = elems + 252 * i;
        uint8_t elemType = w.U8(e + 176), visualCount = w.U8(e + 177);
        if (w.U32(e + 180) == kPtrFollow) // velSamples 96*(count+1)
            if (!w.Skip(96ull * (w.U8(e + 178) + 1))) return false;
        if (w.U32(e + 184) == kPtrFollow) // visSamples 48*(count+1)
            if (!w.Skip(48ull * (w.U8(e + 179) + 1))) return false;
        // visuals union @188 (FX:322-367)
        if (elemType == 9) { // decal markArray 8*visualCount
            if (w.U32(e + 188) == kPtrFollow) {
                uint32_t marks = w.cur;
                if (!w.Skip(8ull * visualCount)) return false;
                for (uint32_t j = 0; j < visualCount; ++j)
                    if (!w.PtrAsset(AssetType::Material, marks + 8 * j) ||
                        !w.PtrAsset(AssetType::Material, marks + 8 * j + 4))
                        return false;
            }
        } else if (visualCount <= 1) {
            if (!SkipFxVisualSlot(w, e + 188, elemType)) return false;
        } else if (w.U32(e + 188) == kPtrFollow) {
            uint32_t vis = w.cur;
            if (!w.Skip(4ull * visualCount)) return false;
            for (uint32_t j = 0; j < visualCount; ++j)
                if (!SkipFxVisualSlot(w, vis + 4 * j, elemType))
                    return false;
        }
        // effectOnImpact/Death/Emitted: name strings only FX:466-471
        for (int s = 0; s < 3; ++s)
            if (!w.XString(e + 216 + 4 * s)) return false;
        if (w.U32(e + 244) == kPtrFollow) { // FxTrailDef 28
            if (!w.Room(28)) return false;
            uint32_t tr = w.cur;
            int32_t verts = int32_t(w.U32(tr + 12));
            int32_t inds = int32_t(w.U32(tr + 20));
            if (verts < 0 || verts > 65536 || inds < 0 || inds > 262144)
                return w.Fail("fx trail counts implausible");
            if (!w.Skip(28)) return false;
            if (w.U32(tr + 16) == kPtrFollow)
                if (!w.Skip(20ull * uint32_t(verts))) return false;
            if (w.U32(tr + 24) == kPtrFollow)
                if (!w.Skip(2ull * uint32_t(inds))) return false;
        }
    }
    return true;
}

bool SkipImpactFx(Walker& w, uint32_t base) { // FxImpactTable 8
    // load_cg_effects.cpp:37-59; 12 entries x 132, 33 fx slots each
    if (!w.Skip(8) || !w.XString(base)) return false;
    if (w.U32(base + 4) != kPtrFollow) return true;
    uint32_t entries = w.cur;
    if (!w.Skip(12ull * 132)) return false;
    for (uint32_t i = 0; i < 12; ++i)
        for (uint32_t j = 0; j < 33; ++j)
            if (!w.PtrAsset(AssetType::Fx, entries + 132 * i + 4 * j))
                return false;
    return true;
}

bool SkipWeapon(Walker& w, uint32_t base) { // WeaponDef 2168
    // load_bg_weapons.cpp:89-905; offsets bg_weapons.h:173-538.
    // gunXModel[16]@12, handXModel@76: nested xmodels recorded by
    // PtrAsset, which is how viewmodel_* become findable.
    auto xs = [&](uint32_t off) { return w.XString(base + off); };
    auto xm = [&](uint32_t off) {
        return w.PtrAsset(AssetType::XModel, base + off);
    };
    auto mt = [&](uint32_t off) {
        return w.PtrAsset(AssetType::Material, base + off);
    };
    auto fx = [&](uint32_t off) {
        return w.PtrAsset(AssetType::Fx, base + off);
    };
    auto snd = [&](uint32_t off) {
        return w.PtrAsset(AssetType::Sound, base + off);
    };
    if (!w.Skip(2168)) return false;
    if (!xs(0) || !xs(4) || !xs(8)) return false;
    for (int i = 0; i < 16; ++i) if (!xm(12 + 4 * i)) return false;
    if (!xm(76)) return false;
    for (int i = 0; i < 33; ++i) if (!xs(80 + 4 * i)) return false;
    if (!xs(212)) return false;
    if (!fx(332) || !fx(336)) return false;
    for (int i = 0; i < 45; ++i) if (!snd(340 + 4 * i)) return false;
    if (w.U32(base + 520) == kPtrFollow) { // bounceSound[29]
        uint32_t arr = w.cur;
        if (!w.Skip(116)) return false;
        for (int i = 0; i < 29; ++i)
            if (!w.PtrAsset(AssetType::Sound, arr + 4 * i)) return false;
    }
    for (int i = 0; i < 4; ++i) if (!fx(524 + 4 * i)) return false;
    if (!mt(540) || !mt(544)) return false;
    for (int i = 0; i < 16; ++i) if (!xm(700 + 4 * i)) return false;
    if (!xm(764) || !xm(768) || !xm(772) || !xm(776)) return false;
    if (!mt(780) || !mt(788)) return false;
    if (!xs(804) || !xs(812) || !xs(832)) return false;
    if (!mt(1072) || !mt(1076)) return false;
    if (!mt(1304) || !mt(1316)) return false;
    if (!xs(1340)) return false;
    if (!xm(1412) || !fx(1420) || !fx(1428)) return false;
    if (!snd(1432) || !snd(1436)) return false;
    if (!fx(1704) || !fx(1732) || !snd(1736)) return false;
    for (int i = 0; i < 2; ++i) { // accuracy graphs L:751-834
        if (!xs(1900 + 4 * i)) return false;
        int32_t knots = int32_t(w.U32(base + 1924 + 4 * i));
        if (knots < 0 || knots > 4096)
            return w.Fail("weapon knot count implausible");
        if (w.U32(base + 1908 + 4 * i) == kPtrFollow)
            if (!w.Skip(8ull * uint32_t(knots))) return false;
        if (w.U32(base + 1916 + 4 * i) == kPtrFollow)
            if (!w.Skip(8ull * uint32_t(knots))) return false;
    }
    if (!xs(2012) || !xs(2016) || !xs(2036)) return false;
    if (!xs(2152) || !xs(2156)) return false;
    return true;
}

bool SkipFont(Walker& w, uint32_t base) { // Font_s 24
    // load_r_font.cpp:19-54; Glyph 24 (engine_sizes.h:87)
    int32_t glyphs = int32_t(w.U32(base + 8));
    if (glyphs < 0 || glyphs > 65536) return w.Fail("font glyph count implausible");
    if (!w.Skip(24) || !w.XString(base)) return false;
    if (!w.PtrAsset(AssetType::Material, base + 12)) return false;
    if (!w.PtrAsset(AssetType::Material, base + 16)) return false;
    if (w.U32(base + 20) == kPtrFollow)
        return w.Skip(24ull * uint32_t(glyphs));
    return true;
}

bool SkipWindowDef(Walker& w, uint32_t base) { // windowDef_t 156, inline
    // load_ui_shared.cpp:210-247: name, group, background material
    return w.XString(base) && w.XString(base + 52) &&
           w.PtrAsset(AssetType::Material, base + 152);
}
bool SkipKeyChain(Walker& w, uint32_t field) { // ItemKeyHandler 12
    // load_ui_shared.cpp:249-279, recursive next chain
    for (int depth = 0; depth < 256; ++depth) {
        if (w.U32(field) != kPtrFollow) return true;
        uint32_t node = w.cur;
        if (!w.Skip(12) || !w.XString(node + 4)) return false;
        field = node + 8;
    }
    return w.Fail("menu key chain too deep");
}
bool SkipStatement(Walker& w, uint32_t base) { // statement 8 inline
    // load_ui_expressions.cpp:125-149; expressionEntry 12
    int32_t n = int32_t(w.U32(base));
    if (n < 0 || n > 65536) return w.Fail("menu statement count implausible");
    if (w.U32(base + 4) != kPtrFollow) return true;
    uint32_t ptrs = w.cur;
    if (!w.Skip(4ull * uint32_t(n))) return false;
    for (int32_t i = 0; i < n; ++i) {
        if (w.U32(ptrs + 4 * i) != kPtrFollow) continue;
        uint32_t entry = w.cur;
        if (!w.Skip(12)) return false;
        // operand string: type!=0, dataType@4==2, string@8 follow
        if (w.U32(entry) != 0 && w.U32(entry + 4) == 2 &&
            w.U32(entry + 8) == kPtrFollow) {
            std::string s;
            if (!w.zone.ReadCString(w.cur, s))
                return w.Fail("menu expression string unreadable");
            if (!w.Skip(s.size() + 1, 0)) return false;
        }
    }
    return true;
}
bool SkipItemDef(Walker& w, uint32_t base) { // itemDef_t 372
    // load_ui_shared.cpp:334-433
    uint32_t type = w.U32(base + 180);
    if (!w.Skip(372)) return false;
    if (!SkipWindowDef(w, base)) return false;
    static const uint16_t kStrings[] = {224, 236, 240, 244, 248, 252,
                                        256, 260, 264, 268, 272};
    for (uint16_t off : kStrings)
        if (!w.XString(base + off)) return false;
    if (!SkipKeyChain(w, base + 276)) return false;
    if (!w.XString(base + 280)) return false; // enableDvar
    if (!w.PtrAsset(AssetType::Sound, base + 288)) return false;
    // typeData union @300 (load_ui_shared.cpp:301-325)
    if (type == 6) { // listBoxDef_s 340
        if (w.U32(base + 300) == kPtrFollow) {
            uint32_t lb = w.cur;
            if (!w.Skip(340) || !w.XString(lb + 288) ||
                !w.PtrAsset(AssetType::Material, lb + 336))
                return false;
        }
    } else if (type == 12) { // multiDef_s 392
        if (w.U32(base + 300) == kPtrFollow) {
            uint32_t md = w.cur;
            if (!w.Skip(392)) return false;
            for (int i = 0; i < 32; ++i)
                if (!w.XString(md + 4 * i)) return false;
            for (int i = 0; i < 32; ++i)
                if (!w.XString(md + 128 + 4 * i)) return false;
        }
    } else if (type == 13) { // enumDvarName string in union slot
        if (!w.XString(base + 300)) return false;
    } else if (type == 0 || type == 4 || type == 9 || type == 10 ||
               type == 11 || type == 14 || type == 16 || type == 17 ||
               type == 18) { // editFieldDef_s 32, no trailing
        if (w.U32(base + 300) == kPtrFollow)
            if (!w.Skip(32)) return false;
    }
    for (int i = 0; i < 8; ++i) // statements @308..364 step 8
        if (!SkipStatement(w, base + 308 + 8 * i)) return false;
    return true;
}
bool SkipMenu(Walker& w, uint32_t base) { // menuDef_t 284
    // load_ui_shared.cpp:479-562
    int32_t items = int32_t(w.U32(base + 164));
    if (items < 0 || items > 4096) return w.Fail("menu item count implausible");
    if (!w.Skip(284)) return false;
    if (!SkipWindowDef(w, base)) return false;
    // Retail order (ui_utils.h menuDef_t + Load_menuDef_t):
    // font@156, onOpen@196/onClose@200/onESC@204, onKey@208,
    // visibleExp@212, allowedBinding@220, soundName@224,
    // rectXExp@264, rectYExp@272, items@280. Old order read
    // statement counts from string pointers (common_mp stop at
    // callvote.menu: 'menu statement count implausible').
    if (!w.XString(base + 156)) return false; // font
    if (!w.XString(base + 196) || !w.XString(base + 200) ||
        !w.XString(base + 204)) return false;
    if (!SkipKeyChain(w, base + 208)) return false;
    if (!SkipStatement(w, base + 212)) return false;
    if (!w.XString(base + 220) || !w.XString(base + 224)) return false;
    if (!SkipStatement(w, base + 264) ||
        !SkipStatement(w, base + 272)) return false;
    if (w.U32(base + 280) == kPtrFollow) {
        uint32_t ptrs = w.cur;
        if (!w.Skip(4ull * uint32_t(items))) return false;
        for (int32_t i = 0; i < items; ++i) {
            if (w.U32(ptrs + 4 * i) != kPtrFollow) continue;
            if (!SkipItemDef(w, w.cur)) return false;
        }
    }
    return true;
}
bool SkipMenuList(Walker& w, uint32_t base) { // MenuList 12
    // load_ui_shared.cpp:620-649
    int32_t menus = int32_t(w.U32(base + 4));
    if (menus < 0 || menus > 4096) return w.Fail("menulist count implausible");
    if (!w.Skip(12) || !w.XString(base)) return false;
    if (w.U32(base + 8) == kPtrFollow) {
        uint32_t ptrs = w.cur;
        if (!w.Skip(4ull * uint32_t(menus))) return false;
        for (int32_t i = 0; i < menus; ++i)
            if (!w.PtrAsset(AssetType::Menu, ptrs + 4 * i)) return false;
    }
    return true;
}
bool SkipMapEnts(Walker& w, uint32_t base) { // MapEnts 12
    // load_map_ents.cpp:9-38: name, then entityString[numEntityChars]
    int32_t chars = int32_t(w.U32(base + 8));
    if (chars < 0 || chars > 64 * 1024 * 1024)
        return w.Fail("mapents size implausible");
    if (!w.Skip(12) || !w.XString(base)) return false;
    if (w.U32(base + 4) == kPtrFollow)
        return w.Skip(uint32_t(chars));
    return true;
}
bool SkipComWorld(Walker& w, uint32_t base) { // ComWorld 16
    // load_com_bsp.cpp:53-84; ComPrimaryLight 68, defName@64
    uint32_t lights = w.U32(base + 8);
    if (lights > 4096) return w.Fail("comworld light count implausible");
    if (!w.Skip(16) || !w.XString(base)) return false;
    if (w.U32(base + 12) == kPtrFollow) {
        uint32_t arr = w.cur;
        if (!w.Skip(68ull * lights)) return false;
        for (uint32_t i = 0; i < lights; ++i)
            if (!w.XString(arr + 68 * i + 64)) return false;
    }
    return true;
}

// ---- map-zone asset types (unlinker_pc cod4 load_*.cpp) ------------
// Plain (non-asset) pointers stream inline data only when follow
// (-1); inserted (-2) is for alias assets only (zone_stream.h:97-106,
// PtrAsset). Arrays stream whole, then per-element trailing data in
// index order. Arrays pushed to XFILE_BLOCK_RUNTIME stream NO bytes
// in the file (zone_stream.cpp Load_Stream: runtime blocks are not
// read from the data), so dynEnt pose/client/coll lists, dpvs vis
// data, lightmap/reflection textures etc. below consume nothing
// even when their pointer is follow.

bool FollowBytes(Walker& w, uint32_t field, uint64_t bytes,
                 uint32_t* at = nullptr) {
    if (at) *at = w.cur;
    if (w.U32(field) != kPtrFollow) return true; // null/alias
    return w.Skip(bytes);
}
bool CountOk(Walker& w, int64_t count, int64_t max, const char* what) {
    if (count < 0 || count > max) return w.Fail(what);
    return true;
}

bool SkipXModelPieces(Walker& w, uint32_t base) { // 12, piece 16
    // load_xmodel.cpp:605-632. Top-level xmodelpieces is an unsaved
    // asset (no stream data, load_assetlist.cpp has no case); this
    // is for DynEntityDef::destroyPieces nested pointers.
    int32_t pieces = int32_t(w.U32(base + 4));
    if (!CountOk(w, pieces, 4096, "xmodelpieces count implausible"))
        return false;
    if (!w.Skip(12) || !w.XString(base)) return false;
    uint32_t arr = 0;
    if (!FollowBytes(w, base + 8, 16ull * uint32_t(pieces), &arr))
        return false;
    if (w.U32(base + 8) == kPtrFollow)
        for (int32_t i = 0; i < pieces; ++i)
            if (!w.PtrAsset(AssetType::XModel, arr + 16 * i))
                return false;
    return true;
}

// cbrush_t trailing (load_cm_local.cpp Load_cbrush_t): sides follow
// streams ONE cbrushside_t (12 + its plane), not numsides of them --
// in retail zones sides alias the clipMap brushsides array.
// baseAdjacentSide follow streams DB_CountBrushEdges bytes
// (core/load_custom.cpp:52-63): axial edgeCount[2][3] @+64 plus
// sides[i].edgeCount, which is only readable when sides streamed.
bool SkipCBrushTrailing(Walker& w, uint32_t brush) {
    uint32_t numsides = w.U32(brush + 28);
    if (numsides > 65536) return w.Fail("cbrush numsides implausible");
    bool sidesStreamed = w.U32(brush + 32) == kPtrFollow;
    uint32_t side = w.cur;
    if (sidesStreamed) {
        if (!w.Skip(12)) return false;
        if (!FollowBytes(w, side, 20)) return false; // plane cplane_s
    }
    if (w.U32(brush + 48) == kPtrFollow) { // baseAdjacentSide
        uint64_t edges = 0;
        for (int i = 0; i < 6; ++i) edges += w.U8(brush + 64 + i);
        if (numsides > 0) {
            if (!sidesStreamed || numsides > 1)
                return w.Fail("cbrush baseAdjacentSide follow but "
                              "sides aliased (edge count unreadable)");
            edges += w.U8(side + 10); // cbrushside_t::edgeCount
        }
        if (!w.Skip(edges)) return false;
    }
    return true;
}

bool SkipDynEntityDefs(Walker& w, uint32_t field, uint32_t count) {
    // DynEntityDef 96 (db_assettypes.h:430): xModel@32 destroyFx@40
    // destroyPieces@44 physPreset@48. load_cm_local.cpp:550-580.
    uint32_t arr = 0;
    if (!FollowBytes(w, field, 96ull * count, &arr)) return false;
    if (w.U32(field) != kPtrFollow) return true;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t e = arr + 96 * i;
        if (!w.PtrAsset(AssetType::XModel, e + 32) ||
            !w.PtrAsset(AssetType::Fx, e + 40) ||
            !w.PtrAsset(AssetType::XModelPieces, e + 44) ||
            !w.PtrAsset(AssetType::PhysPreset, e + 48))
            return false;
    }
    return true;
}

bool SkipClipMap(Walker& w, uint32_t base) { // clipMap_t 284
    // load_cm_local.cpp Load_clipMap_t; offsets cm_clipmap.h:81-145.
    // Order quirks: leafbrushes before leafbrushNodes; dynEnt
    // pose/client/coll lists are runtime-block (no stream bytes).
    int32_t planeCount = int32_t(w.U32(base + 8));
    uint32_t numStatic = w.U32(base + 16), numMat = w.U32(base + 24);
    uint32_t numSides = w.U32(base + 32), numEdges = w.U32(base + 40);
    uint32_t numNodes = w.U32(base + 48), numLeafs = w.U32(base + 56);
    uint32_t lbNodes = w.U32(base + 64), numLeafBrushes = w.U32(base + 72);
    uint32_t numLeafSurfs = w.U32(base + 80), vertCount = w.U32(base + 88);
    int32_t triCount = int32_t(w.U32(base + 96));
    int32_t borderCount = int32_t(w.U32(base + 108));
    int32_t partitionCount = int32_t(w.U32(base + 116));
    int32_t aabbCount = int32_t(w.U32(base + 124));
    uint32_t numSub = w.U32(base + 132);
    uint32_t numBrushes = w.U16(base + 140);
    int32_t numClusters = int32_t(w.U32(base + 148));
    int32_t clusterBytes = int32_t(w.U32(base + 152));
    if (!CountOk(w, planeCount, 1 << 20, "clipmap planeCount implausible") ||
        !CountOk(w, numStatic, 1 << 20, "clipmap staticModel count implausible") ||
        !CountOk(w, numMat, 65536, "clipmap material count implausible") ||
        !CountOk(w, numSides, 1 << 22, "clipmap brushside count implausible") ||
        !CountOk(w, numEdges, 1 << 24, "clipmap brushEdge count implausible") ||
        !CountOk(w, numNodes, 1 << 20, "clipmap node count implausible") ||
        !CountOk(w, numLeafs, 1 << 20, "clipmap leaf count implausible") ||
        !CountOk(w, lbNodes, 1 << 20, "clipmap leafbrushNode count implausible") ||
        !CountOk(w, numLeafBrushes, 1 << 22, "clipmap leafbrush count implausible") ||
        !CountOk(w, numLeafSurfs, 1 << 22, "clipmap leafsurface count implausible") ||
        !CountOk(w, vertCount, 1 << 24, "clipmap vert count implausible") ||
        !CountOk(w, triCount, 1 << 24, "clipmap tri count implausible") ||
        !CountOk(w, borderCount, 1 << 20, "clipmap border count implausible") ||
        !CountOk(w, partitionCount, 1 << 20, "clipmap partition count implausible") ||
        !CountOk(w, aabbCount, 1 << 20, "clipmap aabbTree count implausible") ||
        !CountOk(w, numSub, 65536, "clipmap submodel count implausible") ||
        !CountOk(w, numClusters, 65536, "clipmap cluster count implausible") ||
        !CountOk(w, clusterBytes, 1 << 20, "clipmap clusterBytes implausible"))
        return false;
    if (!w.Skip(284) || !w.XString(base)) return false;
    // planes: cplane_s 20 each, no trailing
    if (!FollowBytes(w, base + 12, 20ull * uint32_t(planeCount)))
        return false;
    // staticModelList: cStaticModel_s 80, xmodel@4 nested asset
    uint32_t arr = 0;
    if (!FollowBytes(w, base + 20, 80ull * numStatic, &arr)) return false;
    if (w.U32(base + 20) == kPtrFollow)
        for (uint32_t i = 0; i < numStatic; ++i)
            if (!w.PtrAsset(AssetType::XModel, arr + 80 * i + 4))
                return false;
    // materials: dmaterial_t 72 (inline char[64] name), no trailing
    if (!FollowBytes(w, base + 28, 72ull * numMat)) return false;
    // brushsides: cbrushside_t 12, plane@0 follow streams cplane 20
    if (!FollowBytes(w, base + 36, 12ull * numSides, &arr)) return false;
    if (w.U32(base + 36) == kPtrFollow)
        for (uint32_t i = 0; i < numSides; ++i)
            if (!FollowBytes(w, arr + 12 * i, 20)) return false;
    if (!FollowBytes(w, base + 44, numEdges)) return false;
    // nodes: cNode_t 8, plane@0 follow streams cplane 20
    if (!FollowBytes(w, base + 52, 8ull * numNodes, &arr)) return false;
    if (w.U32(base + 52) == kPtrFollow)
        for (uint32_t i = 0; i < numNodes; ++i)
            if (!FollowBytes(w, arr + 8 * i, 20)) return false;
    if (!FollowBytes(w, base + 60, 44ull * numLeafs)) return false;
    // leafbrushes BEFORE leafbrushNodes (load order, not struct)
    if (!FollowBytes(w, base + 76, 2ull * numLeafBrushes)) return false;
    // leafbrushNodes: cLeafBrushNode_s 20; leafBrushCount i16@2,
    // leaf.brushes@8 follow streams 2*count when count > 0
    if (!FollowBytes(w, base + 68, 20ull * lbNodes, &arr)) return false;
    if (w.U32(base + 68) == kPtrFollow)
        for (uint32_t i = 0; i < lbNodes; ++i) {
            int32_t lbc = int16_t(w.U16(arr + 20 * i + 2));
            if (lbc > 0 &&
                !FollowBytes(w, arr + 20 * i + 8, 2ull * uint32_t(lbc)))
                return false;
        }
    if (!FollowBytes(w, base + 84, 4ull * numLeafSurfs)) return false;
    if (!FollowBytes(w, base + 92, 12ull * vertCount)) return false;
    if (!FollowBytes(w, base + 100, 6ull * uint32_t(triCount)))
        return false;
    // triEdgeIsWalkable: ((triCount*3 + 31) >> 3) & ~3 bytes
    if (!FollowBytes(w, base + 104,
                     uint64_t(((int64_t(triCount) * 3 + 31) >> 3) & ~3)))
        return false;
    if (!FollowBytes(w, base + 112, 28ull * uint32_t(borderCount)))
        return false;
    // partitions: CollisionPartition 12; borders@8 follow streams
    // ONE CollisionBorder (28), as with cbrush sides above
    if (!FollowBytes(w, base + 120, 12ull * uint32_t(partitionCount),
                     &arr))
        return false;
    if (w.U32(base + 120) == kPtrFollow)
        for (uint32_t i = 0; i < uint32_t(partitionCount); ++i)
            if (!FollowBytes(w, arr + 12 * i + 8, 28)) return false;
    if (!FollowBytes(w, base + 128, 32ull * uint32_t(aabbCount)))
        return false;
    if (!FollowBytes(w, base + 136, 72ull * numSub)) return false;
    // brushes: cbrush_t 80 array, then per-brush trailing
    if (!FollowBytes(w, base + 144, 80ull * numBrushes, &arr))
        return false;
    if (w.U32(base + 144) == kPtrFollow)
        for (uint32_t i = 0; i < numBrushes; ++i)
            if (!SkipCBrushTrailing(w, arr + 80 * i)) return false;
    if (!FollowBytes(w, base + 156,
                     uint64_t(numClusters) * uint64_t(clusterBytes)))
        return false;
    if (!w.PtrAsset(AssetType::MapEnts, base + 164)) return false;
    if (w.U32(base + 168) == kPtrFollow) { // box_brush single cbrush
        uint32_t brush = w.cur;
        if (!w.Skip(80) || !SkipCBrushTrailing(w, brush)) return false;
    }
    // box_model inline cmodel_t: no trailing. dynEntDefList[2]:
    uint32_t dynCount[2] = {w.U16(base + 244), w.U16(base + 246)};
    if (!SkipDynEntityDefs(w, base + 248, dynCount[0]) ||
        !SkipDynEntityDefs(w, base + 252, dynCount[1]))
        return false;
    // dynEntPose/Client/Coll lists: runtime block, no stream bytes
    return true;
}

bool SkipPathNodeTree(Walker& w, uint32_t base, int depth) {
    // pathnode_tree_t 16 (load_pathnode.cpp): axis@0; axis>=0 ->
    // child[2] ptrs @8/@12 follow streams a nested tree each;
    // axis<0 -> s.nodeCount@8, s.nodes@12 follow streams u16s.
    if (depth > 64) return w.Fail("pathnode tree too deep");
    int32_t axis = int32_t(w.U32(base));
    if (!w.Skip(16)) return false;
    if (axis >= 0) {
        for (int i = 0; i < 2; ++i)
            if (w.U32(base + 8 + 4 * i) == kPtrFollow &&
                !SkipPathNodeTree(w, w.cur, depth + 1))
                return false;
        return true;
    }
    int32_t nodes = int32_t(w.U32(base + 8));
    if (!CountOk(w, nodes, 1 << 20, "pathnode tree node count implausible"))
        return false;
    return FollowBytes(w, base + 12, 2ull * uint32_t(nodes));
}

bool SkipGameWorldSp(Walker& w, uint32_t base) { // GameWorldSp 44
    // load_g_bsp.cpp Load_GameWorldSp/Load_PathData; PathData @+4
    // (pathnode.h:126-153). basenodes are runtime-block.
    uint32_t nodeCount = w.U32(base + 4);
    int32_t visBytes = int32_t(w.U32(base + 28));
    int32_t treeCount = int32_t(w.U32(base + 36));
    if (!CountOk(w, nodeCount, 1 << 20, "path node count implausible") ||
        !CountOk(w, visBytes, 1 << 26, "path visBytes implausible") ||
        !CountOk(w, treeCount, 1 << 20, "path tree count implausible"))
        return false;
    if (!w.Skip(44) || !w.XString(base)) return false;
    // nodes: pathnode_t 128; constant.totalLinkCount u16@62,
    // constant.Links@64 follow streams pathlink_s 12 each
    uint32_t arr = 0;
    if (!FollowBytes(w, base + 8, 128ull * nodeCount, &arr))
        return false;
    if (w.U32(base + 8) == kPtrFollow)
        for (uint32_t i = 0; i < nodeCount; ++i)
            if (!FollowBytes(w, arr + 128 * i + 64,
                             12ull * w.U16(arr + 128 * i + 62)))
                return false;
    // basenodes runtime: nothing. chain arrays are nodeCount long
    // (not chainNodeCount), exact load_g_bsp.cpp order/counts.
    if (!FollowBytes(w, base + 20, 2ull * nodeCount) ||
        !FollowBytes(w, base + 24, 2ull * nodeCount) ||
        !FollowBytes(w, base + 32, uint32_t(visBytes)))
        return false;
    if (!FollowBytes(w, base + 40, 16ull * uint32_t(treeCount), &arr))
        return false;
    if (w.U32(base + 40) == kPtrFollow) {
        // array first, then each tree's trailing; SkipPathNodeTree
        // re-reads the struct fields but must not re-skip the 16
        // bytes already streamed in the array.
        for (int32_t i = 0; i < treeCount; ++i) {
            uint32_t tree = arr + 16 * i;
            int32_t axis = int32_t(w.U32(tree));
            if (axis >= 0) {
                for (int c = 0; c < 2; ++c)
                    if (w.U32(tree + 8 + 4 * c) == kPtrFollow &&
                        !SkipPathNodeTree(w, w.cur, 1))
                        return false;
            } else {
                int32_t nodes = int32_t(w.U32(tree + 8));
                if (!CountOk(w, nodes, 1 << 20,
                             "pathnode tree node count implausible") ||
                    !FollowBytes(w, tree + 12, 2ull * uint32_t(nodes)))
                    return false;
            }
        }
    }
    return true;
}

bool SkipGfxCellTrailing(Walker& w, uint32_t cell, int depth);
bool SkipGfxPortalTrailing(Walker& w, uint32_t portal, int depth) {
    // GfxPortal 68: cell@32 follow streams one GfxCell,
    // vertices@36 follow streams vec3[vertexCount u8@40]
    if (depth > 32) return w.Fail("gfx portal/cell nesting too deep");
    if (w.U32(portal + 32) == kPtrFollow) {
        uint32_t cell = w.cur;
        if (!w.Skip(56) || !SkipGfxCellTrailing(w, cell, depth + 1))
            return false;
    }
    return FollowBytes(w, portal + 36, 12ull * w.U8(portal + 40));
}
bool SkipGfxCellTrailing(Walker& w, uint32_t cell, int depth) {
    // GfxCell 56 (db_assettypes.h): aabbTreeCount@24 aabbTree@28
    // portalCount@32 portals@36 cullGroupCount@40 cullGroups@44
    // reflectionProbeCount u8@48 reflectionProbes@52.
    // load_r_bsp.cpp Load_GfxCell, in that order.
    int32_t aabbCount = int32_t(w.U32(cell + 24));
    int32_t portalCount = int32_t(w.U32(cell + 32));
    int32_t cullCount = int32_t(w.U32(cell + 40));
    if (!CountOk(w, aabbCount, 1 << 20, "gfx cell aabb count implausible") ||
        !CountOk(w, portalCount, 65536, "gfx cell portal count implausible") ||
        !CountOk(w, cullCount, 1 << 20, "gfx cell cull count implausible"))
        return false;
    uint32_t arr = 0;
    // GfxAabbTree 44; smodelIndexCount u16@34, smodelIndexes@36
    if (!FollowBytes(w, cell + 28, 44ull * uint32_t(aabbCount), &arr))
        return false;
    if (w.U32(cell + 28) == kPtrFollow)
        for (int32_t i = 0; i < aabbCount; ++i)
            if (!FollowBytes(w, arr + 44 * i + 36,
                             2ull * w.U16(arr + 44 * i + 34)))
                return false;
    if (!FollowBytes(w, cell + 36, 68ull * uint32_t(portalCount), &arr))
        return false;
    if (w.U32(cell + 36) == kPtrFollow)
        for (int32_t i = 0; i < portalCount; ++i)
            if (!SkipGfxPortalTrailing(w, arr + 68 * i, depth))
                return false;
    if (!FollowBytes(w, cell + 44, 4ull * uint32_t(cullCount)) ||
        !FollowBytes(w, cell + 52, w.U8(cell + 48)))
        return false;
    return true;
}

bool SkipGfxWorld(Walker& w, uint32_t base) { // GfxWorld 732
    // load_r_bsp.cpp Load_GfxWorld; offsets db_assettypes.h GfxWorld.
    // Runtime-block arrays (reflection/lightmap textures, cellCaster
    // bits, scene dyn, shadow vis, dpvs vis/lod/surfaceMaterials)
    // stream no bytes and are skipped by omission below.
    int32_t planeCount = int32_t(w.U32(base + 8));
    int32_t nodeCount = int32_t(w.U32(base + 12));
    int32_t indexCount = int32_t(w.U32(base + 16));
    int32_t surfaceCount = int32_t(w.U32(base + 24));
    int32_t skySurfCount = int32_t(w.U32(base + 32));
    uint32_t vertexCount = w.U32(base + 48);
    uint32_t vertexLayerSize = w.U32(base + 60);
    uint32_t primaryLights = w.U32(base + 220);
    int32_t cullGroups = int32_t(w.U32(base + 224));
    uint32_t reflProbes = w.U32(base + 228);
    int32_t cellCount = int32_t(w.U32(base + 240));
    int32_t lightmapCount = int32_t(w.U32(base + 264));
    int32_t modelCount = int32_t(w.U32(base + 336));
    int32_t matMemCount = int32_t(w.U32(base + 372));
    uint32_t smodelCount = w.U32(base + 580);
    uint32_t staticSurfs = w.U32(base + 584);
    uint32_t staticSurfsNoDecal = w.U32(base + 588);
    if (!CountOk(w, planeCount, 1 << 20, "gfxworld plane count implausible") ||
        !CountOk(w, nodeCount, 1 << 20, "gfxworld node count implausible") ||
        !CountOk(w, indexCount, 1 << 26, "gfxworld index count implausible") ||
        !CountOk(w, surfaceCount, 1 << 22, "gfxworld surface count implausible") ||
        !CountOk(w, skySurfCount, 1 << 20, "gfxworld sky surface count implausible") ||
        !CountOk(w, vertexCount, 1 << 24, "gfxworld vertex count implausible") ||
        !CountOk(w, vertexLayerSize, 1 << 28, "gfxworld vertex layer size implausible") ||
        !CountOk(w, primaryLights, 4096, "gfxworld primary light count implausible") ||
        !CountOk(w, cullGroups, 1 << 20, "gfxworld cull group count implausible") ||
        !CountOk(w, reflProbes, 65536, "gfxworld reflection probe count implausible") ||
        !CountOk(w, cellCount, 1 << 20, "gfxworld cell count implausible") ||
        !CountOk(w, lightmapCount, 65536, "gfxworld lightmap count implausible") ||
        !CountOk(w, modelCount, 65536, "gfxworld model count implausible") ||
        !CountOk(w, matMemCount, 1 << 20, "gfxworld materialMemory count implausible") ||
        !CountOk(w, smodelCount, 1 << 20, "gfxworld smodel count implausible") ||
        !CountOk(w, staticSurfs, 1 << 22, "gfxworld static surface count implausible") ||
        !CountOk(w, staticSurfsNoDecal, 1 << 22, "gfxworld static surface count implausible"))
        return false;
    if (!w.Skip(732) || !w.XString(base) || !w.XString(base + 4))
        return false;
    if (!FollowBytes(w, base + 20, 2ull * uint32_t(indexCount)) ||
        !FollowBytes(w, base + 36, 4ull * uint32_t(skySurfCount)))
        return false;
    if (!w.PtrAsset(AssetType::Image, base + 40)) return false; // sky
    // sunParse inline; sunLight follow: GfxLight 64, def@60
    if (w.U32(base + 200) == kPtrFollow) {
        uint32_t light = w.cur;
        if (!w.Skip(64) ||
            !w.PtrAsset(AssetType::LightDef, light + 60))
            return false;
    }
    // reflectionProbes: GfxReflectionProbe 16, reflectionImage@12
    uint32_t arr = 0;
    if (!FollowBytes(w, base + 232, 16ull * reflProbes, &arr))
        return false;
    if (w.U32(base + 232) == kPtrFollow)
        for (uint32_t i = 0; i < reflProbes; ++i)
            if (!w.PtrAsset(AssetType::Image, arr + 16 * i + 12))
                return false;
    // dpvsPlanes @240: planes@244 cplane[planeCount],
    // nodes@248 u16[nodeCount], sceneEntCellBits runtime
    if (!FollowBytes(w, base + 244, 20ull * uint32_t(planeCount)) ||
        !FollowBytes(w, base + 248, 2ull * uint32_t(nodeCount)))
        return false;
    // cells: GfxCell 56 array, then per-cell trailing
    if (!FollowBytes(w, base + 260, 56ull * uint32_t(cellCount), &arr))
        return false;
    if (w.U32(base + 260) == kPtrFollow)
        for (int32_t i = 0; i < cellCount; ++i)
            if (!SkipGfxCellTrailing(w, arr + 56 * i, 0)) return false;
    // lightmaps: GfxLightmapArray 8, primary@0 secondary@4 images
    if (!FollowBytes(w, base + 268, 8ull * uint32_t(lightmapCount),
                     &arr))
        return false;
    if (w.U32(base + 268) == kPtrFollow)
        for (int32_t i = 0; i < lightmapCount; ++i)
            if (!w.PtrAsset(AssetType::Image, arr + 8 * i) ||
                !w.PtrAsset(AssetType::Image, arr + 8 * i + 4))
                return false;
    // lightGrid @272 (56): rowAxis@+20 mins u16@+8 maxs u16@+14
    // rowDataStart@+28 rawRowDataSize@+32 rawRowData@+36
    // entryCount@+40 entries@+44 colorCount@+48 colors@+52
    {
        uint32_t grid = base + 272;
        uint32_t rowAxis = w.U32(grid + 20);
        if (rowAxis > 2) return w.Fail("lightgrid rowAxis implausible");
        int32_t rows = int32_t(w.U16(grid + 14 + 2 * rowAxis)) -
                       int32_t(w.U16(grid + 8 + 2 * rowAxis)) + 1;
        if (!CountOk(w, rows, 65536, "lightgrid row count implausible") ||
            !CountOk(w, w.U32(grid + 32), 1 << 26,
                     "lightgrid rawRowDataSize implausible") ||
            !CountOk(w, w.U32(grid + 40), 1 << 24,
                     "lightgrid entry count implausible") ||
            !CountOk(w, w.U32(grid + 48), 1 << 20,
                     "lightgrid color count implausible"))
            return false;
        if (!FollowBytes(w, grid + 28, 2ull * uint32_t(rows)) ||
            !FollowBytes(w, grid + 36, w.U32(grid + 32)) ||
            !FollowBytes(w, grid + 44, 4ull * w.U32(grid + 40)) ||
            !FollowBytes(w, grid + 52, 168ull * w.U32(grid + 48)))
            return false;
    }
    // models: GfxBrushModel 56, no trailing
    if (!FollowBytes(w, base + 340, 56ull * uint32_t(modelCount)))
        return false;
    // materialMemory: MaterialMemory 8, material@0 nested asset
    if (!FollowBytes(w, base + 376, 8ull * uint32_t(matMemCount), &arr))
        return false;
    if (w.U32(base + 376) == kPtrFollow)
        for (int32_t i = 0; i < matMemCount; ++i)
            if (!w.PtrAsset(AssetType::Material, arr + 8 * i))
                return false;
    // vd.vertices @52: GfxWorldVertex 44 each; vld.data @64 bytes.
    // (Streamed here, after materialMemory -- not in struct order.)
    if (!FollowBytes(w, base + 52, 44ull * vertexCount) ||
        !FollowBytes(w, base + 64, vertexLayerSize))
        return false;
    // sun sunflare_t @380: spriteMaterial@+4 flareMaterial@+8
    if (!w.PtrAsset(AssetType::Material, base + 384) ||
        !w.PtrAsset(AssetType::Material, base + 388))
        return false;
    if (!w.PtrAsset(AssetType::Image, base + 540)) return false;
    // cellCasterBits/sceneDyn/shadow-vis/nonSun: runtime, nothing.
    // shadowGeom: GfxShadowGeometry 12 per primary light;
    // surfaceCount u16@0 sortedSurfIndex@4, smodelCount u16@2
    // smodelIndex@8
    if (!FollowBytes(w, base + 572, 12ull * primaryLights, &arr))
        return false;
    if (w.U32(base + 572) == kPtrFollow)
        for (uint32_t i = 0; i < primaryLights; ++i)
            if (!FollowBytes(w, arr + 12 * i + 4,
                             2ull * w.U16(arr + 12 * i)) ||
                !FollowBytes(w, arr + 12 * i + 8,
                             2ull * w.U16(arr + 12 * i + 2)))
                return false;
    // lightRegion: GfxLightRegion 8 per primary light, hulls@4
    // follow GfxLightRegionHull 80, axisCount@+72 axis@+76 (20 ea)
    if (!FollowBytes(w, base + 576, 8ull * primaryLights, &arr))
        return false;
    if (w.U32(base + 576) == kPtrFollow)
        for (uint32_t i = 0; i < primaryLights; ++i) {
            uint32_t hulls = w.U32(arr + 8 * i);
            if (!CountOk(w, hulls, 65536, "lightregion hull count implausible"))
                return false;
            uint32_t harr = 0;
            if (!FollowBytes(w, arr + 8 * i + 4, 80ull * hulls, &harr))
                return false;
            if (w.U32(arr + 8 * i + 4) == kPtrFollow)
                for (uint32_t h = 0; h < hulls; ++h) {
                    uint32_t axes = w.U32(harr + 80 * h + 72);
                    if (!CountOk(w, axes, 4096,
                                 "lightregion axis count implausible") ||
                        !FollowBytes(w, harr + 80 * h + 76, 20ull * axes))
                        return false;
                }
        }
    // dpvs (GfxWorldDpvsStatic @580): vis/lod runtime; then
    // sortedSurfIndex@+72, smodelInsts@+76 (28), surfaces@+80
    // (GfxSurface 48, material@+16), cullGroups@+84 (32),
    // smodelDrawInsts@+88 (76, model@+56); surfaceMaterials and
    // surfaceCastsSunShadow runtime. dpvsDyn: all runtime.
    if (!FollowBytes(w, base + 652,
                     2ull * (uint64_t(staticSurfsNoDecal) + staticSurfs)) ||
        !FollowBytes(w, base + 656, 28ull * smodelCount))
        return false;
    if (!FollowBytes(w, base + 660, 48ull * uint32_t(surfaceCount),
                     &arr))
        return false;
    if (w.U32(base + 660) == kPtrFollow)
        for (int32_t i = 0; i < surfaceCount; ++i)
            if (!w.PtrAsset(AssetType::Material, arr + 48 * i + 16))
                return false;
    if (!FollowBytes(w, base + 664, 32ull * uint32_t(cullGroups)))
        return false;
    if (!FollowBytes(w, base + 668, 76ull * smodelCount, &arr))
        return false;
    if (w.U32(base + 668) == kPtrFollow)
        for (uint32_t i = 0; i < smodelCount; ++i)
            if (!w.PtrAsset(AssetType::XModel, arr + 76 * i + 56))
                return false;
    return true;
}

bool SkipSimpleInner(Walker& w, AssetType type, uint32_t base) {
    switch (type) {
    case AssetType::PhysPreset: return SkipPhysPreset(w, base);
    case AssetType::XAnim: return SkipXAnim(w, base);
    case AssetType::XModel: return SkipXModel(w, base);
    case AssetType::Material: return SkipMaterial(w, base);
    case AssetType::TechniqueSet: return SkipTechSet(w, base);
    case AssetType::Image: return SkipImage(w, base);
    case AssetType::SoundCurve: // 72 + filename
        return w.Skip(72) && w.XString(base);
    case AssetType::LoadedSound: { // 44 + name + data
        uint32_t dataLen = w.U32(base + 12), dataPtr = w.U32(base + 40);
        if (!w.Skip(44) || !w.XString(base)) return false;
        if (dataPtr == kPtrFollow || dataPtr == kPtrTemp) {
            // MssSound data allocates in temp, but an inserted
            // (-2) data pointer allocates its alias slot in
            // virtual first (load_snd_driver.cpp:44-48), same
            // as image loadDef above.
            if (dataPtr == kPtrTemp) w.InsertVirtualSlot();
            return w.SkipIn(0, dataLen, 0);
        }
        return true;
    }
    case AssetType::LightDef: // 16 + name + attenuation image ptr
        // GfxLightDef: name@0 attenuation.image@4 lmapLookupStart@12.
        return w.Skip(16) && w.XString(base) &&
               w.PtrAsset(AssetType::Image, base + 4);
    case AssetType::Localize: // 8 + value + name
        return w.Skip(8) && w.XString(base) && w.XString(base + 4);
    case AssetType::RawFile: { // 12 + name + buffer len+1
        // RawFile: name@0 len@4 buffer@8.
        uint32_t len = w.U32(base + 4);
        if (len > 64u * 1024 * 1024) return w.Fail("rawfile len implausible");
        if (!w.Skip(12) || !w.XString(base)) return false;
        if (w.U32(base + 8) == kPtrFollow) return w.Skip(uint64_t(len) + 1, 0);
        return true;
    }
    case AssetType::Sound: return SkipSound(w, base);
    case AssetType::Fx: return SkipFx(w, base);
    case AssetType::ImpactFx: return SkipImpactFx(w, base);
    case AssetType::Weapon: return SkipWeapon(w, base);
    case AssetType::Font: return SkipFont(w, base);
    case AssetType::MenuList: return SkipMenuList(w, base);
    case AssetType::Menu: return SkipMenu(w, base);
    case AssetType::MapEnts: return SkipMapEnts(w, base);
    case AssetType::ComWorld: return SkipComWorld(w, base);
    case AssetType::ClipMap: case AssetType::ClipMapPvs:
        return SkipClipMap(w, base);
    case AssetType::GameWorldSp: return SkipGameWorldSp(w, base);
    case AssetType::GfxWorld: return SkipGfxWorld(w, base);
    case AssetType::XModelPieces: return SkipXModelPieces(w, base);
    case AssetType::GameWorldMp: // 4 + name (load_g_bsp.cpp:9-17)
        return w.Skip(4) && w.XString(base);
    case AssetType::StringTable: { // 16 + name + values strings
        // StringTable: name@0 columnCount@4 rowCount@8 values@12.
        uint32_t cols = w.U32(base + 4), rows = w.U32(base + 8);
        if (uint64_t(rows) * cols > 1u << 20) return w.Fail("stringtable size implausible");
        if (!w.Skip(16) || !w.XString(base)) return false;
        if (!w.U32(base + 12)) return true;
        uint32_t ptrs = w.cur;
        if (!w.Skip(4ull * rows * cols)) return false;
        for (uint32_t i = 0; i < rows * cols; ++i)
            if (!w.XString(ptrs + 4 * i)) return false;
        return true;
    }
    default:
        return w.Fail("unmodelled asset type");
    }
}

// One asset-pointer load (Load_XxxPtr): struct allocates in temp,
// nested data in virtual, temp rewinds on return (DB_PopStreamPos
// from temp). PushBlock(0) saves the temp position to rewind to;
// the first Skip() inside is the struct itself (structTemp).
bool SkipSimple(Walker& w, AssetType type, uint32_t base) {
    // Asset-pointer handler: DB_PushStreamPos(TEMP), AllocLoad
    // struct in TEMP, Load_X streams it then pushes VIRTUAL for
    // nested data, pops VIRTUAL, handler pops TEMP (rewind).
    // StringTable Load_X does not push VIRTUAL (nested in TEMP).
    w.PushBlock(0);
    w.structTemp = true;
    w.structVirtual = type != AssetType::StringTable;
    bool okSkip = SkipSimpleInner(w, type, base);
    bool pushedVirtual = !w.structTemp && w.structVirtual;
    w.structTemp = false;
    if (pushedVirtual) w.PopBlock(); // VIRTUAL -> TEMP
    w.PopBlock(); // TEMP rewind, restore caller block
    return okSkip;
}

int NameFieldOffset(AssetType type);
uint32_t HeaderSize(AssetType type);
bool PlausibleAssetName(const std::string& s);

const char* AssetTag(AssetType type) {
    // Retail DB_RegisterAliasSlot tags (unlinker load_*.cpp).
    switch (type) {
    case AssetType::PhysPreset: return "PhysPreset";
    case AssetType::XAnim: return "XAnimParts";
    case AssetType::XModel: return "XModel";
    case AssetType::Material: return "Material";
    case AssetType::TechniqueSet: return "MaterialTechniqueSet";
    case AssetType::Image: return "GfxImage";
    case AssetType::Sound: return "snd_alias_list_t";
    case AssetType::SoundCurve: return "SndCurve";
    case AssetType::LoadedSound: return "LoadedSound";
    case AssetType::ClipMap: case AssetType::ClipMapPvs:
        return "clipMap_t";
    case AssetType::ComWorld: return "ComWorld";
    case AssetType::GameWorldSp: return "GameWorldSp";
    case AssetType::GameWorldMp: return "GameWorldMp";
    case AssetType::MapEnts: return "MapEnts";
    case AssetType::GfxWorld: return "GfxWorld";
    case AssetType::LightDef: return "GfxLightDef";
    case AssetType::Font: return "FontHandle";
    case AssetType::MenuList: return "MenuList";
    case AssetType::Menu: return "menuDef_t";
    case AssetType::Localize: return "LocalizeEntry";
    case AssetType::Weapon: return "WeaponDef";
    case AssetType::Fx: return "FxEffectDef";
    case AssetType::ImpactFx: return "FxImpactTable";
    case AssetType::RawFile: return "RawFile";
    case AssetType::StringTable: return "StringTable";
    case AssetType::XModelPieces: return "XModelPieces";
    default: return "asset";
    }
}
bool Walker::PtrAsset(AssetType type, uint32_t field,
                      uint32_t slotPos) {
    uint32_t v = U32(field);
    if (v == 0) return true;
    if (v != kPtrFollow && v != kPtrTemp)
        return ConvertAlias(v, type, AssetTag(type));
    // Inserted (-2): DB_InsertPointer allocates a fresh virtual
    // slot BEFORE the asset loads, shifting every later virtual
    // allocation by 4 -- account it first. Follow (-1) registers
    // the handle field itself; the caller places it when known
    // (materialHandles / texture-table entry in virtual).
    uint32_t mySlot = slotPos;
    if (v == kPtrTemp) {
        mySlot = InsertVirtualSlot();
    } else if (mySlot == kUnknownSlot) {
        // Follow (-1): the handle field itself is the alias slot.
        // Place it from the allocation containing it when that
        // allocation is in virtual (fx visuals, mark arrays,
        // gfxworld materials, ...); temp fields stay unrecorded.
        mySlot = SlotPosForField(field);
    }
    uint32_t header = cur;
    // Record nested asset (name sits right past the struct) so
    // DecodeMaterialByName etc. can find materials/images that
    // only exist nested inside an xmodel/material.
    std::string name;
    int nameField = NameFieldOffset(type);
    uint32_t headerSize = HeaderSize(type);
    if (headerSize && nameField >= 0 &&
        (U32(header + nameField) == kPtrFollow ||
         U32(header + nameField) == kPtrTemp))
        zone.ReadCString(header + headerSize, name);
    if (!SkipSimple(*this, type, header)) return false;
    ZoneAsset asset;
    asset.name = name;
    asset.type = type;
    asset.headerOffset = header;
    if (mySlot != kUnknownSlot) {
        asset.aliasFixup = BlockAliasFixup(4, mySlot);
        RegisterAlias(mySlot, type, AssetTag(type), header, name,
                      false);
    }
    if (nested && PlausibleAssetName(name)) nested->push_back(asset);
    return true;
}

// Name string offset inside each header struct (first nested string
// in Load order); -1 = name not first / unknown.
int NameFieldOffset(AssetType type) {
    switch (type) {
    case AssetType::XModel: case AssetType::XAnim:
    case AssetType::Material: case AssetType::TechniqueSet:
    case AssetType::PhysPreset: case AssetType::SoundCurve:
    case AssetType::LoadedSound: case AssetType::LightDef:
    case AssetType::RawFile: case AssetType::StringTable:
    case AssetType::Sound: case AssetType::Fx:
    case AssetType::ImpactFx: case AssetType::Weapon:
    case AssetType::Font: case AssetType::MenuList:
    case AssetType::Menu: case AssetType::MapEnts:
    case AssetType::ComWorld: case AssetType::GameWorldMp:
    case AssetType::ClipMap: case AssetType::ClipMapPvs:
    case AssetType::GameWorldSp: case AssetType::GfxWorld:
    case AssetType::XModelPieces:
        return 0;
    case AssetType::Image: return 32;
    case AssetType::Localize: return 4; // value first, name second
    default: return -1;
    }
}
uint32_t HeaderSize(AssetType type) {
    switch (type) {
    case AssetType::XModel: return 220;
    case AssetType::XAnim: return 88;
    case AssetType::Material: return 80;
    case AssetType::TechniqueSet: return 148;
    case AssetType::Image: return 36;
    case AssetType::PhysPreset: return 44;
    case AssetType::SoundCurve: return 72;
    case AssetType::LoadedSound: return 44;
    case AssetType::LightDef: return 16;
    case AssetType::Localize: return 8;
    case AssetType::RawFile: return 12;
    case AssetType::StringTable: return 16;
    case AssetType::Sound: return 12;
    case AssetType::Fx: return 32;
    case AssetType::ImpactFx: return 8;
    case AssetType::Weapon: return 2168;
    case AssetType::Font: return 24;
    case AssetType::MenuList: return 12;
    case AssetType::Menu: return 284;
    case AssetType::MapEnts: return 12;
    case AssetType::ComWorld: return 16;
    case AssetType::GameWorldMp: return 4;
    case AssetType::ClipMap: case AssetType::ClipMapPvs: return 284;
    case AssetType::GameWorldSp: return 44;
    case AssetType::GfxWorld: return 732;
    case AssetType::XModelPieces: return 12;
    default: return 0;
    }
}
bool HasStreamData(AssetType type) {
    // Load_XAssetHeader switch cases; other types (xmodelpieces,
    // ui_map, snddriverglobals, aitype, mptype, character,
    // xmodelalias) stream nothing.
    switch (type) {
    case AssetType::XModelPieces: case AssetType::UiMap:
    case AssetType::SndDriverGlobals: case AssetType::AiType:
    case AssetType::MpType: case AssetType::Character:
    case AssetType::XModelAlias:
        return false;
    default: return true;
    }
}

bool PlausibleAssetName(const std::string& s) {
    if (s.size() < 3 || s.size() > 128) return false;
    for (char c : s) {
        bool okc = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_' || c == '/' ||
                   c == '.' || c == '-' || c == '~';
        if (!okc) return false;
    }
    return true;
}

// Recovery scan when the walk stopped early (unmodelled type ahead
// of the models): find validated xmodel/xanim/material/image
// headers by their inline name string right past the struct.
//
// Validation matters: exact name strings also occur elsewhere in
// the stream -- WeaponDef.szXAnims strings ("viewmodel_m4_mp_brock"
// etc.) are inline in every weapon asset, and a weak header check
// at (stringPos - 220) happily invents an "xmodel" out of the
// preceding WeaponDef bytes. That polluted the viewmodel inventory
// with anim names and shadowed real headers (first match won).
// Candidates must now pass full header-field plausibility (pointer
// fields follow/alias/null per unlinker zone_stream.h:97-106,
// lodInfo/bounds/memUsage consistent) AND a dry-run SkipAssetStream
// of the whole asset; per name the first validated candidate wins,
// unvalidated candidates are dropped.
bool PlausiblePtrField(uint32_t v) {
    if (v == 0 || v == kPtrFollow || v == kPtrTemp) return true;
    uint32_t block = 0, pos = 0;
    return DecodeBlockAlias(v, block, pos);
}
bool ValidXModelHeader(Zone& zone, size_t i) {
    const uint8_t* d = zone.Data();
    auto u32 = [&](size_t o) { return LoadU32(d + o); };
    auto f32 = [&](size_t o) {
        uint32_t b = u32(o); float f; std::memcpy(&f, &b, 4); return f;
    };
    uint32_t bones = d[i + 4], root = d[i + 5], surfs = d[i + 6];
    if (bones < 1 || bones > 128 || root > bones || surfs < 1 ||
        surfs > 64 || d[i + 7] > 2) // lodRampType
        return false;
    // Pointer fields (xmodel.h): boneNames..physGeoms.
    static const uint32_t kPtrs[] = {8, 12, 16, 20, 24, 28, 32, 36,
                                     152, 164, 212, 216};
    for (uint32_t off : kPtrs)
        if (!PlausiblePtrField(u32(i + off))) return false;
    if (!u32(i + 8) || !u32(i + 28) || !u32(i + 32) || !u32(i + 36))
        return false; // boneNames/baseMat/surfs/materialHandles required
    int32_t numColl = int32_t(u32(i + 156));
    if (numColl < 0 || numColl > 256) return false;
    if (numColl > 0 && !u32(i + 152)) return false;
    int16_t numLods = int16_t(d[i + 196] | (d[i + 197] << 8));
    int16_t collLod = int16_t(d[i + 198] | (d[i + 199] << 8));
    if (numLods < 1 || numLods > 4 || collLod < -1 || collLod > 3)
        return false;
    if (d[i + 209] != 0) return false; // bad flag
    uint32_t memUsage = u32(i + 204);
    if (memUsage == 0 || memUsage > 64u * 1024 * 1024) return false;
    float radius = f32(i + 168);
    float mn[3] = {f32(i + 172), f32(i + 176), f32(i + 180)};
    float mx[3] = {f32(i + 184), f32(i + 188), f32(i + 192)};
    if (!std::isfinite(radius) || radius <= 0 || radius > 10000)
        return false;
    float diag2 = 0;
    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(mn[k]) || !std::isfinite(mx[k]) ||
            mn[k] > mx[k] || std::fabs(mn[k]) > 10000 ||
            std::fabs(mx[k]) > 10000)
            return false;
        diag2 += (mx[k] - mn[k]) * (mx[k] - mn[k]);
    }
    float diag = std::sqrt(diag2);
    if (radius < 0.2f * diag || radius > 4.0f * diag + 10.0f)
        return false;
    for (int l = 0; l < numLods; ++l) { // lodInfo[4] @40, 28B each
        size_t lb = i + 40 + 28 * l;
        float dist = f32(lb);
        uint32_t ns = d[lb + 4] | (d[lb + 5] << 8);
        uint32_t first = d[lb + 6] | (d[lb + 7] << 8);
        if (!std::isfinite(dist) || dist < 0 || ns < 1 ||
            first + ns > surfs)
            return false;
    }
    uint32_t end = 0;
    return SkipAssetStream(zone, AssetType::XModel, uint32_t(i), end) &&
           end > i + 220;
}
void ScanForHeaders(Zone& zone, std::vector<ZoneAsset>& assets) {
    auto have = [&](AssetType t, const std::string& n) {
        for (auto& a : assets)
            if (a.type == t && a.name == n && a.headerOffset) return true;
        return false;
    };
    auto add = [&](AssetType t, const std::string& n, uint32_t off) {
        if (have(t, n)) return;
        for (auto& a : assets) { // fill an unnamed entry of this type
            if (a.type == t && a.name.empty()) {
                a.name = n; a.headerOffset = off; return;
            }
        }
        assets.push_back({n, t, off});
    };
    const uint8_t* d = zone.Data();
    size_t size = zone.Size();
    auto u32 = [&](size_t o) { return LoadU32(d + o); };
    for (size_t i = 60; i + 240 < size; ++i) {
        if (u32(i) != kPtrFollow) continue;
        // XModel: name at +220, fully validated (see above).
        {
            std::string name;
            if (zone.ReadCString(uint32_t(i + 220), name) &&
                PlausibleAssetName(name) && !have(AssetType::XModel, name) &&
                ValidXModelHeader(zone, i))
                add(AssetType::XModel, name, uint32_t(i));
        }
        // XAnim: name at +88 + dry-run skip.
        if (i + 96 < size) {
            std::string name;
            uint32_t frames = d[i + 14] | (d[i + 15] << 8);
            uint32_t boneTotal = d[i + 27];
            float rate; uint32_t fb = u32(i + 40);
            std::memcpy(&rate, &fb, 4);
            uint32_t end = 0;
            if (frames > 0 && boneTotal >= 1 && boneTotal <= 128 &&
                std::isfinite(rate) && rate > 0 && rate <= 240 &&
                zone.ReadCString(uint32_t(i + 88), name) &&
                PlausibleAssetName(name) &&
                name.find('_') != std::string::npos &&
                !have(AssetType::XAnim, name) &&
                SkipAssetStream(zone, AssetType::XAnim, uint32_t(i), end))
                add(AssetType::XAnim, name, uint32_t(i));
        }
        // Material: name at +80, counts at +58..60 + dry-run skip.
        if (i + 88 < size && d[i + 58] <= 32 && d[i + 59] <= 32 &&
            d[i + 60] <= 32 && d[i + 58] > 0) {
            std::string name;
            uint32_t end = 0;
            if (zone.ReadCString(uint32_t(i + 80), name) &&
                PlausibleAssetName(name) &&
                !have(AssetType::Material, name) &&
                SkipAssetStream(zone, AssetType::Material, uint32_t(i), end))
                add(AssetType::Material, name, uint32_t(i));
        }
    }
    // LoadedSound: name at +44, MssSound format@4 data_len@12
    // rate@16 bits@20 channels@24 data@40 (follow).
    for (size_t i = 60; i + 60 < size; ++i) {
        if (u32(i) != kPtrFollow) continue;
        uint32_t format = u32(i + 4), dataLen = u32(i + 12);
        uint32_t rate = u32(i + 16), bits = u32(i + 20);
        uint32_t channels = u32(i + 24), dataPtr = u32(i + 40);
        std::string name;
        if ((format == 1 || format == 17) && dataLen > 0 &&
            dataLen <= 64u * 1024 * 1024 && rate >= 4000 &&
            rate <= 192000 && (bits == 4 || bits == 8 || bits == 16) &&
            channels >= 1 && channels <= 2 &&
            (dataPtr == kPtrFollow || dataPtr == kPtrTemp) &&
            zone.ReadCString(uint32_t(i + 44), name) &&
            PlausibleAssetName(name) &&
            name.find('_') != std::string::npos)
            add(AssetType::LoadedSound, name, uint32_t(i));
    }
    // GfxImage: name ptr at +32, name string at +36.
    for (size_t i = 60; i + 44 < size; ++i) {
        if (u32(i + 32) != kPtrFollow) continue;
        uint32_t mapType = u32(i);
        uint32_t width = d[i + 24] | (d[i + 25] << 8);
        uint32_t height = d[i + 26] | (d[i + 27] << 8);
        std::string name;
        if (mapType <= 5 && width > 0 && width <= 8192 && height > 0 &&
            height <= 8192 &&
            zone.ReadCString(uint32_t(i + 36), name) &&
            PlausibleAssetName(name))
            add(AssetType::Image, name, uint32_t(i));
    }
}

} // namespace

bool SkipAssetStream(const Zone& zone, AssetType type, uint32_t offset,
                     uint32_t& endOffset) {
    Walker w{zone, offset, true}; // TEMP, stream-only
    if (!SkipSimple(w, type, offset)) return false;
    endOffset = w.cur;
    return true;
}

bool Zone::Open(const platform::FileData& file, const InflateFn& inflate,
                std::string& error) {
    error.clear();
    m_image.clear(); m_assets.clear(); m_scriptStrings.clear();
    m_aliasSlots.clear(); m_aliasTargets.clear();
    for (int i = 0; i < kBlockCount; ++i) m_blockPos[i] = 0;
    m_tempPeak = 0; m_streamEnd = 0; m_blocksExact = false;
    m_aliasResolved = 0; m_aliasUnresolved = 0; m_walkDiag.clear();
    m_header = XFileHeader{}; m_signed = false; m_walked = 0;
    m_assetCount = 0;
    m_walkStop.clear();
    if (file.bytes.size() < 8) { error = "fastfile too small"; return false; }
    if (std::memcmp(file.bytes.data(), kMagicSigned, 8) == 0) {
        m_signed = true;
        error = "signed fastfile (IWffs100) not supported; use unsigned/mod zone";
        return false;
    }
    if (std::memcmp(file.bytes.data(), kMagicUnsigned, 8) != 0) {
        error = "bad fastfile magic (expected IWffu100)";
        return false;
    }
    if (!inflate) { error = "no inflate function provided"; return false; }
    if (file.bytes.size() < 12) { error = "fastfile too small"; return false; }
    if (!inflate(file.bytes.data() + 12, file.bytes.size() - 12,
                 kMaxInflatedZone, m_image, error)) {
        if (error.empty()) error = "zlib inflate failed";
        m_image.clear();
        return false;
    }
    if (m_image.size() < sizeof(XFileHeader) + sizeof(XAssetListHeader)) {
        error = "inflated zone smaller than headers";
        m_image.clear();
        return false;
    }
    const uint8_t* p = m_image.data();
    m_header.size = LoadU32(p);
    m_header.externalSize = LoadU32(p + 4);
    for (int i = 0; i < kBlockCount; ++i)
        m_header.blockSize[i] = LoadU32(p + 8 + 4 * i);

    XAssetListHeader list;
    const uint8_t* lp = p + sizeof(XFileHeader); // 44
    list.stringCount = LoadU32(lp);
    list.stringsPtr = LoadU32(lp + 4);
    list.assetCount = LoadU32(lp + 8);
    list.assetsPtr = LoadU32(lp + 12);
    if (list.assetCount > 100000 || list.stringCount > 65536) {
        error = "implausible asset/string count in zone header";
        m_image.clear();
        return false;
    }

    // Exact DB_ReadZone / Load_XAssetList simulation:
    // AllocLoad_XAssetList in TEMP (align 3, stream 16), push
    // VIRTUAL, push TEMP, script strings in VIRTUAL, pop TEMP
    // (rewind), XAsset array in VIRTUAL, per-asset pointer
    // handler (follow slot = array entry +4, inserted = fresh
    // VIRTUAL slot, alias = type-checked slot lookup), pop
    // VIRTUAL, queued runtime bytes, CheckEnd.
    Walker w{*this, uint32_t(sizeof(XFileHeader)), true};
    w.aliasSlots = &m_aliasSlots;
    w.aliasTargets = &m_aliasTargets;
    w.AllocHere(3);
    if (!w.StreamBytes(sizeof(XAssetListHeader))) {
        error = "asset list out of bounds"; m_image.clear();
        return false;
    }
    w.PushBlock(4); // VIRTUAL
    w.PushBlock(0); // TEMP (script-string list scope)
    if (list.stringCount > 0 && list.stringsPtr == kPtrFollow) {
        w.PushBlock(4);
        uint32_t ptrs = w.cur;
        if (!w.Skip(4ull * list.stringCount)) {
            error = "script string table out of bounds";
            m_image.clear(); return false;
        }
        m_scriptStrings.reserve(list.stringCount);
        for (uint32_t i = 0; i < list.stringCount; ++i) {
            std::string str;
            if (!w.XString(ptrs + 4 * i, &str)) break;
            m_scriptStrings.push_back(str);
        }
        w.PopBlock(); // VIRTUAL -> TEMP
        if (!w.ok) {
            error = "script strings out of bounds";
            m_image.clear(); return false;
        }
    }
    w.PopBlock(); // TEMP rewind -> VIRTUAL
    uint32_t assetsOffset = w.cur;
    uint32_t assetsBlockPos = Walker::kUnknownSlot;
    if (list.assetCount > 0 && list.assetsPtr == kPtrFollow) {
        if (!w.Skip(8ull * list.assetCount)) {
            error = "asset array out of bounds";
            m_image.clear(); return false;
        }
        assetsBlockPos = w.lastAllocPos;
    }
    m_assetCount = list.assetCount;
    m_assets.reserve(list.assetCount);
    for (uint32_t i = 0; i < list.assetCount; ++i) {
        ZoneAsset asset;
        asset.type = AssetType(LoadU32(p + assetsOffset + 8 * i));
        m_assets.push_back(std::move(asset));
    }
    std::vector<ZoneAsset> nested;
    w.nested = &nested;
    for (uint32_t i = 0; i < list.assetCount; ++i) {
        uint32_t headerPtr = LoadU32(p + assetsOffset + 8 * i + 4);
        ZoneAsset& asset = m_assets[i];
        if (!HasStreamData(asset.type) || headerPtr == 0) {
            ++m_walked; continue;
        }
        if (headerPtr != kPtrFollow && headerPtr != kPtrTemp) {
            if (!w.ConvertAlias(headerPtr, asset.type,
                                AssetTag(asset.type))) {
                m_walkStop = "asset " + std::to_string(i) + "/" +
                    std::to_string(list.assetCount) + " type " +
                    AssetTypeName(asset.type) + " alias reason '" +
                    w.fail + "' stoppedAt " + std::to_string(w.cur);
                break;
            }
            if (const ZoneAsset* rec =
                    ResolveAlias(headerPtr, asset.type)) {
                asset.name = rec->name;
                asset.headerOffset = rec->headerOffset;
                asset.aliasFixup = headerPtr;
            }
            ++m_walked; continue;
        }
        uint32_t mySlot = assetsBlockPos + 8 * i + 4;
        if (headerPtr == kPtrTemp) mySlot = w.InsertVirtualSlot();
        asset.aliasFixup = BlockAliasFixup(4, mySlot);
        asset.headerOffset = w.cur;
        uint32_t headerSize = HeaderSize(asset.type);
        int nameField = NameFieldOffset(asset.type);
        if (headerSize && nameField >= 0 &&
            w.U32(w.cur + nameField) == kPtrFollow) {
            if (asset.type == AssetType::Localize) {
                std::string value;
                if (ReadCString(w.cur + headerSize, value))
                    ReadCString(w.cur + headerSize +
                                    uint32_t(value.size()) + 1,
                                asset.name);
            } else {
                ReadCString(w.cur + headerSize, asset.name);
            }
        }
        if (!SkipSimple(w, asset.type, w.cur)) {
            m_walkStop = "asset " + std::to_string(i) + "/" +
                std::to_string(list.assetCount) + " type " +
                AssetTypeName(asset.type) + " (" +
                std::to_string(uint32_t(asset.type)) + ") at stream " +
                std::to_string(asset.headerOffset) + " name '" +
                asset.name + "' reason '" + w.fail +
                "' stoppedAt " + std::to_string(w.cur);
            break;
        }
        w.RegisterAlias(mySlot, asset.type, AssetTag(asset.type),
                        asset.headerOffset, asset.name, true);
        ++m_walked;
    }
    w.PopBlock(); // VIRTUAL -> TEMP
    // Queued runtime arrays (blocks 2/3) read after the walk.
    uint64_t runtimeBytes = w.runtimeQueued[2] + w.runtimeQueued[3];
    m_streamEnd = w.cur + uint32_t(runtimeBytes);
    m_tempPeak = w.tempPeak;
    w.blockPos[0] = w.tempPeak; // CheckEnd
    m_aliasResolved = w.aliasResolved;
    m_aliasUnresolved = w.aliasUnresolved;
    {
        bool exact = EnumerationComplete() &&
                     m_streamEnd == m_image.size();
        std::string diag = "blocks";
        const char* names[kBlockCount] = {
            "temp", "runtime", "largeRuntime", "physicalRuntime",
            "virtual", "large", "physical", "vertex", "index"};
        for (int i = 0; i < kBlockCount; ++i) {
            if (w.blockPos[i] != m_header.blockSize[i])
                exact = false;
            char buf[96];
            std::snprintf(buf, sizeof(buf), " %s %u/%u", names[i],
                          w.blockPos[i], m_header.blockSize[i]);
            diag += buf;
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf),
            " tempPeak %u stream %u/%zu walked %zu/%zu aliases "
            "%zu resolved %zu unresolved %zu exact %d",
            m_tempPeak, m_streamEnd, m_image.size(), m_walked,
            m_assetCount, m_aliasTargets.size(), m_aliasResolved,
            m_aliasUnresolved, exact ? 1 : 0);
        diag += buf;
        if (!w.firstDivergence.empty())
            diag += " firstDivergence '" + w.firstDivergence + "'";
        if (!m_walkStop.empty())
            diag += " stop '" + m_walkStop + "'";
        m_walkDiag = diag;
        m_blocksExact = exact;
    }
    for (int i = 0; i < kBlockCount; ++i) m_blockPos[i] = w.blockPos[i];
    // Append nested assets the walk recorded (dedup by type+name;
    // top-level entries win). EnumerationComplete/WalkedAssets still
    // describe the top-level list only.
    for (auto& a : nested) {
        bool have = false;
        for (auto& e : m_assets)
            if (e.type == a.type && e.name == a.name) { have = true; break; }
        if (!have) m_assets.push_back(std::move(a));
    }
    if (!EnumerationComplete()) ScanForHeaders(*this, m_assets);
    return true;
}

namespace {
struct ZoneCache {
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<const Zone>> zones;
    std::map<std::string, std::string> failures;
};
ZoneCache& Cache() { static ZoneCache c; return c; }
} // namespace

std::shared_ptr<const Zone> OpenZoneCached(const std::string& path,
                                           std::string& error) {
    std::error_code ec;
    std::filesystem::path canon =
        std::filesystem::weakly_canonical(
            std::filesystem::absolute(path, ec), ec);
    std::string key = canon.string();
    ZoneCache& cache = Cache();
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        auto it = cache.zones.find(key);
        if (it != cache.zones.end()) return it->second;
        auto fit = cache.failures.find(key);
        if (fit != cache.failures.end()) { error = fit->second; return nullptr; }
    }
    std::shared_ptr<const Zone> result;
    std::string fail;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        fail = "cannot open fastfile '" + path + "'";
    } else {
        std::streamoff size = in.tellg();
        if (size <= 0 || size > 512 * 1024 * 1024) {
            fail = "fastfile '" + path + "' has implausible size";
        } else {
            platform::FileData file;
            file.bytes.resize(size_t(size));
            in.seekg(0);
            in.read(reinterpret_cast<char*>(file.bytes.data()), size);
            auto zone = std::make_shared<Zone>();
            if (in && zone->Open(file, DefaultInflate(), fail))
                result = std::move(zone);
            else if (fail.empty())
                fail = "cannot read fastfile '" + path + "'";
        }
    }
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (result) cache.zones[key] = result;
    else cache.failures[key] = fail;
    error = fail;
    return result;
}
size_t CachedZoneCount() {
    ZoneCache& cache = Cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    return cache.zones.size();
}

InflateFn DefaultInflate() {
#ifdef NE_HAVE_ZLIB
    return [](const uint8_t* data, size_t size, size_t maxOut,
              std::vector<uint8_t>& out, std::string& error) -> bool {
        z_stream zs{};
        zs.next_in = const_cast<Bytef*>(data);
        zs.avail_in = uInt(size);
        if (inflateInit(&zs) != Z_OK) {
            error = "inflateInit failed";
            return false;
        }
        uint8_t chunk[65536];
        int rc;
        do {
            zs.next_out = chunk;
            zs.avail_out = sizeof(chunk);
            rc = inflate(&zs, Z_NO_FLUSH);
            if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
                error = "corrupt zlib stream in fastfile";
                inflateEnd(&zs);
                return false;
            }
            size_t produced = sizeof(chunk) - zs.avail_out;
            if (out.size() + produced > maxOut) {
                error = "inflated zone exceeds size cap";
                inflateEnd(&zs);
                return false;
            }
            out.insert(out.end(), chunk, chunk + produced);
            if (rc == Z_BUF_ERROR && produced == 0) {
                error = "truncated zlib stream in fastfile";
                inflateEnd(&zs);
                return false;
            }
        } while (rc != Z_STREAM_END);
        inflateEnd(&zs);
        return true;
    };
#else
    // No zlib at build time (Windows MinGW): use the self-contained
    // inflater above so .ff zones still open.
    return BuiltinInflate();
#endif
}

} // namespace ne::assets::ff
