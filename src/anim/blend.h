// blend.h - animation blend tree: nodes evaluate into a Pose.
// Replaces CoD xanim goal-weight trees with explicit nodes:
// clip, 1D/2D blend spaces, layered (masked) blend, crossfade.
#pragma once
#include "clip.h"
#include <memory>
#include <string>
#include <vector>

namespace ne {

// Blend two poses bone-by-bone; mask (per bone 0..1) limits b's reach.
inline void BlendPoses(const Pose& a, const Pose& b, float t, Pose& out,
                       const std::vector<float>* mask = nullptr) {
    size_t n = std::min(a.local.size(), b.local.size());
    out.local.resize(n);
    out.retailValid = false; // blended locals, not retail mats
    out.retailAnim.clear();
    out.retailWorld.clear();
    for (size_t i = 0; i < n; ++i) {
        float w = t * (mask && i < mask->size() ? (*mask)[i] : 1.0f);
        out.local[i] = BlendTransform(a.local[i], b.local[i], Clamp(w, 0.0f, 1.0f));
    }
}

struct AnimNode {
    virtual ~AnimNode() = default;
    virtual void Update(float dt) = 0;
    virtual void Evaluate(const Skeleton& skel, Pose& pose) = 0;
};
using AnimNodePtr = std::unique_ptr<AnimNode>;

// Leaf: one clip, own playback clock.
struct ClipNode : AnimNode {
    ClipPlayer player;
    explicit ClipNode(const AnimClip* clip, float speed = 1.0f) {
        player.Play(clip);
        player.speed = speed;
    }
    void Update(float dt) override { player.Update(dt); }
    void Evaluate(const Skeleton& skel, Pose& pose) override { player.Sample(skel, pose); }
};

// 1D blend space (e.g. speed: idle -> walk -> run).
struct Blend1DNode : AnimNode {
    struct Sample { float value; AnimNodePtr node; };
    std::vector<Sample> samples; // sorted by value
    float parameter = 0;
    void Add(float value, AnimNodePtr node) {
        samples.push_back({value, std::move(node)});
        std::sort(samples.begin(), samples.end(),
                  [](const Sample& a, const Sample& b) { return a.value < b.value; });
    }
    void Update(float dt) override { for (auto& s : samples) s.node->Update(dt); }
    void Evaluate(const Skeleton& skel, Pose& pose) override {
        if (samples.empty()) { pose.ResetToBind(skel); return; }
        if (parameter <= samples.front().value) { samples.front().node->Evaluate(skel, pose); return; }
        if (parameter >= samples.back().value) { samples.back().node->Evaluate(skel, pose); return; }
        for (size_t i = 1; i < samples.size(); ++i) {
            if (parameter > samples[i].value) continue;
            float span = samples[i].value - samples[i - 1].value;
            float t = span > 0 ? (parameter - samples[i - 1].value) / span : 0.0f;
            Pose a, b;
            samples[i - 1].node->Evaluate(skel, a);
            samples[i].node->Evaluate(skel, b);
            BlendPoses(a, b, t, pose);
            return;
        }
    }
};

// Layered blend: overlay node masked to a bone subtree (upper body
// aiming over locomotion, head look, etc.).
struct LayerNode : AnimNode {
    AnimNodePtr base, overlay;
    std::string maskRootBone;  // overlay applies to this bone + children
    float weight = 1.0f;
    LayerNode(AnimNodePtr b, AnimNodePtr o, std::string root, float w = 1.0f)
        : base(std::move(b)), overlay(std::move(o)), maskRootBone(std::move(root)), weight(w) {}
    void Update(float dt) override { base->Update(dt); overlay->Update(dt); }
    void Evaluate(const Skeleton& skel, Pose& pose) override {
        Pose a, b;
        base->Evaluate(skel, a);
        overlay->Evaluate(skel, b);
        std::vector<float> mask(skel.bones.size(), 0.0f);
        int root = skel.Find(maskRootBone);
        if (root >= 0) {
            mask[root] = 1.0f;
            for (size_t i = 0; i < skel.bones.size(); ++i)
                if (skel.bones[i].parent >= 0 && mask[skel.bones[i].parent] > 0)
                    mask[i] = 1.0f;
        }
        BlendPoses(a, b, weight, pose, &mask);
    }
};

// Crossfade between two nodes over time (state transitions).
struct CrossfadeNode : AnimNode {
    AnimNodePtr from, to;
    float duration = 0.2f, elapsed = 0;
    CrossfadeNode(AnimNodePtr f, AnimNodePtr t, float dur)
        : from(std::move(f)), to(std::move(t)), duration(dur) {}
    bool Done() const { return elapsed >= duration; }
    void Update(float dt) override {
        elapsed += dt;
        from->Update(dt);
        to->Update(dt);
    }
    void Evaluate(const Skeleton& skel, Pose& pose) override {
        if (Done()) { to->Evaluate(skel, pose); return; }
        Pose a, b;
        from->Evaluate(skel, a);
        to->Evaluate(skel, b);
        BlendPoses(a, b, Smoothstep(0.0f, duration, elapsed), pose);
    }
};

// Named states + transitions (idle/walk/run/jump...). Minimal state
// machine: Play() crossfades to the named node's tree.
struct AnimStateMachine {
    struct State { std::string name; AnimNodePtr node; float fadeTime = 0.2f; };
    std::vector<State> states;
    AnimNodePtr current;       // may be a CrossfadeNode mid-transition
    std::string currentName;

    void AddState(std::string name, AnimNodePtr node, float fadeTime = 0.2f) {
        states.push_back({std::move(name), std::move(node), fadeTime});
    }
    bool Play(const std::string& name) {
        for (auto& s : states) {
            if (s.name != name) continue;
            if (current && currentName != name)
                current = std::make_unique<CrossfadeNode>(
                    std::move(current), std::move(s.node), s.fadeTime);
            else
                current = std::move(s.node);
            currentName = name;
            return true;
        }
        return false;
    }
    void Update(float dt) { if (current) current->Update(dt); }
    void Evaluate(const Skeleton& skel, Pose& pose) {
        if (current) current->Evaluate(skel, pose);
        else pose.ResetToBind(skel);
    }
};

} // namespace ne
