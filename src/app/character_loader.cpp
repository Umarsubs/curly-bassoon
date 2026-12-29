// character_loader.cpp - see character_loader.h.
#include "character_loader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "../assets/fastfile.h"
#include "../assets/xmodel_decode.h"
#include "../platform/filesystem.h"

namespace ne::app {
namespace {

using assets::AnimData;
using assets::ModelData;

Vec3 ScaleVec(const assets::Vec3& v, float s) {
    return {v.x * s, v.y * s, v.z * s};
}

bool Finite(float f) { return std::isfinite(f); }
bool FiniteVec(const assets::Vec3& v) {
    return Finite(v.x) && Finite(v.y) && Finite(v.z);
}

void ExpandBounds(Bounds& b, Vec3 p) {
    if (b.mins.x > b.maxs.x) { b.mins = p; b.maxs = p; return; }
    b.mins.x = std::min(b.mins.x, p.x); b.mins.y = std::min(b.mins.y, p.y);
    b.mins.z = std::min(b.mins.z, p.z);
    b.maxs.x = std::max(b.maxs.x, p.x); b.maxs.y = std::max(b.maxs.y, p.y);
    b.maxs.z = std::max(b.maxs.z, p.z);
}

// Append one XModel as a retail DObj submodel (KisakCOD
// dobj.cpp DObjCreate/DObjCreateDuplicateParts + dobj_skel.cpp).
// Root bones: local identity/zero (DObjCalcBaseAnim); non-root:
// bindLocal = model->quats + model->trans[3*offset]. When
// modelParent >= 0 (head attached at J_Spine4) root bones calc
// against that bone (CalcSkelRootBonesWithParent) and no duplicate
// melding happens; when modelParent < 0 for a later model, bones
// whose names already exist meld as duplicates (copy source mat).
bool AppendModelToSkeleton(const ModelData& model, float scale,
                           int modelParent, Skeleton& out,
                           std::string& error) {
    if (model.bones.empty()) { error = "model has no bones"; return false; }
    int first = int(out.bones.size());
    if (first + int(model.bones.size()) > kMaxBones) {
        error = "dobj has more than " + std::to_string(kMaxBones) +
                " bones";
        return false;
    }
    int modelIndex = int(out.models.size());
    int numRoot = std::clamp(model.numRootBones, 0,
                             int(model.bones.size()));
    for (size_t i = 0; i < model.bones.size(); ++i) {
        const assets::Bone& b = model.bones[i];
        if (!FiniteVec(b.bindPos)) {
            error = "bone '" + b.name + "' has non-finite bind position";
            return false;
        }
        bool root = int(i) < numRoot;
        int parent = -1;
        if (!root && b.parent >= 0 && b.parent < int(i))
            parent = first + b.parent;
        else if (root && modelParent >= 0)
            parent = modelParent;
        Transform bind;
        bind.position = root ? Vec3{} : ScaleVec(b.bindPos, scale);
        // Raw model->quats components (retail DObjCalcAnim
        // post-pass uses them as-is; CalcSkel transWeight
        // handles magnitude). Do not normalise.
        bind.rotation = root ? Quat{0, 0, 0, 1}
                             : Quat{b.bindRot.x, b.bindRot.y,
                                    b.bindRot.z, b.bindRot.w};
        bind.scale = {1, 1, 1};
        std::string name = b.name.empty()
            ? ("bone_" + std::to_string(first + int(i))) : b.name;
        int idx = out.AddBone(name, parent, bind);
        Bone& bone = out.bones[size_t(idx)];
        bone.modelIndex = modelIndex;
        bone.isRoot = root;
        if (b.hasBindWorld) {
            Transform base;
            base.position = ScaleVec(b.bindWorldPos, scale);
            base.rotation = QuatNormalized({b.bindWorldRot.x,
                b.bindWorldRot.y, b.bindWorldRot.z, b.bindWorldRot.w});
            bone.baseWorld = TransformToMat4(base);
            bone.hasBaseWorld = true;
            // Raw baseMat for verbatim retail skinning: quat and
            // transWeight untouched, trans scaled to engine units.
            bone.baseMat.quat[0] = b.baseMatQuat[0];
            bone.baseMat.quat[1] = b.baseMatQuat[1];
            bone.baseMat.quat[2] = b.baseMatQuat[2];
            bone.baseMat.quat[3] = b.baseMatQuat[3];
            bone.baseMat.trans[0] = b.baseMatTrans[0] * scale;
            bone.baseMat.trans[1] = b.baseMatTrans[1] * scale;
            bone.baseMat.trans[2] = b.baseMatTrans[2] * scale;
            bone.baseMat.transWeight = b.baseMatTransWeight;
            bone.hasBaseMat = true;
        }
        bone.modelParent = root ? modelParent : -1;
        if (modelIndex > 0 && modelParent < 0) {
            // Meld mode: duplicate of the first earlier bone with
            // this name (DObjCreateDuplicateParts).
            for (int j = 0; j < first; ++j) {
                if (out.bones[size_t(j)].name == name) {
                    bone.duplicateOf = j;
                    bone.parent = j;
                    bone.bindLocal = Transform{};
                    break;
                }
            }
        }
    }
    out.models.push_back({first, int(model.bones.size()), numRoot,
                          modelParent});
    out.codRetail = true;
    out.FinalizeBindPose();
    return true;
}

bool ConvertSkeleton(const ModelData& model, float scale, Skeleton& out,
                     std::string& error) {
    out = Skeleton{};
    return AppendModelToSkeleton(model, scale, -1, out, error);
}

// Append a model's LOD0 surfaces to the merged skinned mesh.
// boneRemap maps model bone index -> body skeleton index (identity
// for the body itself). Vertices are copied per surface range so
// surface ranges stay contiguous and unused LOD verts are dropped.
bool AppendModelSurfaces(const ModelData& model,
                         const std::vector<int>& boneRemap,
                         float scale,
                         GeoMesh<SkinnedGeoVertex>& mesh,
                         std::vector<CharacterSurfaceRange>& ranges,
                         std::string& error,
                         const Mat4* boundsAttach = nullptr) {
    if (model.lods.empty() || model.lods[0].surfaces.empty()) {
        error = "model '" + model.name + "' has no LOD0 surfaces";
        return false;
    }
    size_t appended = 0;
    for (const assets::Surface& surf : model.lods[0].surfaces) {
        if (surf.vertexCount == 0 || surf.indexCount == 0) continue;
        if (surf.firstVertex + surf.vertexCount > model.vertices.size() ||
            surf.firstIndex + surf.indexCount > model.indices.size()) {
            error = "model '" + model.name + "' surface range out of bounds";
            return false;
        }
        uint32_t vertBase = (uint32_t)mesh.vertices.size();
        for (uint32_t i = 0; i < surf.vertexCount; ++i) {
            const assets::Vertex& src = model.vertices[surf.firstVertex + i];
            if (!FiniteVec(src.pos)) continue; // dropped below via index check
            SkinnedGeoVertex v;
            // Verts stay in model space: retail skinning matrices
            // (inverse baseMat * DObjCalcSkel world) place head
            // verts via the head submodel bones. Translating verts
            // to the neck here double-applied the attach.
            Vec3 p = ScaleVec(src.pos, scale);
            v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = p.z;
            Vec3 n = Vec3{src.normal.x, src.normal.y, src.normal.z}.Normalized();
            if (n.Length() < 0.5f) n = {0, 0, 1};
            v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
            v.uv[0] = Finite(src.uv.x) ? src.uv.x : 0.0f;
            v.uv[1] = Finite(src.uv.y) ? src.uv.y : 0.0f;
            Vec3 tan = Vec3{src.tangent.x, src.tangent.y, src.tangent.z}.Normalized();
            if (tan.Length() < 0.5f) tan = {1, 0, 0};
            v.tangent[0]=tan.x; v.tangent[1]=tan.y; v.tangent[2]=tan.z; v.tangent[3]=1.0f;
            float weightSum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                int bone = src.boneIndex[k];
                int mapped = (bone >= 0 && bone < (int)boneRemap.size())
                                 ? boneRemap[(size_t)bone] : 0;
                v.boneIndex[k] = (uint8_t)std::clamp(mapped, 0, kMaxBones - 1);
                float w = Finite(src.boneWeight[k])
                              ? std::max(0.0f, src.boneWeight[k]) : 0.0f;
                v.boneWeight[k] = w;
                weightSum += w;
            }
            if (weightSum <= 0.0f) {
                v.boneWeight[0] = 1.0f;
            } else {
                for (int k = 0; k < 4; ++k) v.boneWeight[k] /= weightSum;
            }
            mesh.vertices.push_back(v);
            // Bounds from sane verts only (<200in, scaled); outliers
            // are already clamped by the decoder, this is belt+braces
            // so height/camera can never go implausible from a few
            // desynced verts.
            float saneLim = 200.0f * std::fabs(scale);
            if (std::fabs(p.x) < saneLim && std::fabs(p.y) < saneLim &&
                std::fabs(p.z) < saneLim)
                ExpandBounds(mesh.bounds,
                             boundsAttach
                                 ? TransformPoint(*boundsAttach, p)
                                 : p);
        }
        // If any vertex was dropped the index mapping shifts; treat a
        // non-finite vertex as a hard error instead of corrupting tris.
        if (mesh.vertices.size() != vertBase + surf.vertexCount) {
            error = "model '" + model.name + "' has non-finite vertices";
            return false;
        }
        CharacterSurfaceRange range;
        range.materialName = surf.materialName;
        range.materialOffset = surf.materialOffset;
        range.materialHandleFixup = surf.materialHandleFixup;
        range.firstIndex = (uint32_t)mesh.indices.size();
        for (uint32_t i = 0; i < surf.indexCount; ++i) {
            uint32_t idx = model.indices[surf.firstIndex + i];
            if (idx < surf.firstVertex ||
                idx >= surf.firstVertex + surf.vertexCount) {
                error = "model '" + model.name + "' index out of surface range";
                return false;
            }
            mesh.indices.push_back(vertBase + (idx - surf.firstVertex));
        }
        range.indexCount = (uint32_t)mesh.indices.size() - range.firstIndex;
        ranges.push_back(std::move(range));
        ++appended;
    }
    if (appended == 0) {
        error = "model '" + model.name + "' LOD0 surfaces are all empty";
        return false;
    }
    return true;
}

// AnimData -> AnimClip, raw retail tracks. No bind baking, no
// default tracks, no plausibility gate: SampleCodRetailClip
// (anim/clip.h) ports XAnimClearRotTransArray + XAnimCalcParts
// category accumulation + DObjCalcAnim post-pass (unmapped bones
// get model bind quat) + DObjCalcSkel. casual_stand_idle plays
// exactly as retail evaluates it.
AnimClip ConvertAnim(const AnimData& anim, float scale,
                     const Skeleton& skeleton) {
    (void)skeleton; // animToModel resolved at sample time
    AnimClip clip;
    clip.name = anim.name;
    clip.frameRate = anim.frameRate > 0 ? anim.frameRate : 30.0f;
    clip.duration = anim.Duration();
    clip.loop = anim.looped;
    clip.codRetail = true;
    clip.retailParts = anim.retail;
    clip.retailTransScale = scale;
    for (const assets::AnimBoneTrack& src : anim.tracks) {
        if (src.boneName.empty()) continue;
        if (src.posKeys.empty() && src.rotKeys.empty() &&
            src.rotCategory < 0 && src.transCategory < 0)
            continue;
        BoneTrack track;
        track.bone = src.boneName;
        track.rotCategory = src.rotCategory >= 0 ? src.rotCategory
            : (src.rotKeys.empty() ? -1 : 4);
        track.transCategory = src.transCategory >= 0
            ? src.transCategory
            : (src.posKeys.empty() ? -1 : 7);
        for (const auto& key : src.posKeys) {
            if (!FiniteVec(key.pos)) continue;
            track.positions.push_back(
                {key.time * clip.duration, ScaleVec(key.pos, scale)});
        }
        for (const auto& key : src.rotKeys) {
            // Raw quat, not normalized: accumulation + transWeight
            // handle magnitude exactly as retail does.
            track.rotations.push_back(
                {key.time * clip.duration,
                 {key.rot.x, key.rot.y, key.rot.z, key.rot.w}});
        }
        auto byTime = [](const auto& a, const auto& b) {
            return a.time < b.time;
        };
        std::sort(track.positions.begin(), track.positions.end(), byTime);
        std::sort(track.rotations.begin(), track.rotations.end(), byTime);
        clip.tracks.push_back(std::move(track));
    }
    return clip;
}

// Per-bone retail formula log at t=0/0.5/0.99: mapped category,
// accumulated anim quat/trans, CalcSkel world trans. Diagnostic
// only -- never gates the clip.
std::string RetailPoseReport(const AnimClip& clip,
                             const Skeleton& skeleton) {
    std::string out;
    char buf[512];
    // Bind vs idle world, same units (cm lobby / m game), for the
    // bones that exploded: spine/clavicle/wrist/head.
    {
        Pose bindPose, idlePose;
        // Bind through the same retail path (DObjCalcBaseSkel:
        // empty anim, every bone unmapped -> model bind quat),
        // so bindVsIdle compares identical math.
        AnimClip baseClip;
        baseClip.codRetail = true;
        baseClip.duration = clip.duration;
        SampleClip(baseClip, skeleton, 0.0f, bindPose);
        bindPose.Evaluate(skeleton);
        SampleClip(clip, skeleton, 0.0f, idlePose);
        idlePose.Evaluate(skeleton);
        out += " bindVsIdle0:";
        for (const char* name : {"j_mainroot", "j_spine4",
                "j_clavicle_le", "j_clavicle_ri", "j_wrist_le",
                "j_wrist_ri", "j_head"}) {
            int i = skeleton.Find(name);
            if (i < 0) continue;
            Vec3 b = bindPose.BoneWorldPosition(skeleton, name);
            Vec3 w = idlePose.BoneWorldPosition(skeleton, name);
            std::snprintf(buf, sizeof(buf),
                " %s bind %.0f %.0f %.0f idle %.0f %.0f %.0f;",
                name, b.x, b.y, b.z, w.x, w.y, w.z);
            out += buf;
        }
    }
    for (float f : {0.0f, 0.5f, 0.99f}) {
        Pose pose;
        SampleClip(clip, skeleton, f * clip.duration, pose);
        pose.Evaluate(skeleton);
        std::snprintf(buf, sizeof(buf), " t=%.2f", f);
        out += buf;
        for (size_t i = 0; i < skeleton.bones.size() &&
                           i < pose.retailAnim.size(); ++i) {
            const CodAnimMat& a = pose.retailAnim[i];
            const cod::DObjAnimMat& w = pose.retailWorld[i];
            std::snprintf(
                buf, sizeof(buf),
                " %s[m%d r%d t%d aq %.2f %.2f %.2f %.2f "
                "at %.1f %.1f %.1f w %.0f %.0f %.0f]",
                skeleton.bones[i].name.c_str(), a.mapped ? 1 : 0,
                a.rotCategory, a.transCategory,
                a.mat.quat[0], a.mat.quat[1], a.mat.quat[2],
                a.mat.quat[3],
                a.mat.trans[0], a.mat.trans[1], a.mat.trans[2],
                w.trans[0], w.trans[1], w.trans[2]);
            out += buf;
        }
        out += ";";
    }
    return out;
}

std::string StripAssetPrefix(std::string name) {
    for (const char* prefix : {"xmodel/", "xanim/"}) {
        size_t len = std::strlen(prefix);
        if (name.rfind(prefix, 0) == 0) return name.substr(len);
    }
    return name;
}

// External .iwi roots: explicit desc roots win; otherwise the game
// root above zone/english/<file>.ff, game.cod4Path + common
// installs, cwd, and the exe directory.
assets::ImageSearchRoots ImageRootsFor(const CharacterLoadDesc& desc,
                                       const std::string& openedPath) {
    if (!desc.imageRoots.empty()) return desc.imageRoots;
    assets::ImageSearchRoots roots;
    auto addRoot = [&](const std::string& root) {
        if (!root.empty() &&
            std::find(roots.begin(), roots.end(), root) == roots.end())
            roots.push_back(root);
    };
    std::filesystem::path ffPath(openedPath);
    addRoot(ffPath.parent_path().parent_path().parent_path().string());
    for (const auto& root : Cod4SearchRoots(desc.cod4Path))
        addRoot(root.string());
    addRoot(".");
    addRoot(platform::FileSystem::ExeDir().string());
    return roots;
}

// Decode each surface range's material (deduplicated by name) and
// link ranges to LoadedCharacter::materials. Failures are partial:
// the range keeps materialIndex -1 and the renderer falls back.
void DecodeSurfaceMaterials(const assets::ff::Zone& zone,
                            const assets::ImageSearchRoots& roots,
                            LoadedCharacter& out,
                            size_t rangeBegin = 0,
                            size_t rangeEnd = SIZE_MAX) {
    int textured = 0;
    rangeEnd = std::min(rangeEnd, out.surfaces.size());
    // Log every surface first: 3 materials for 12 surfaces meant the
    // body surfaces had empty names (alias handles/names) and fell
    // back to grey -- the per-surface handle/offset shows why.
    for (size_t si = rangeBegin; si < rangeEnd; ++si) {
        const CharacterSurfaceRange& r = out.surfaces[si];
        Log(LogLevel::Info,
            "character: surface %zu/%zu material '%s' handle 0x%08x "
            "offset %u tris %u",
            si, out.surfaces.size(),
            r.materialName.empty() ? "<empty>" : r.materialName.c_str(),
            r.materialHandleFixup, r.materialOffset, r.indexCount / 3);
    }
    struct Decoded { std::string name; uint32_t offset; int index; };
    std::vector<Decoded> decoded;
    for (size_t ri = rangeBegin; ri < rangeEnd; ++ri) {
        CharacterSurfaceRange& range = out.surfaces[ri];
        if (range.materialName.empty() && !range.materialOffset)
            continue;
        int existing = -1;
        for (const Decoded& d : decoded) {
            if ((!range.materialName.empty() && d.name == range.materialName) ||
                (range.materialOffset && d.offset == range.materialOffset)) {
                existing = d.index;
                break;
            }
        }
        if (existing >= 0) { range.materialIndex = existing; continue; }
        std::string matError, matWarnings;
        // Inline material struct wins: its name ptr may be an alias
        // (empty name) while texture slots still decode by offset.
        auto material = range.materialOffset
            ? assets::DecodeMaterialAt(zone, range.materialOffset, roots,
                                       matError, &matWarnings)
            : assets::DecodeMaterialByName(
                  zone, range.materialName, roots, matError, &matWarnings);
        if (!matWarnings.empty())
            Log(LogLevel::Warning, "character: material '%s': %s",
                range.materialName.c_str(), matWarnings.c_str());
        if (!material) {
            Log(LogLevel::Warning,
                "character: material '%s' (offset %u) unavailable (%s); "
                "default material for that surface",
                range.materialName.c_str(), range.materialOffset,
                matError.c_str());
            continue;
        }
        range.materialIndex = int(out.materials.size());
        if (const auto* color = material->FindSlot("colorMap");
            color && color->texture)
            ++textured;
        Log(LogLevel::Info,
            "character: material '%s' techset '%s' colorMap '%s' "
            "normalMap '%s' specularMap '%s' (%zu textures)",
            material->def.name.c_str(),
            material->def.techniqueSet.c_str(),
            material->def.colorMap.c_str(),
            material->def.normalMap.c_str(),
            material->def.specularMap.c_str(),
            material->textures.size());
        for (const auto& slot : material->textures)
            Log(LogLevel::Info,
                "character:   slot %s semantic %u image '%s' %ux%u %s "
                "%s%s",
                slot.slotName.c_str(), unsigned(slot.semantic),
                slot.imageName.c_str(), slot.imageWidth,
                slot.imageHeight,
                slot.imageFormat.empty() ? "?" : slot.imageFormat.c_str(),
                slot.texture ? (slot.embedded ? "embedded" : "external")
                             : "NO PIXELS",
                slot.delayLoadPixels ? " delayLoad" : "");
        decoded.push_back({material->def.name, range.materialOffset,
                           range.materialIndex});
        out.materials.push_back(std::move(material));
    }
    int assigned = 0;
    for (const auto& r : out.surfaces)
        if (r.materialIndex >= 0) ++assigned;
    Log(LogLevel::Info,
        "character: %zu materials decoded (%d with color texture), "
        "%d/%zu surfaces assigned",
        out.materials.size(), textured, assigned, out.surfaces.size());
}


std::vector<std::string> AssetNames(const assets::ff::Zone& zone,
                                    assets::ff::AssetType type) {
    std::vector<std::string> names;
    for (const auto& a : zone.Assets())
        if (a.type == type && !a.name.empty() &&
            std::find(names.begin(), names.end(), a.name) == names.end())
            names.push_back(a.name);
    return names;
}
bool StartsWith(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}
bool EndsWith(const std::string& s, const char* suffix) {
    size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}
// Exact name first, then prefix/suffix matches ranked by preference
// substrings, so any body_*/head_*/*_idle in the zone can stand in
// for the configured asset.
std::vector<std::string> RankedCandidates(
        const std::vector<std::string>& names, const std::string& exact,
        const char* prefix, const char* suffix,
        std::initializer_list<const char*> prefer,
        const char* contains = nullptr) {
    std::vector<std::string> out;
    auto add = [&](const std::string& n) {
        if (std::find(out.begin(), out.end(), n) == out.end())
            out.push_back(n);
    };
    for (const auto& n : names) if (n == exact) add(n);
    std::vector<std::string> rest;
    for (const auto& n : names) {
        if (n == exact) continue;
        if (prefix && !StartsWith(n, prefix)) continue;
        if (suffix && !EndsWith(n, suffix)) continue;
        if (contains && n.find(contains) == std::string::npos) continue;
        rest.push_back(n);
    }
    std::stable_sort(rest.begin(), rest.end(),
                     [&](const std::string& a, const std::string& b) {
        auto score = [&](const std::string& n) {
            int s = 0;
            for (const char* p : prefer)
                if (n.find(p) != std::string::npos) s += 2;
            return s;
        };
        return score(a) > score(b);
    });
    for (const auto& n : rest) add(n);
    return out;
}
void LogZoneXModels(const std::string& path,
                    const assets::ff::Zone& zone) {
    auto names = AssetNames(zone, assets::ff::AssetType::XModel);
    std::string list;
    for (size_t i = 0; i < names.size() && i < 50; ++i)
        list += (i ? ", " : "") + names[i];
    Log(LogLevel::Info,
        "character: zone %s: %zu assets (%zu walked), %zu alias "
        "slots, virtual %u/%u, %zu xmodels: %s%s | %s",
        path.c_str(), zone.Assets().size(), zone.WalkedAssets(),
        zone.AliasSlotCount(), zone.BlockPosition(4),
        zone.Header().blockSize[4],
        names.size(), list.c_str(), names.size() > 50 ? ", ..." : "",
        zone.WalkDiagnostics().c_str());
}

LoadedCharacter Fallback(const std::string& reason) {
    Log(LogLevel::Warning, "character: %s; using placeholder character",
        reason.c_str());
    LoadedCharacter placeholder = MakePlaceholderCharacter();
    placeholder.error = reason;
    return placeholder;
}

} // namespace

