// cooker.cpp - see cooker.h.
#include "cooker.h"

#include "fastfile.h"
#include "material_decode.h"
#include "obj_import.h"
#include "xmodel_decode.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace ne::assets {
namespace {

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(uint8_t(c)));
    return s;
}
std::string ExtensionOf(const std::string& name) {
    size_t dot = name.find_last_of('.');
    size_t slash = name.find_last_of("/\\");
    if (dot == std::string::npos ||
        (slash != std::string::npos && dot < slash))
        return {};
    return Lower(name.substr(dot));
}
std::string StemOf(const std::string& name) {
    size_t slash = name.find_last_of("/\\");
    std::string base =
        slash == std::string::npos ? name : name.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    return dot == std::string::npos ? base : base.substr(0, dot);
}
std::string DirPrefixOf(const std::string& name) {
    // "maps/mp_lobby.map" -> "maps/mp_lobby" (entry name keeps path)
    size_t dot = name.find_last_of('.');
    size_t slash = name.find_last_of("/\\");
    if (dot == std::string::npos ||
        (slash != std::string::npos && dot < slash))
        return name;
    return name.substr(0, dot);
}

void LogEntry(CookReport& report, PackEntryType type,
              const std::string& name, size_t bytes,
              const std::string& note = {}) {
    char buf[512];
    std::snprintf(buf, sizeof(buf), "  %-8s %-48s %8zu B%s%s",
                  PackEntryTypeName(type), name.c_str(), bytes,
                  note.empty() ? "" : "  ", note.c_str());
    report.log.push_back(buf);
    ++report.entriesAdded;
}

TerrainCookData ToCookData(const std::string& name,
                           const game::Terrain& terrain) {
    TerrainCookData data;
    data.name = name;
    data.seed = terrain.params().seed;
    data.sizeMeters = terrain.sizeMeters();
    data.resolution = uint32_t(terrain.resolution());
    data.waterLevel = terrain.waterLevel();
    data.maxHeight = terrain.params().maxHeight;
    data.biome = uint8_t(terrain.params().biome);
    data.heights = terrain.heights();
    return data;
}

bool CookTextureData(std::shared_ptr<TextureData> tex,
                     const std::string& entryName,
                     const CookOptions& options, PackBuilder& pack,
                     CookReport& report, std::string& error) {
    if (!tex) { error = "null texture"; return false; }
    tex->name = entryName;
    std::string note;
    if (options.compressTextures &&
        (tex->format == PixelFormat::RGBA8 ||
         tex->format == PixelFormat::BGRA8)) {
        std::string err;
        RgbaImage rgba = TextureToRgba(*tex, err);
        if (!rgba.Valid()) { error = err; return false; }
        auto compressed = CompressRgba(rgba, options.textureFormat,
                                       options.generateMips,
                                       options.srgbTextures, entryName,
                                       err);
        if (!compressed) { error = err; return false; }
        double psnr = 0;
        RgbaImage round = DecompressTexture(*compressed, 0, err);
        if (round.Valid()) psnr = ImagePsnr(rgba, round, true);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%ux%u %s PSNR %.1f dB",
                      tex->width, tex->height,
                      options.textureFormat == PixelFormat::BC7 ? "BC7"
                                                                : "BC1",
                      psnr);
        note = buf;
        tex = compressed;
    } else {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%ux%u format %d mips %u",
                      tex->width, tex->height, int(tex->format),
                      tex->MipCount());
        note = buf;
    }
    std::vector<uint8_t> payload = SerializeTexture(*tex);
    LogEntry(report, PackEntryType::Texture, entryName, payload.size(),
             note);
    pack.Add(entryName, PackEntryType::Texture, std::move(payload));
    return true;
}

