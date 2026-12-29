// cooker_main.cpp - ne_cooker CLI: asset pipeline front-end.
//
//   ne_cooker cook -o game.nepack [options] <inputs...>
//       inputs are files or directories (recursive). Options:
//         --bc7 | --bc1        texture compression (default bc7)
//         --no-compress        keep textures uncompressed
//         --no-mips            no mip chain generation
//         --units <f>          .map units->metres (default 0.0254)
//         --obj-yup            OBJ files are Y-up
//         --terrain-seed <n> --terrain-size <m> --terrain-res <n>
//         --biome temperate|snow|desert
//         --no-raw             unknown files are an error
//   ne_cooker list <pack.nepack>
//   ne_cooker verify <pack.nepack>
//   ne_cooker info <pack.nepack> [entry]
//   ne_cooker extract <pack.nepack> <entry> <out-file>
//
// Exit codes: 0 ok, 1 cook/verify failure, 2 usage.
#include <assets/cooker.h>
#include <assets/pack.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace ne::assets;

int Usage() {
    std::fprintf(stderr,
        "usage:\n"
        "  ne_cooker cook -o <out.nepack> [--bc7|--bc1|--no-compress]\n"
        "            [--no-mips] [--units f] [--obj-yup] [--no-raw]\n"
        "            [--terrain-seed n] [--terrain-size m]\n"
        "            [--terrain-res n] [--biome name] <inputs...>\n"
        "  ne_cooker list <pack.nepack>\n"
        "  ne_cooker verify <pack.nepack>\n"
        "  ne_cooker info <pack.nepack> [entry]\n"
        "  ne_cooker extract <pack.nepack> <entry> <out-file>\n");
    return 2;
}

int Cook(int argc, char** argv) {
    CookOptions options;
    std::string output;
    std::vector<std::string> inputs;
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "cooker: %s needs a value\n", what);
                return {};
            }
            return argv[++i];
        };
        if (arg == "-o" || arg == "--out") output = next("-o");
        else if (arg == "--bc7") options.textureFormat = PixelFormat::BC7;
        else if (arg == "--bc1") options.textureFormat = PixelFormat::BC1;
        else if (arg == "--no-compress") options.compressTextures = false;
        else if (arg == "--no-mips") options.generateMips = false;
        else if (arg == "--no-raw") options.includeRawFallback = false;
        else if (arg == "--obj-yup") options.objYUp = true;
        else if (arg == "--units")
            options.mapUnitsToMeters = std::atof(next("--units").c_str());
        else if (arg == "--terrain-seed")
            options.terrain.seed =
                uint32_t(std::strtoul(next("--terrain-seed").c_str(),
                                      nullptr, 0));
        else if (arg == "--terrain-size")
            options.terrain.sizeMeters =
                std::atof(next("--terrain-size").c_str());
        else if (arg == "--terrain-res")
            options.terrain.resolution =
                std::atoi(next("--terrain-res").c_str());
        else if (arg == "--biome") {
            options.terrain.biome = ne::game::ParseBiome(
                next("--biome"), options.terrain.biome);
            options.terrain.palette =
                ne::game::PaletteForBiome(options.terrain.biome);
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "cooker: unknown option %s\n", arg.c_str());
            return Usage();
        } else {
            inputs.push_back(arg);
        }
    }
    if (output.empty() || inputs.empty()) return Usage();

    PackBuilder pack;
    CookReport report;
    std::string error;
    for (const std::string& input : inputs) {
        std::error_code ec;
        bool ok = std::filesystem::is_directory(input, ec)
                      ? CookDirectory(input, options, pack, report, error)
                      : CookFile(input, options, pack, report, error);
        if (!ok) {
            for (const std::string& line : report.log)
                std::printf("%s\n", line.c_str());
            std::fprintf(stderr, "cooker: %s\n", error.c_str());
            return 1;
        }
    }
    for (const std::string& line : report.log)
        std::printf("%s\n", line.c_str());
    for (const std::string& warning : report.warnings)
        std::fprintf(stderr, "warning: %s\n", warning.c_str());
    if (!pack.Save(output, error)) {
        std::fprintf(stderr, "cooker: %s\n", error.c_str());
        return 1;
    }
    std::error_code ec;
    uint64_t packBytes = std::filesystem::file_size(output, ec);
    std::printf("cooked %d files -> %zu entries, %llu B in, %llu B pack "
                "(%.1f%%) -> %s\n",
                report.filesCooked, pack.Count(),
                (unsigned long long)report.bytesIn,
                (unsigned long long)packBytes,
                report.bytesIn
                    ? 100.0 * double(packBytes) / double(report.bytesIn)
                    : 0.0,
                output.c_str());
    return 0;
}

bool OpenPack(const char* path, Pack& pack) {
    std::string error;
    if (!pack.OpenFile(path, error)) {
        std::fprintf(stderr, "cooker: %s\n", error.c_str());
        return false;
    }
    return true;
}