AnimClip ConvertCodAnim(const assets::AnimData& anim,
                        const Skeleton& skeleton, float scale) {
    return ConvertAnim(anim, scale, skeleton);
}

std::string CodRetailPoseReport(const AnimClip& clip,
                                const Skeleton& skeleton) {
    return RetailPoseReport(clip, skeleton);
}

LoadedCharacter MakePlaceholderCharacter() {
    LoadedCharacter out;
    out.fromFastfile = false;
    out.hasHead = true;
    out.hasIdleAnim = false;
    out.skeleton = MakeHumanoidSkeleton();
    out.idle = MakeIdleSwayClip(out.skeleton);
    out.body = BuildPlaceholderBody(out.skeleton);
    out.head = BuildPlaceholderHead();
    out.bounds = out.body.bounds;
    return out;
}

LoadedCharacter LoadLobbyCharacter(const CharacterLoadDesc& desc) {
    const float scale = desc.unitScale > 0.0f ? desc.unitScale : 2.54f;

    // ---- read + open the zone -------------------------------------------
    // Search game.cod4Path + common CoD4 installs first (exe may run
    // from Downloads/build, far from the game), then cwd and exe dir
    // plus their ancestors, then fall back to retail zones that also
    // carry the mptypes body/head/idle assets.
    SetConfiguredCod4Path(desc.cod4Path);
    Log(LogLevel::Info, "character: searching CoD4 assets under %s = %s",
        kCod4PathConfigKey, ConfiguredCod4Path().c_str());
    std::vector<std::string> candidates;
    auto addCandidate = [&](const std::filesystem::path& path) {
        std::string s = path.string();
        if (std::find(candidates.begin(), candidates.end(), s) ==
            candidates.end())
            candidates.push_back(s);
    };
    std::filesystem::path rel(desc.fastfilePath);
    if (rel.is_absolute()) {
        addCandidate(rel);
    } else {
        for (const auto& root : Cod4SearchRoots(desc.cod4Path))
            addCandidate(root / rel);
        std::vector<std::filesystem::path> roots;
        std::error_code ec;
        roots.push_back(std::filesystem::current_path(ec));
        roots.push_back(platform::FileSystem::ExeDir());
        for (auto root : roots) {
            for (int up = 0; up < 5 && !root.empty(); ++up) {
                addCandidate(root / rel);
                if (root == root.parent_path()) break;
                root = root.parent_path();
            }
        }
        addCandidate(rel);
    }
    // Sibling retail zones only beside a primary candidate whose
    // directory actually exists (expanding beside every ancestor
    // candidate opened the same zones repeatedly: the 9.5 s stall).
    // All opens go through the shared zone cache, so map materials
    // reuse these zones instead of inflating them again.
    const char* kFallbackZones[] = {
        "common_mp.ff", "code_post_gfx_mp.ff", "localized_common_mp.ff",
        "localized_code_post_gfx_mp.ff", "ui_mp.ff"};
    {
        std::vector<std::string> primary = candidates;
        std::vector<std::string> dirs;
        for (const std::string& c : primary) {
            std::filesystem::path dir =
                std::filesystem::path(c).parent_path();
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) continue;
            if (std::find(dirs.begin(), dirs.end(), dir.string()) ==
                dirs.end())
                dirs.push_back(dir.string());
        }
        for (const std::string& dir : dirs)
            for (const char* z : kFallbackZones)
                addCandidate(std::filesystem::path(dir) / z);
    }

    std::shared_ptr<const assets::ff::Zone> zonePtr;
    std::string error, openedPath, lastError, bodyName;
    std::shared_ptr<ModelData> body;
    bool loggedXModels = false;
    for (const std::string& candidate : candidates) {
        std::string zoneError;
        auto tryZone = assets::ff::OpenZoneCached(candidate, zoneError);
        if (!tryZone) {
            if (zoneError.find("cannot open") == std::string::npos)
                lastError = candidate + ": " + zoneError;
            continue;
        }
        if (!loggedXModels) {
            LogZoneXModels(candidate, *tryZone);
            loggedXModels = true;
        }
        auto bodies = RankedCandidates(
            AssetNames(*tryZone, assets::ff::AssetType::XModel),
            StripAssetPrefix(desc.bodyName), "body_", nullptr,
            {"usmc", "assault", "specops", "recon", "sniper"});
        if (bodies.empty()) {
            lastError = candidate + ": no body_* xmodel in zone";
            continue;
        }
        for (const std::string& name : bodies) {
            std::string bodyError;
            auto tryBody = assets::DecodeXModelByName(*tryZone, name,
                                                      bodyError);
            if (!tryBody) {
                lastError = candidate + ": body '" + name + "' " +
                            bodyError;
                continue;
            }
            zonePtr = tryZone;
            body = std::move(tryBody);
            bodyName = name;
            openedPath = candidate;
            break;
        }
        if (body) break;
    }
    if (!body) {
        std::string tried;
        for (size_t i = 0; i < candidates.size() && i < 6; ++i)
            tried += (i ? ", " : "") + candidates[i];
        return Fallback("CoD4 character not found (tried " + tried +
                        (lastError.empty() ? "" : "; last: " + lastError) +
                        ")");
    }
    const assets::ff::Zone& zone = *zonePtr;
    if (bodyName != StripAssetPrefix(desc.bodyName))
        Log(LogLevel::Warning,
            "character: body '%s' not in zone; using '%s' instead",
            desc.bodyName.c_str(), bodyName.c_str());
    Log(LogLevel::Info, "character: using CoD4 zone %s", openedPath.c_str());

    LoadedCharacter out;
    out.fromFastfile = true;
    out.sourcePath = openedPath;
    if (!ConvertSkeleton(*body, scale, out.skeleton, error))
        return Fallback("body '" + desc.bodyName + "': " + error);
    {
        // Validate bind composition (parent back-distance, local
        // quats/trans) against the linker-composed baseMat world
        // bind stored in the xmodel. Deviation ~0 = composition
        // and quat convention correct; large deviation on arm/head
        // bones pinpoints the skinning bug to bind, not anim.
        Pose bindPose;
        bindPose.ResetToBind(out.skeleton);
        bindPose.Evaluate(out.skeleton);
        float worst = 0.0f;
        std::string worstBone;
        for (size_t i = 0; i < body->bones.size() &&
                           i < bindPose.world.size(); ++i) {
            if (!body->bones[i].hasBindWorld) continue;
            Vec3 composed{bindPose.world[i].m[3][0],
                          bindPose.world[i].m[3][1],
                          bindPose.world[i].m[3][2]};
            Vec3 base = ScaleVec(body->bones[i].bindWorldPos, scale);
            float d = (composed - base).Length();
            if (d > worst) { worst = d; worstBone = body->bones[i].name; }
        }
        Log(LogLevel::Info,
            "character: bind composition vs baseMat max deviation "
            "%.2f units (bone '%s')",
            worst, worstBone.c_str());
    }

    out.body.bounds.mins = {1e30f, 1e30f, 1e30f};
    out.body.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    std::vector<int> identity(body->bones.size());
    for (size_t i = 0; i < identity.size(); ++i) identity[i] = (int)i;
    if (!AppendModelSurfaces(*body, identity, scale, out.body, out.surfaces,
                             error))
        return Fallback(error);

    {
        const auto& v0 = body->vertices.empty() ? assets::Vertex{}
                                               : body->vertices[0];
        Log(LogLevel::Info,
            "character: verify body '%s' firstVert %.2f %.2f %.2f in, "
            "firstBone '%s', firstMaterial '%s', boundsIn %.1f %.1f %.1f"
            " .. %.1f %.1f %.1f, saneVerts %zu/%zu, walkStop '%s'",
            bodyName.c_str(), v0.pos.x, v0.pos.y, v0.pos.z,
            body->bones.empty() ? "" : body->bones[0].name.c_str(),
            (body->lods.empty() || body->lods[0].surfaces.empty())
                ? "" : body->lods[0].surfaces[0].materialName.c_str(),
            body->mins.x, body->mins.y, body->mins.z,
            body->maxs.x, body->maxs.y, body->maxs.z,
            body->saneVertices, body->vertices.size(),
            zone.WalkStopReason().c_str());
    }
    // ---- head (optional, merged by bone name) -----------------------------
    std::string headName;
    if (!desc.headName.empty()) {
        auto heads = RankedCandidates(
            AssetNames(zone, assets::ff::AssetType::XModel),
            StripAssetPrefix(desc.headName), "head_", nullptr,
            {"usmc", "tactical", "mich", "specops"});
        std::shared_ptr<ModelData> head;
        std::string headError = "no head_* xmodel in zone";
        for (const std::string& name : heads) {
            head = assets::DecodeXModelByName(zone, name, headError);
            if (head) { headName = name; break; }
        }
        if (!head) {
            Log(LogLevel::Warning, "character: head '%s' unavailable (%s); "
                "body only", desc.headName.c_str(), headError.c_str());
        } else {
            if (headName != StripAssetPrefix(desc.headName))
                Log(LogLevel::Warning,
                    "character: head '%s' not in zone; using '%s'",
                    desc.headName.c_str(), headName.c_str());
            // Retail DObj: head is a second submodel with
            // boneName=J_Spine4 (modelParent), its own bones
            // appended after the body's, verts in head model
            // space. No name-remap merge, no neck translation.
            int attach = out.skeleton.Find(assets::cod4::kHeadBone);
            int firstHeadBone = int(out.skeleton.bones.size());
            std::vector<int> remap(head->bones.size());
            for (size_t i = 0; i < remap.size(); ++i)
                remap[i] = firstHeadBone + int(i);
            // Bounds only: head verts are neck-local, so bounds
            // need the attach translation (baseMat spine4 world).
            Mat4 boundsMat = Mat4::Identity();
            const Mat4* boundsPtr = nullptr;
            if (attach >= 0 && attach < int(body->bones.size()) &&
                body->bones[size_t(attach)].hasBindWorld) {
                boundsMat = Mat4::Translation(ScaleVec(
                    body->bones[size_t(attach)].bindWorldPos, scale));
                boundsPtr = &boundsMat;
            }
            Skeleton skeletonBefore = out.skeleton;
            size_t vertsBefore = out.body.vertices.size();
            size_t indicesBefore = out.body.indices.size();
            size_t rangesBefore = out.surfaces.size();
            Bounds boundsBefore = out.body.bounds;
            std::string mergeError;
            bool ok = AppendModelToSkeleton(*head, scale, attach,
                                            out.skeleton, mergeError) &&
                      AppendModelSurfaces(*head, remap, scale, out.body,
                                          out.surfaces, mergeError,
                                          boundsPtr);
            if (ok) {
                out.hasHead = true;
                Log(LogLevel::Info,
                    "character: head '%s' dobj submodel (%zu bones at "
                    "%d, modelParent %d '%s', %zu verts)",
                    headName.c_str(), head->bones.size(),
                    firstHeadBone, attach,
                    attach >= 0
                        ? skeletonBefore.bones[size_t(attach)].name.c_str()
                        : "none",
                    out.body.vertices.size() - vertsBefore);
            } else {
                out.skeleton = skeletonBefore;
                out.body.vertices.resize(vertsBefore);
                out.body.indices.resize(indicesBefore);
                out.surfaces.resize(rangesBefore);
                out.body.bounds = boundsBefore;
                Log(LogLevel::Warning, "character: head merge failed (%s); "
                    "body only", mergeError.c_str());
            }
        }
    }

    // ---- weapon (retail DObj submodel on tag_weapon_right) ----------
    // CG_AttachWeapon (cg_main_mp.cpp:1982): dobjModels[num] =
    // weapDef->worldModel[weaponModel], boneName =
    // CG_GetWeaponAttachBone -> cg_weaponrightbone default
    // "tag_weapon_right" (cg_main_mp.cpp:1097,1645). World model,
    // not viewmodel_*. common_mp walk stops early (menufile), so
    // WeaponDef/worldModel[0] (@700, load_bg_weapons) is not
    // reachable yet; the nested world xmodel is recovered by the
    // validated scan and selected by name, logged either way.
    size_t weaponRangeBegin = out.surfaces.size();
    std::shared_ptr<const assets::ff::Zone> weaponZone;
    {
        std::filesystem::path common =
            std::filesystem::path(openedPath).parent_path() /
            "common_mp.ff";
        std::string ze;
        weaponZone = assets::ff::OpenZoneCached(common.string(), ze);
        int attach = out.skeleton.Find("tag_weapon_right");
        if (!weaponZone) {
            Log(LogLevel::Warning,
                "character: weapon NOT attached (common_mp.ff "
                "unavailable: %s)", ze.c_str());
        } else if (attach < 0) {
            Log(LogLevel::Warning,
                "character: weapon NOT attached (no "
                "tag_weapon_right bone)");
        } else {
            auto names = AssetNames(*weaponZone,
                                    assets::ff::AssetType::XModel);
            std::vector<std::string> candidates;
            for (const char* exact : {"weapon_m4", "weapon_mp_m4",
                     "weapon_m4_carbine", "weapon_m16a4"})
                if (std::find(names.begin(), names.end(), exact) !=
                    names.end())
                    candidates.push_back(exact);
            for (const std::string& n : names) {
                if (n.rfind("weapon_", 0) != 0) continue;
                if (n.find("m4") == std::string::npos) continue;
                if (n.find("m40") != std::string::npos) continue;
                if (std::find(candidates.begin(), candidates.end(),
                              n) == candidates.end())
                    candidates.push_back(n);
            }
            std::shared_ptr<ModelData> weapon;
            std::string weaponError = "no weapon_*m4* xmodel in zone";
            for (const std::string& name : candidates) {
                weapon = assets::DecodeXModelByName(*weaponZone, name,
                                                    weaponError);
                if (weapon) { out.weaponName = name; break; }
            }
            if (!weapon) {
                std::string inv;
                int shown = 0;
                for (const std::string& n : names) {
                    if (n.rfind("weapon_", 0) != 0 || shown >= 40)
                        continue;
                    inv += (shown ? ", " : "") + n;
                    ++shown;
                }
                Log(LogLevel::Warning,
                    "character: weapon NOT attached (%s); "
                    "weapon_* xmodels in common_mp: %s",
                    weaponError.c_str(),
                    inv.empty() ? "<none>" : inv.c_str());
            } else {
                int firstBone = int(out.skeleton.bones.size());
                std::vector<int> remap(weapon->bones.size());
                for (size_t i = 0; i < remap.size(); ++i)
                    remap[i] = firstBone + int(i);
                Skeleton skeletonBefore = out.skeleton;
                size_t vertsBefore = out.body.vertices.size();
                size_t indicesBefore = out.body.indices.size();
                Bounds boundsBefore = out.body.bounds;
                std::string mergeError;
                bool ok = AppendModelToSkeleton(*weapon, scale, attach,
                                                out.skeleton,
                                                mergeError) &&
                          AppendModelSurfaces(*weapon, remap, scale,
                                              out.body, out.surfaces,
                                              mergeError);
                if (ok) {
                    out.hasWeapon = true;
                    Log(LogLevel::Info,
                        "character: weapon '%s' dobj submodel (%zu "
                        "bones at %d, attach bone %d "
                        "'tag_weapon_right', %zu verts, %zu surfaces)",
                        out.weaponName.c_str(), weapon->bones.size(),
                        firstBone, attach,
                        out.body.vertices.size() - vertsBefore,
                        out.surfaces.size() - weaponRangeBegin);
                } else {
                    out.skeleton = skeletonBefore;
                    out.body.vertices.resize(vertsBefore);
                    out.body.indices.resize(indicesBefore);
                    out.surfaces.resize(weaponRangeBegin);
                    out.body.bounds = boundsBefore;
                    Log(LogLevel::Warning,
                        "character: weapon '%s' attach failed (%s); "
                        "no weapon", out.weaponName.c_str(),
                        mergeError.c_str());
                }
            }
        }
    }

    out.bounds = out.body.bounds;
    float height = out.bounds.maxs.z - out.bounds.mins.z;
    Log(LogLevel::Info,
        "character: merged bounds %.2f %.2f %.2f .. %.2f %.2f %.2f "
        "(height %.2f units, %.0f cm)",
        out.bounds.mins.x, out.bounds.mins.y, out.bounds.mins.z,
        out.bounds.maxs.x, out.bounds.maxs.y, out.bounds.maxs.z,
        height, height * (2.54f / scale));
    if (!std::isfinite(height) ||
        !CharacterHeightPlausible(height, scale)) {
        Log(LogLevel::Warning,
            "character: body height %.2f units implausible; "
            "placeholder instead of NaN showcase", height);
        return Fallback("decoded body bounds implausible");
    }

    // ---- idle + run anims (optional) -------------------------------------
    // Idle drives the lobby showcase and standing bots; run drives
    // moving bots/player in game. Either missing is partial success:
    // procedural sway/bob covers it.
    auto loadAnim = [&](const std::string& wanted, const char* suffix,
                        const char* contains,
                        std::initializer_list<const char*> prefer,
                        const char* label, AnimClip& outClip, bool& has,
                        std::string& usedName) {
        if (wanted.empty()) return;
        // Retail MP player anims live in common_mp.ff, not in
        // lobby_assets (which only carries the SP casual idle we
        // added). Search both; MP body needs an MP anim.
        std::vector<std::shared_ptr<const assets::ff::Zone>> animZones;
        {
            std::filesystem::path common =
                std::filesystem::path(openedPath).parent_path() /
                "common_mp.ff";
            std::string ze;
            auto cz = assets::ff::OpenZoneCached(common.string(), ze);
            if (cz && cz != zonePtr) animZones.push_back(cz);
        }
        animZones.push_back(zonePtr);
        std::shared_ptr<AnimData> anim;
        std::string animError = "no matching xanim in zone", warnings;
        for (auto& az : animZones) {
            auto names = AssetNames(*az, assets::ff::AssetType::XAnim);
            std::string inv;
            for (auto& n : names) { if (!inv.empty()) inv += ","; inv += n; }
            Log(LogLevel::Info, "character: %s zone walk: %s",
                label, az->WalkDiagnostics().c_str());
            Log(LogLevel::Info, "character: %s xanims in zone: %s",
                label, inv.c_str());
            auto candidates = RankedCandidates(
                names, StripAssetPrefix(wanted), nullptr, suffix,
                prefer, contains);
            candidates.erase(std::remove_if(candidates.begin(),
                candidates.end(), [](const std::string& n) {
                    for (const char* bad : {"death", "laststand",
                            "pain", "stumble", "crouch", "prone",
                            "viewmodel", "mg42", "aim", "fire"})
                        if (n.find(bad) != std::string::npos)
                            return true;
                    return false;
                }), candidates.end());
            for (const std::string& name : candidates) {
                warnings.clear();
                anim = assets::DecodeXAnimByName(*az, name, animError,
                                                 &warnings);
                if (anim && anim->boneCount[9] < 80) {
                    Log(LogLevel::Warning,
                        "character: %s '%s' rejected: not full-body "
                        "(%d parts)", label, name.c_str(),
                        anim->boneCount[9]);
                    anim.reset();
                    continue;
                }
                if (anim && !warnings.empty()) {
                    Log(LogLevel::Warning,
                        "character: %s '%s' rejected: %s", label,
                        name.c_str(), warnings.c_str());
                    anim.reset();
                    continue;
                }
                if (anim) { usedName = name; break; }
            }
            if (anim) break;
        }
        if (anim && usedName != StripAssetPrefix(wanted))
            Log(LogLevel::Warning,
                "character: %s '%s' not in zone; using '%s'",
                label, wanted.c_str(), usedName.c_str());
        if (!warnings.empty())
            Log(LogLevel::Warning, "character: %s '%s' warnings: %s",
                label, wanted.c_str(), warnings.c_str());
        if (anim) {
            std::string parts;
            for (size_t i = 0; i < anim->partNames.size(); ++i) {
                if (i) parts += ",";
                parts += anim->partNames[i];
            }
            Log(LogLevel::Info,
                "character: %s '%s' boneCount [%d %d %d %d %d %d "
                "%d %d %d total %d] parts %s", label,
                usedName.c_str(), anim->boneCount[0],
                anim->boneCount[1], anim->boneCount[2],
                anim->boneCount[3], anim->boneCount[4],
                anim->boneCount[5], anim->boneCount[6],
                anim->boneCount[7], anim->boneCount[8],
                anim->boneCount[9], parts.c_str());
            AnimClip clip = ConvertAnim(*anim, scale, out.skeleton);
            // Retail evaluation, no plausibility gate and no
            // procedural replacement for a decoded clip.
            Log(LogLevel::Info,
                "character: %s '%s' retail pose:%s", label,
                usedName.c_str(),
                RetailPoseReport(clip, out.skeleton).c_str());
            if (clip.duration > 0.0f && !clip.tracks.empty()) {
                outClip = std::move(clip);
                has = true;
            } else {
                Log(LogLevel::Warning,
                    "character: %s '%s' decoded empty (duration %.2f, "
                    "%zu tracks); procedural instead",
                    label, wanted.c_str(), clip.duration,
                    clip.tracks.size());
            }
        } else {
            Log(LogLevel::Warning,
                "character: %s '%s' unavailable (%s); procedural "
                "instead", label, wanted.c_str(), animError.c_str());
        }
    };
    std::string idleName, runName;
    loadAnim("pb_hold_idle", nullptr, nullptr,
             {"pb_hold_idle", "pb_stand_alert_idle",
              "pb_combatstand_idle", "pb_stand_idle", "pb_stand",
              "pb_combatrun_forward_loop", "stand_idle", "stand"},
             "idle",
             out.idle, out.hasIdleAnim, idleName);
    if (!out.hasIdleAnim)
        out.idle = MakeIdleSwayClip(out.skeleton);
    loadAnim(desc.runName, nullptr, "run",
             {"pb_run_forward", "pb_sprint", "run_forward",
              "forward", "sprint"}, "run",
             out.run, out.hasRunAnim, runName);

    // ---- materials + textures for the surface ranges ---------------------
    DecodeSurfaceMaterials(zone, ImageRootsFor(desc, openedPath), out,
                           0, weaponRangeBegin);
    if (out.hasWeapon && weaponZone)
        DecodeSurfaceMaterials(*weaponZone,
                               ImageRootsFor(desc, openedPath), out,
                               weaponRangeBegin);

    Log(LogLevel::Info,
        "character: loaded '%s' from %s (%zu bones, %zu verts, %zu tris, "
        "%zu surfaces, head %s, idle %s %.2fs, run %s %.2fs)",
        bodyName.c_str(), openedPath.c_str(), out.skeleton.bones.size(),
        out.body.vertices.size(), out.body.indices.size() / 3,
        out.surfaces.size(), out.hasHead ? "merged" : "none",
        out.hasIdleAnim ? idleName.c_str() : "procedural",
        out.idle.duration,
        out.hasRunAnim ? runName.c_str() : "procedural",
        out.run.duration);
    return out;
}

LoadedCharacter LoadLobbyCharacter(const Config& config) {
    CharacterLoadDesc desc;
    desc.cod4Path = Cod4PathFromConfig(config);
    desc.fastfilePath = config.Get("lobby.assets", desc.fastfilePath);
    desc.bodyName = config.Get("lobby.body", desc.bodyName);
    desc.headName = config.Get("lobby.head", desc.headName);
    desc.idleName = config.Get("lobby.idle", desc.idleName);
    desc.runName = config.Get("lobby.run", desc.runName);
    return LoadLobbyCharacter(desc);
}

} // namespace ne::app