bool CookFastFile(const std::string& name,
                  const std::vector<uint8_t>& bytes,
                  const CookOptions& options, PackBuilder& pack,
                  CookReport& report, std::string& error) {
    platform::FileData file;
    file.bytes = bytes;
    ff::Zone zone;
    if (!zone.Open(file, ff::DefaultInflate(), error)) {
        error = name + ": " + error;
        return false;
    }
    std::string stem = DirPrefixOf(name);
    std::ostringstream manifest;
    manifest << "# fastfile manifest: " << name << "\n"
             << "# assets: " << zone.Assets().size()
             << "  walked:";
    manifest << " walked=" << zone.WalkedAssets() << '/' << zone.Assets().size();
    manifest << "\n";
    for (const ff::ZoneAsset& asset : zone.Assets())
        manifest << ff::AssetTypeName(asset.type) << ' ' << asset.name
                 << " @" << asset.headerOffset << "\n";
    std::string manifestText = manifest.str();
    LogEntry(report, PackEntryType::Raw, stem + "/manifest.txt",
             manifestText.size(),
             std::to_string(zone.Assets().size()) + " zone assets");
    pack.AddRawText(stem + "/manifest.txt", manifestText);
    if (!options.decodeFastfileAssets) return true;

    ZoneStrings strings(zone);
    for (const ff::ZoneAsset& asset : zone.Assets()) {
        std::string entry = stem + "/" + asset.name;
        std::string err, warnings;
        switch (asset.type) {
        case ff::AssetType::XModel: {
            auto model = DecodeXModel(zone, asset, strings, err);
            if (!model) {
                report.warnings.push_back("xmodel " + asset.name +
                                          ": " + err);
                break;
            }
            model->name = entry;
            std::vector<uint8_t> payload = SerializeModel(*model);
            char note[96];
            std::snprintf(note, sizeof(note), "%zu verts %zu tris %zu bones",
                          model->vertices.size(),
                          model->indices.size() / 3, model->bones.size());
            LogEntry(report, PackEntryType::Model, entry, payload.size(),
                     note);
            pack.Add(entry, PackEntryType::Model, std::move(payload));
            break;
        }
        case ff::AssetType::XAnim: {
            auto anim = DecodeXAnim(zone, asset, strings, err, &warnings);
            if (!anim) {
                report.warnings.push_back("xanim " + asset.name + ": " +
                                          err);
                break;
            }
            anim->name = entry;
            std::vector<uint8_t> payload = SerializeAnim(*anim);
            char note[96];
            std::snprintf(note, sizeof(note), "%u frames %.0f fps %zu tracks",
                          anim->frameCount, anim->frameRate,
                          anim->tracks.size());
            LogEntry(report, PackEntryType::Anim, entry, payload.size(),
                     note);
            pack.Add(entry, PackEntryType::Anim, std::move(payload));
            break;
        }
        case ff::AssetType::Material: {
            auto material =
                DecodeMaterial(zone, asset, {}, err, &warnings);
            if (!material) {
                report.warnings.push_back("material " + asset.name +
                                          ": " + err);
                break;
            }
            MaterialCookData cooked;
            cooked.def = material->def;
            cooked.def.name = entry;
            for (const MaterialTexture& slot : material->textures) {
                if (!slot.texture) continue;
                std::string texEntry = stem + "/" + slot.imageName;
                std::string texErr;
                if (CookTextureData(slot.texture, texEntry, options,
                                    pack, report, texErr))
                    cooked.slots.push_back({slot.slotName, texEntry});
                else
                    report.warnings.push_back("material texture " +
                                              slot.imageName + ": " +
                                              texErr);
            }
            std::vector<uint8_t> payload = SerializeMaterial(cooked);
            LogEntry(report, PackEntryType::Material, entry,
                     payload.size(),
                     std::to_string(cooked.slots.size()) + " slots");
            pack.Add(entry, PackEntryType::Material, std::move(payload));
            break;
        }
        case ff::AssetType::Image: {
            auto image = DecodeGfxImage(zone, asset, {}, err, &warnings);
            if (!image || !image->texture) {
                if (!err.empty())
                    report.warnings.push_back("image " + asset.name +
                                              ": " + err);
                break;
            }
            std::string texErr;
            if (!CookTextureData(image->texture, entry, options, pack,
                                 report, texErr))
                report.warnings.push_back("image " + asset.name + ": " +
                                          texErr);
            break;
        }
        default:
            break; // manifest-only types
        }
        if (!warnings.empty())
            report.warnings.push_back(asset.name + ": " + warnings);
    }
    return true;
}

} // namespace