int List(const char* path) {
    Pack pack;
    if (!OpenPack(path, pack)) return 1;
    for (const PackEntryInfo& e : pack.Entries())
        std::printf("  %-8s %-48s %8u B  crc %08x\n",
                    PackEntryTypeName(e.type), e.name.c_str(), e.size,
                    e.crc);
    std::printf("%zu entries, %zu B\n", pack.Entries().size(),
                pack.TotalBytes());
    return 0;
}

int Verify(const char* path) {
    Pack pack;
    if (!OpenPack(path, pack)) return 1;
    std::string error;
    int checked = pack.VerifyAll(error);
    if (checked < 0) {
        std::fprintf(stderr, "cooker: verify failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("ok: %d entries, all CRCs match\n", checked);
    return 0;
}

int Info(int argc, char** argv) {
    Pack pack;
    if (!OpenPack(argv[2], pack)) return 1;
    std::string error;
    for (const PackEntryInfo& e : pack.Entries()) {
        if (argc > 3 && e.name != argv[3]) continue;
        std::printf("%s (%s, %u B)\n", e.name.c_str(),
                    PackEntryTypeName(e.type), e.size);
        const uint8_t* data = pack.Get(e, error);
        if (!data) {
            std::fprintf(stderr, "cooker: %s\n", error.c_str());
            return 1;
        }
        switch (e.type) {
        case PackEntryType::Map: {
            auto map = DeserializeMap(data, e.size, error);
            if (map)
                std::printf("  %zu verts %zu tris %zu brushes %zu spawns "
                            "%zu lights %zu surfaces\n",
                            map->vertices.size(), map->indices.size() / 3,
                            map->collision.size(), map->spawns.size(),
                            map->lights.size(), map->surfaces.size());
            break;
        }
        case PackEntryType::Terrain: {
            TerrainCookData terrain;
            if (DeserializeTerrain(data, e.size, terrain, error))
                std::printf("  seed %u %.0fm res %u water %.1f biome %d\n",
                            terrain.seed, terrain.sizeMeters,
                            terrain.resolution, terrain.waterLevel,
                            terrain.biome);
            break;
        }
        case PackEntryType::Model: {
            auto model = DeserializeModel(data, e.size, error);
            if (model)
                std::printf("  %zu verts %zu tris %zu bones %zu lods\n",
                            model->vertices.size(),
                            model->indices.size() / 3, model->bones.size(),
                            model->lods.size());
            break;
        }
        case PackEntryType::Anim: {
            auto anim = DeserializeAnim(data, e.size, error);
            if (anim)
                std::printf("  %u frames %.0f fps %zu tracks\n",
                            anim->frameCount, anim->frameRate,
                            anim->tracks.size());
            break;
        }
        case PackEntryType::Texture: {
            auto tex = DeserializeTexture(data, e.size, error);
            if (tex)
                std::printf("  %ux%u format %d mips %u srgb %d\n",
                            tex->width, tex->height, int(tex->format),
                            tex->MipCount(), tex->srgb ? 1 : 0);
            break;
        }
        case PackEntryType::Material: {
            MaterialCookData material;
            if (DeserializeMaterial(data, e.size, material, error)) {
                std::printf("  technique %s, %zu slots\n",
                            material.def.techniqueSet.c_str(),
                            material.slots.size());
                for (const auto& slot : material.slots)
                    std::printf("    %s -> %s\n", slot.slotName.c_str(),
                                slot.textureEntry.c_str());
            }
            break;
        }
        case PackEntryType::Raw:
            break;
        }
        if (!error.empty()) {
            std::fprintf(stderr, "cooker: %s: %s\n", e.name.c_str(),
                         error.c_str());
            return 1;
        }
    }
    return 0;
}

int Extract(const char* path, const char* entry, const char* outPath) {
    Pack pack;
    if (!OpenPack(path, pack)) return 1;
    std::string error;
    size_t size = 0;
    const uint8_t* data = pack.Get(entry, size, error);
    if (!data) {
        std::fprintf(stderr, "cooker: %s\n", error.c_str());
        return 1;
    }
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "cooker: cannot write %s\n", outPath);
        return 1;
    }
    out.write(reinterpret_cast<const char*>(data),
              std::streamsize(size));
    std::printf("extracted %s (%zu B) -> %s\n", entry, size, outPath);
    return out ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return Usage();
    std::string cmd = argv[1];
    if (cmd == "cook") return Cook(argc, argv);
    if (cmd == "list" && argc == 3) return List(argv[2]);
    if (cmd == "verify" && argc == 3) return Verify(argv[2]);
    if (cmd == "info" && (argc == 3 || argc == 4)) return Info(argc, argv);
    if (cmd == "extract" && argc == 5)
        return Extract(argv[2], argv[3], argv[4]);
    return Usage();
}