bool ParseTerrainText(const std::string& text,
                      game::TerrainParams& params, std::string& error,
                      std::vector<std::string>* warnings) {
    std::istringstream in(text);
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        size_t hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            // Tolerate whitespace-only lines; anything else is junk.
            bool blank = true;
            for (char c : line) blank &= std::isspace(uint8_t(c)) != 0;
            if (!blank) {
                error = "terrain line " + std::to_string(lineNo) +
                        " is not key=value";
                return false;
            }
            continue;
        }
        std::string key = Lower(line.substr(0, eq));
        std::string value = line.substr(eq + 1);
        auto trim = [](std::string s) {
            size_t a = s.find_first_not_of(" \t\r");
            size_t b = s.find_last_not_of(" \t\r");
            return a == std::string::npos ? std::string()
                                          : s.substr(a, b - a + 1);
        };
        key = trim(key);
        value = trim(value);
        try {
            if (key == "seed") params.seed = uint32_t(std::stoul(value, nullptr, 0));
            else if (key == "size" || key == "sizemeters")
                params.sizeMeters = std::stof(value);
            else if (key == "resolution")
                params.resolution = std::stoi(value);
            else if (key == "maxheight") params.maxHeight = std::stof(value);
            else if (key == "waterlevel") params.waterLevel = std::stof(value);
            else if (key == "seafloordepth")
                params.seaFloorDepth = std::stof(value);
            else if (key == "octaves") params.octaves = std::stoi(value);
            else if (key == "noisefeatures")
                params.noiseFeatures = std::stof(value);
            else if (key == "falloffstart")
                params.falloffStart = std::stof(value);
            else if (key == "falloffpower")
                params.falloffPower = std::stof(value);
            else if (key == "ridgemix") params.ridgeMix = std::stof(value);
            else if (key == "centreplateauradius" ||
                     key == "centerplateauradius")
                params.centrePlateauRadius = std::stof(value);
            else if (key == "biome") {
                params.biome = game::ParseBiome(value, params.biome);
                params.palette = game::PaletteForBiome(params.biome);
            } else if (warnings) {
                warnings->push_back("unknown terrain key: " + key);
            }
        } catch (...) {
            error = "bad terrain value at line " + std::to_string(lineNo) +
                    ": " + key + "=" + value;
            return false;
        }
    }
    if (params.resolution < 2 || params.sizeMeters <= 0) {
        error = "terrain resolution/size out of range";
        return false;
    }
    return true;
}

bool CookBytes(const std::string& name, const std::vector<uint8_t>& bytes,
               const CookOptions& options, PackBuilder& pack,
               CookReport& report, std::string& error) {
    std::string ext = ExtensionOf(name);
    std::string entry = DirPrefixOf(name);
    report.bytesIn += bytes.size();
    std::string text(bytes.begin(), bytes.end());

    if (ext == ".map") {
        platform::FileData file;
        file.bytes = bytes;
        MapImportOptions mapOptions;
        mapOptions.unitsToMeters = options.mapUnitsToMeters;
        auto map = ImportMap(entry, file, mapOptions, error);
        if (!map) { error = name + ": " + error; return false; }
        map->name = entry;
        std::vector<uint8_t> payload = SerializeMap(*map);
        char note[128];
        std::snprintf(note, sizeof(note),
                      "%zu verts %zu tris %zu brushes %zu spawns",
                      map->vertices.size(), map->indices.size() / 3,
                      map->collision.size(), map->spawns.size());
        LogEntry(report, PackEntryType::Map, entry, payload.size(), note);
        pack.Add(entry, PackEntryType::Map, std::move(payload));
    } else if (ext == ".terrain") {
        game::TerrainParams params = options.terrain;
        if (!ParseTerrainText(text, params, error, &report.warnings)) {
            error = name + ": " + error;
            return false;
        }
        game::Terrain terrain;
        if (!terrain.Generate(params)) {
            error = name + ": terrain generation failed";
            return false;
        }
        TerrainCookData data = ToCookData(entry, terrain);
        std::vector<uint8_t> payload = SerializeTerrain(data);
        auto stats = terrain.Stats();
        char note[128];
        std::snprintf(note, sizeof(note),
                      "seed %u %.0fm res %u land %.0f%% peak %.1fm",
                      params.seed, params.sizeMeters, data.resolution,
                      stats.landFraction * 100.0f, stats.maxHeight);
        LogEntry(report, PackEntryType::Terrain, entry, payload.size(),
                 note);
        pack.Add(entry, PackEntryType::Terrain, std::move(payload));
    } else if (ext == ".pgm" || ext == ".r32") {
        // Heightfield files: write through a temp path because the
        // Terrain loaders are path-based.
        std::filesystem::path tmp =
            std::filesystem::temp_directory_path() /
            ("ne_cook_" + StemOf(name) + ext);
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      std::streamsize(bytes.size()));
            if (!out) { error = "cannot stage heightfield " + name; return false; }
        }
        game::Terrain terrain;
        std::string err;
        bool ok;
        if (ext == ".pgm") {
            ok = terrain.LoadPgmFile(tmp.string(), options.terrain, &err);
        } else {
            size_t count = bytes.size() / 4;
            int res = options.terrain.resolution;
            int root = int(std::sqrt(double(count)));
            if (root * root == int(count)) res = root;
            ok = terrain.LoadRawFloatFile(tmp.string(),
                                          options.terrain.sizeMeters, res,
                                          1.0f, 0.0f, &err);
        }
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        if (!ok) { error = name + ": " + err; return false; }
        TerrainCookData data = ToCookData(entry, terrain);
        data.seed = options.terrain.seed;
        data.maxHeight = options.terrain.maxHeight;
        data.biome = uint8_t(options.terrain.biome);
        std::vector<uint8_t> payload = SerializeTerrain(data);
        LogEntry(report, PackEntryType::Terrain, entry, payload.size(),
                 "heightfield res " + std::to_string(data.resolution));
        pack.Add(entry, PackEntryType::Terrain, std::move(payload));
    } else if (ext == ".ff") {
        if (!CookFastFile(name, bytes, options, pack, report, error))
            return false;
    } else if (ext == ".obj") {
        auto model = ParseObjText(entry, text, options.objYUp, error);
        if (!model) { error = name + ": " + error; return false; }
        std::vector<uint8_t> payload = SerializeModel(*model);
        char note[96];
        std::snprintf(note, sizeof(note), "%zu verts %zu tris %zu surfaces",
                      model->vertices.size(), model->indices.size() / 3,
                      model->lods.empty() ? size_t(0)
                                          : model->lods[0].surfaces.size());
        LogEntry(report, PackEntryType::Model, entry, payload.size(), note);
        pack.Add(entry, PackEntryType::Model, std::move(payload));
    } else if (ext == ".tga" || ext == ".ppm") {
        RgbaImage image;
        if (!DecodeSourceImage(ext, bytes.data(), bytes.size(), image,
                               error)) {
            error = name + ": " + error;
            return false;
        }
        auto tex = RgbaToTexture(image, false, options.srgbTextures, entry);
        if (!CookTextureData(tex, entry, options, pack, report, error))
            return false;
    } else if (ext == ".iwi" || ext == ".dds") {
        platform::FileData file;
        file.bytes = bytes;
        auto tex = ext == ".iwi" ? DecodeIwi(entry, file, error)
                                 : DecodeDds(entry, file, error);
        if (!tex) { error = name + ": " + error; return false; }
        if (!CookTextureData(tex, entry, options, pack, report, error))
            return false;
    } else if (options.includeRawFallback) {
        LogEntry(report, PackEntryType::Raw, name, bytes.size(), "verbatim");
        pack.AddRaw(name, bytes);
    } else {
        error = "no cooker for " + name;
        return false;
    }
    ++report.filesCooked;
    return true;
}

bool CookFile(const std::string& path, const CookOptions& options,
              PackBuilder& pack, CookReport& report, std::string& error) {
#ifdef _WIN32
    std::ifstream in(std::filesystem::path(path),
                     std::ios::binary | std::ios::ate);
#else
    std::ifstream in(path, std::ios::binary | std::ios::ate);
#endif
    if (!in) { error = "cannot open " + path; return false; }
    std::vector<uint8_t> bytes(size_t(in.tellg()));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()),
            std::streamsize(bytes.size()));
    std::string name = std::filesystem::path(path).filename().string();
    return CookBytes(name, bytes, options, pack, report, error);
}

bool CookDirectory(const std::string& root, const CookOptions& options,
                   PackBuilder& pack, CookReport& report,
                   std::string& error) {
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    for (auto& e :
         std::filesystem::recursive_directory_iterator(root, ec)) {
        if (ec) { error = "cannot walk " + root; return false; }
        std::string filename = e.path().filename().string();
        if (!filename.empty() && filename[0] == '.') continue;
        if (e.is_regular_file(ec)) files.push_back(e.path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& path : files) {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) { error = "cannot open " + path.string(); return false; }
        std::vector<uint8_t> bytes(size_t(in.tellg()));
        in.seekg(0);
        in.read(reinterpret_cast<char*>(bytes.data()),
                std::streamsize(bytes.size()));
        std::string rel =
            std::filesystem::relative(path, root, ec).generic_string();
        if (!CookBytes(rel, bytes, options, pack, report, error))
            return false;
    }
    return true;
}

} // namespace ne::assets
