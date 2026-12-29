// validation.cpp - see validation.h.
#include "validation.h"

#include <core/engine.h> // Config

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ne::net {
namespace {

bool Finite(float v) { return std::isfinite(v); }

float WrapDeltaDeg(float delta) {
    delta = std::fmod(delta + 180.0f, 360.0f);
    if (delta < 0.0f) delta += 360.0f;
    return delta - 180.0f;
}
float NormalizeYawDeg(float yaw) {
    yaw = std::fmod(yaw + 180.0f, 360.0f);
    if (yaw < 0.0f) yaw += 360.0f;
    return yaw - 180.0f;
}

// ---- blocked-word matching -------------------------------------------
// Fold a string for matching: lowercase, leetspeak -> letters,
// drop everything that is not [a-z0-9] into token boundaries.
// "Sh1t!" -> "shit", "f.u.c.k" -> tokens f/u/c/k + compact "fuck".
char FoldChar(char ch) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
    switch (c) {
        case '0': return 'o';
        case '1': case '!': case '|': return 'i';
        case '3': return 'e';
        case '4': case '@': return 'a';
        case '5': case '$': return 's';
        case '7': return 't';
        case '8': return 'b';
        default: break;
    }
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return char(c);
    return ' ';
}

struct Folded {
    std::string compact;              // letters only, no separators
    std::vector<std::string> tokens;  // separator-split words
};

Folded Fold(const std::string& text) {
    Folded out;
    std::string token;
    for (char ch : text) {
        char f = FoldChar(ch);
        if (f == ' ') {
            if (!token.empty()) {
                out.tokens.push_back(token);
                token.clear();
            }
            continue;
        }
        token.push_back(f);
        out.compact.push_back(f);
    }
    if (!token.empty()) out.tokens.push_back(token);
    return out;
}

// Built-in blocklist. Deliberately modest: the worst profanity and
// slurs, plus impersonation bait. Hosts extend it with
// net.blockedWords. Matching: words of 4+ letters match as a
// substring of the folded compact text (catches separators/leet);
// shorter words match whole tokens only ("ass" must not flag
// "assassin", "class", "Scunthorpe"-style false positives).
const char* const kBlockedWords[] = {
    "fuck", "shit", "bitch", "cunt", "dick", "pussy", "whore",
    "slut", "bastard", "nigger", "nigga", "faggot", "retard",
    "rape", "rapist", "pedophile", "pedo", "nazi", "hitler",
    "kys", "asshole", "motherfucker", "wanker", "twat", "prick",
    "cock", "piss", "cum", "sex", "porn", "hentai",
    "ass", "fag", "hoe",
};

// Reserved names: exact folded match, or prefix followed by a
// separator/digit ("Admin2", "SERVER-1"). Stops impersonation of
// the server / staff in chat and the roster.
const char* const kReservedNames[] = {
    "server", "admin", "administrator", "moderator", "mod",
    "system", "console", "developer", "dev", "owner", "host",
    "newengine", "official", "support", "staff", "root",
};

bool WordMatches(const Folded& folded, const std::string& rawWord) {
    Folded word = Fold(rawWord);
    if (word.compact.empty()) return false;
    if (word.compact.size() >= 4)
        return folded.compact.find(word.compact) != std::string::npos;
    for (const std::string& token : folded.tokens)
        if (token == word.compact) return true;
    return false;
}

bool IsReservedName(const std::string& sanitized) {
    Folded folded = Fold(sanitized);
    for (const char* reserved : kReservedNames) {
        std::string r = reserved;
        if (folded.compact == r) return true;
        // "admin2" / "server1": reserved + only digits after it.
        if (folded.compact.size() > r.size() &&
            folded.compact.compare(0, r.size(), r) == 0) {
            bool digitsOnly = true;
            for (size_t i = r.size(); i < folded.compact.size(); ++i)
                if (folded.compact[i] < '0' || folded.compact[i] > '9')
                    digitsOnly = false;
            if (digitsOnly) return true;
        }
    }
    return false;
}

std::string LowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

} // namespace

const char* ViolationName(Violation v) {
    switch (v) {
        case Violation::None: return "none";
        case Violation::BadInput: return "bad input";
        case Violation::MoveMagnitude: return "move magnitude";
        case Violation::AngleSnap: return "angle snap";
        case Violation::FireRate: return "fire rate";
        case Violation::InputRate: return "input rate";
        case Violation::Speed: return "speed";
        case Violation::Teleport: return "teleport";
        case Violation::PacketRate: return "packet rate";
        case Violation::NameRejected: return "name rejected";
    }
    return "unknown";
}

void ValidationConfig::ClampAll() {
    warnScore = Clamp(warnScore, 0.0f, 10000.0f);
    kickScore = Clamp(kickScore, 0.0f, 10000.0f);
    if (kickScore > 0.0f && warnScore > kickScore) warnScore = kickScore;
    scoreDecayPerSec = Clamp(scoreDecayPerSec, 0.0f, 100.0f);
    maxHorizontalSpeed = Clamp(maxHorizontalSpeed, 1.0f, 200.0f);
    maxVerticalSpeed = Clamp(maxVerticalSpeed, 1.0f, 500.0f);
    teleportSlackMeters = Clamp(teleportSlackMeters, 0.0f, 50.0f);
    worldBound = Clamp(worldBound, 16.0f, 100000.0f);
    if (maxZ <= minZ) { minZ = -256.0f; maxZ = 1024.0f; }
    maxTurnDegPerTick = Clamp(maxTurnDegPerTick, 1.0f, 360.0f);
    maxPitchDeg = Clamp(maxPitchDeg, 1.0f, 90.0f);
    fireRateTolerance = Clamp(fireRateTolerance, 1.0f, 4.0f);
    fireBurstAllowance = std::clamp(fireBurstAllowance, 0, 60);
    maxInputTicksPerSec = std::clamp(maxInputTicksPerSec, 10.0, 1000.0);
    inputTickBurst = std::clamp(inputTickBurst, 1, 600);
    maxPacketsPerSec = std::clamp(maxPacketsPerSec, 10.0, 100000.0);
    packetBurst = std::clamp(packetBurst, 1, 10000);
    maxInputPacketsPerSec =
        std::clamp(maxInputPacketsPerSec, 10.0, 100000.0);
    inputPacketBurst = std::clamp(inputPacketBurst, 1, 10000);
    maxUnknownPacketsPerSec =
        std::clamp(maxUnknownPacketsPerSec, 1.0, 10000.0);
    unknownPacketBurst = std::clamp(unknownPacketBurst, 1, 1000);
    maxConnectPerSec = std::clamp(maxConnectPerSec, 0.1, 100.0);
    connectBurst = std::clamp(connectBurst, 1, 100);
}

ValidationConfig ValidationConfig::FromConfig(const Config& config) {
    ValidationConfig cfg;
    cfg.enabled = config.GetBool("net.validation", true);
    cfg.nameFilter = config.GetBool("net.nameFilter", true);
    cfg.chatFilter = config.GetBool("net.chatFilter", true);
    cfg.kickScore = config.GetFloat("net.validationKickScore",
                                    cfg.kickScore);
    cfg.maxPacketsPerSec = config.GetFloat("net.maxPacketsPerSec",
                                           float(cfg.maxPacketsPerSec));
    cfg.maxInputPacketsPerSec = config.GetFloat(
        "net.maxInputPacketsPerSec", float(cfg.maxInputPacketsPerSec));
    cfg.maxHorizontalSpeed =
        config.GetFloat("net.maxSpeed", cfg.maxHorizontalSpeed);
    std::string blocked = config.Get("net.blockedWords", "");
    size_t pos = 0;
    while (pos <= blocked.size()) {
        size_t comma = blocked.find(',', pos);
        std::string word = blocked.substr(
            pos, comma == std::string::npos ? std::string::npos
                                            : comma - pos);
        size_t first = word.find_first_not_of(" \t");
        size_t last = word.find_last_not_of(" \t");
        if (first != std::string::npos)
            cfg.extraBlockedWords.push_back(
                word.substr(first, last - first + 1));
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    cfg.ClampAll();
    return cfg;
}

namespace {
// Host-registered catalog RPMs (SetCatalogWeaponRpms); index =
// catalog id, base guns first then mod guns in load order.
std::vector<float>& CatalogRpms() {
    static std::vector<float> rpms;
    return rpms;
}
} // namespace

void SetCatalogWeaponRpms(std::vector<float> rpms) {
    CatalogRpms() = std::move(rpms);
}

float WeaponRpmForCatalogId(int catalogId) {
    if (catalogId >= 0 &&
        catalogId < int(CatalogRpms().size()) &&
        CatalogRpms()[size_t(catalogId)] > 0.0f)
        return CatalogRpms()[size_t(catalogId)];
    // Mirrors app/map_app.cpp MapCatalogWeaponDef, using the
    // effective cycle: max(60/rpm, bolt 0.9 s / pump 0.75 s floor).
    switch (catalogId) {
        case 0: return 750.0f;  // AR-416
        case 1: return 950.0f;  // SMG-9
        case 2: return 66.0f;   // SR-98 bolt (0.9 s cycle)
        case 3: return 70.0f;    // SG-12 pump
        case 4: return 450.0f;  // P9 semi pistol
        default: return 2000.0f; // unknown/mod: sandbox rpm cap
    }
}

// ------------------------------------------------------------ validator

void ClientValidator::Configure(const ValidationConfig& config,
                                double now) {
    config_ = config;
    config_.ClampAll();
    inputTickBucket_.Configure(config_.maxInputTicksPerSec,
                               config_.inputTickBurst, now);
    packetBucket_.Configure(config_.maxPacketsPerSec,
                            config_.packetBurst, now);
    inputPacketBucket_.Configure(config_.maxInputPacketsPerSec,
                                 config_.inputPacketBurst, now);
}

void ClientValidator::Reset(double now) {
    stats_ = ValidationStats{};
    score_ = 0.0f;
    scoreUpdatedAt_ = now;
    lastViolation_ = Violation::None;
    ResetMovementHistory();
    hasInputTick_ = false;
    lastInputTick_ = 0;
    inputTickBucket_.Reset(now);
    packetBucket_.Reset(now);
    inputPacketBucket_.Reset(now);
    lastInputScoreAt_ = lastSpeedScoreAt_ = lastRateScoreAt_ =
        lastInputRateScoreAt_ = -1e9;
}

void ClientValidator::ResetMovementHistory() {
    hasPrevAngles_ = false;
    prevFire_ = false;
    fireEdges_.clear();
}

float ClientValidator::Score(double now) const {
    double elapsed = now - scoreUpdatedAt_;
    if (elapsed <= 0.0) return score_;
    float decayed = score_ - config_.scoreDecayPerSec * float(elapsed);
    return decayed > 0.0f ? decayed : 0.0f;
}

float ClientValidator::AddScore(Violation violation, float points,
                                double now) {
    if (!config_.enabled || points <= 0.0f) return 0.0f;
    score_ = Score(now) + points;
    scoreUpdatedAt_ = now;
    lastViolation_ = violation;
    stats_.violations++;
    return points;
}

float ClientValidator::ScoreThrottled(Violation v, float points,
                                      double now, double minIntervalSec,
                                      double& lastScoredAt) {
    // Continuous offences (speed, packet flood) would otherwise
    // score every tick and kick instantly; cap their scoring rate
    // so only sustained abuse reaches the kick threshold.
    if (now - lastScoredAt < minIntervalSec) {
        lastViolation_ = v;
        return 0.0f;
    }
    lastScoredAt = now;
    return AddScore(v, points, now);
}

InputVerdict ClientValidator::ValidateInput(game::PlayerInput& in,
                                            double now, float weaponRpm,
                                            bool downedOrDead) {
    InputVerdict verdict;
    auto note = [&](Violation v, float points) {
        verdict.clamped = true;
        stats_.inputsClamped++;
        if (verdict.violation == Violation::None) verdict.violation = v;
        // Score at most 4x/sec: a held macro strips fire every
        // tick, but must take sustained abuse to reach a kick.
        verdict.scoreAdded += ScoreThrottled(v, points, now, 0.25,
                                             lastInputScoreAt_);
    };

    // Non-finite values can only come from a hand-crafted client
    // (the wire quantiser cannot produce them) - zero and score.
    if (!Finite(in.moveForward) || !Finite(in.moveRight) ||
        !Finite(in.yawDeg) || !Finite(in.pitchDeg)) {
        if (!Finite(in.moveForward)) in.moveForward = 0.0f;
        if (!Finite(in.moveRight)) in.moveRight = 0.0f;
        if (!Finite(in.yawDeg)) in.yawDeg = prevYawDeg_;
        if (!Finite(in.pitchDeg)) in.pitchDeg = 0.0f;
        note(Violation::BadInput, 5.0f);
    }
    // Axis range: each axis is -1..1, diagonal magnitude up to
    // sqrt(2) is legal WASD; beyond that is a speed multiplier.
    if (in.moveForward < -1.0f || in.moveForward > 1.0f ||
        in.moveRight < -1.0f || in.moveRight > 1.0f) {
        in.moveForward = Clamp(in.moveForward, -1.0f, 1.0f);
        in.moveRight = Clamp(in.moveRight, -1.0f, 1.0f);
        note(Violation::BadInput, 2.0f);
    }
    float moveMag = std::sqrt(in.moveForward * in.moveForward +
                              in.moveRight * in.moveRight);
    constexpr float kDiagonal = 1.41421356f;
    if (moveMag > kDiagonal + 0.01f) {
        float scale = kDiagonal / moveMag;
        in.moveForward *= scale;
        in.moveRight *= scale;
        note(Violation::MoveMagnitude, 2.0f);
    }
    // Angles: normalise yaw, clamp pitch to the controller range.
    in.yawDeg = NormalizeYawDeg(in.yawDeg);
    if (in.pitchDeg < -config_.maxPitchDeg ||
        in.pitchDeg > config_.maxPitchDeg) {
        in.pitchDeg = Clamp(in.pitchDeg, -config_.maxPitchDeg,
                            config_.maxPitchDeg);
        note(Violation::BadInput, 2.0f);
    }
    // Angle snap: cap per-tick turn. A real flick is fast but a
    // 180-in-one-tick lock-on is not a mouse.
    if (hasPrevAngles_) {
        float yawDelta = WrapDeltaDeg(in.yawDeg - prevYawDeg_);
        float pitchDelta = in.pitchDeg - prevPitchDeg_;
        bool snapped = false;
        if (std::fabs(yawDelta) > config_.maxTurnDegPerTick) {
            in.yawDeg = NormalizeYawDeg(
                prevYawDeg_ + (yawDelta > 0.0f
                                   ? config_.maxTurnDegPerTick
                                   : -config_.maxTurnDegPerTick));
            snapped = true;
        }
        if (std::fabs(pitchDelta) > config_.maxTurnDegPerTick) {
            in.pitchDeg = prevPitchDeg_ +
                          (pitchDelta > 0.0f
                               ? config_.maxTurnDegPerTick
                               : -config_.maxTurnDegPerTick);
            in.pitchDeg = Clamp(in.pitchDeg, -config_.maxPitchDeg,
                                config_.maxPitchDeg);
            snapped = true;
        }
        if (snapped) note(Violation::AngleSnap, 3.0f);
    }
    prevYawDeg_ = in.yawDeg;
    prevPitchDeg_ = in.pitchDeg;
    hasPrevAngles_ = true;

    // Contradictory buttons: normalise silently (the controller
    // would ignore most of these anyway; lag can produce them).
    if (in.leanLeft && in.leanRight) in.leanLeft = in.leanRight = false;
    if (in.prone) in.crouch = false;
    if (in.prone || in.crouch || in.ads) in.sprint = false;
    if (downedOrDead) {
        in.fire = false;
        in.sprint = false;
        in.jump = false;
        in.slide = false;
    }

    // Fire rate: count rising edges in the last second. Holding
    // full-auto is a single edge; toggling faster than the weapon
    // cycles (macro / modified client) strips the extra shots.
    bool risingEdge = in.fire && !prevFire_;
    if (risingEdge && weaponRpm > 0.0f && !downedOrDead) {
        while (!fireEdges_.empty() && now - fireEdges_.front() > 1.0)
            fireEdges_.pop_front();
        double allowed = double(weaponRpm) / 60.0 *
                             double(config_.fireRateTolerance) +
                         double(config_.fireBurstAllowance);
        if (double(fireEdges_.size()) >= allowed) {
            in.fire = false;
            verdict.fireStripped = true;
            stats_.fireStripped++;
            note(Violation::FireRate, 4.0f);
            risingEdge = false; // stripped shot does not count
        } else {
            fireEdges_.push_back(now);
        }
    }
    prevFire_ = in.fire;
    return verdict;
}

bool ClientValidator::NoteInputTicks(uint32_t newestTick, double now,
                                     float* scoreAdded) {
    if (scoreAdded) *scoreAdded = 0.0f;
    if (!hasInputTick_) {
        hasInputTick_ = true;
        lastInputTick_ = newestTick;
        inputTickBucket_.TryConsume(now, 1.0);
        return true;
    }
    if (newestTick <= lastInputTick_) return true; // redundancy/dup
    double advance = double(newestTick - lastInputTick_);
    if (!inputTickBucket_.TryConsume(now, advance)) {
        stats_.inputPacketsDropped++;
        float added = ScoreThrottled(Violation::InputRate, 5.0f, now,
                                     0.5, lastInputRateScoreAt_);
        if (scoreAdded) *scoreAdded = added;
        // Do not advance lastInputTick_: the client must slow down
        // to real time before its ticks are accepted again. But if
        // it jumped far ahead, resync after a while so one burst
        // does not lock it out forever - the bucket refills and a
        // later packet with a sane advance gets through; a huge
        // jump is resynced here at a score cost.
        if (advance > double(config_.inputTickBurst) * 4.0)
            lastInputTick_ = newestTick;
        return false;
    }
    lastInputTick_ = newestTick;
    return true;
}

bool ClientValidator::AllowPacket(double now, bool isInputPacket,
                                  float* scoreAdded) {
    if (scoreAdded) *scoreAdded = 0.0f;
    if (!config_.enabled) return true;
    bool ok = packetBucket_.TryConsume(now);
    if (ok && isInputPacket) ok = inputPacketBucket_.TryConsume(now);
    if (!ok) {
        stats_.packetsRateLimited++;
        float added = ScoreThrottled(Violation::PacketRate, 5.0f, now,
                                     0.5, lastRateScoreAt_);
        if (scoreAdded) *scoreAdded = added;
    }
    return ok;
}

MoveVerdict ClientValidator::ValidateMovement(Vec3 prevPos, Vec3& pos,
                                              Vec3& vel, float dt,
                                              double now, bool exempt) {
    MoveVerdict verdict;
    Vec3 delta = pos - prevPos;
    verdict.displacement = delta.Length();
    verdict.horizontalSpeed =
        dt > 0.0f ? Vec3{delta.x, delta.y, 0}.Length() / dt : 0.0f;
    if (!config_.enabled || exempt || dt <= 0.0f) return verdict;

    bool finite = Finite(pos.x) && Finite(pos.y) && Finite(pos.z) &&
                  Finite(vel.x) && Finite(vel.y) && Finite(vel.z);
    float horizDisp = Vec3{delta.x, delta.y, 0}.Length();
    float maxHorizDisp =
        config_.maxHorizontalSpeed * dt + config_.teleportSlackMeters;
    float maxVertDisp =
        config_.maxVerticalSpeed * dt + config_.teleportSlackMeters;
    bool outOfBounds = std::fabs(pos.x) > config_.worldBound ||
                       std::fabs(pos.y) > config_.worldBound ||
                       pos.z < config_.minZ || pos.z > config_.maxZ;
    if (!finite || horizDisp > maxHorizDisp ||
        std::fabs(delta.z) > maxVertDisp || outOfBounds) {
        // Teleport / corrupted state: put them back where the
        // server last had them. Repeated attempts score to a kick.
        pos = prevPos;
        vel = Vec3{};
        verdict.reverted = true;
        verdict.violation = Violation::Teleport;
        stats_.teleportsReverted++;
        verdict.scoreAdded += AddScore(Violation::Teleport, 25.0f, now);
        verdict.horizontalSpeed = 0.0f;
        return verdict;
    }
    float horizVel = Vec3{vel.x, vel.y, 0}.Length();
    if (horizVel > config_.maxHorizontalSpeed) {
        float scale = config_.maxHorizontalSpeed / horizVel;
        vel.x *= scale;
        vel.y *= scale;
        verdict.clamped = true;
        verdict.violation = Violation::Speed;
        stats_.speedClamps++;
        verdict.scoreAdded += ScoreThrottled(
            Violation::Speed, 5.0f, now, 1.0, lastSpeedScoreAt_);
    }
    if (std::fabs(vel.z) > config_.maxVerticalSpeed) {
        vel.z = Clamp(vel.z, -config_.maxVerticalSpeed,
                      config_.maxVerticalSpeed);
        verdict.clamped = true;
        if (verdict.violation == Violation::None)
            verdict.violation = Violation::Speed;
        stats_.speedClamps++;
    }
    return verdict;
}

// ------------------------------------------------------------ names/chat

std::string SanitizePlayerName(const std::string& raw) {
    std::string out;
    bool lastWasSpace = true; // also trims leading spaces
    for (char ch : raw) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c < 32 || c > 126) continue;
        if (c == ' ') {
            if (lastWasSpace) continue;
            lastWasSpace = true;
        } else {
            lastWasSpace = false;
        }
        out.push_back(char(c));
        if (out.size() >= 24) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    // A name of pure punctuation is unidentifiable in the roster.
    bool hasAlnum = false;
    for (char c : out)
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9'))
            hasAlnum = true;
    if (out.empty() || !hasAlnum) return "PLAYER";
    return out;
}

bool ContainsBlockedWord(const std::string& text,
                         const ValidationConfig& config) {
    Folded folded = Fold(text);
    if (folded.compact.empty()) return false;
    for (const char* word : kBlockedWords)
        if (WordMatches(folded, word)) return true;
    for (const std::string& word : config.extraBlockedWords)
        if (WordMatches(folded, word)) return true;
    return false;
}

NameVerdict ValidatePlayerName(const std::string& raw,
                               const ValidationConfig& config,
                               const std::vector<std::string>& takenNames) {
    NameVerdict verdict;
    std::string name = SanitizePlayerName(raw);
    if (config.enabled && config.nameFilter) {
        if (IsReservedName(name)) {
            verdict.reason = "That name is reserved";
            return verdict;
        }
        if (ContainsBlockedWord(name, config)) {
            verdict.reason = "That name is not allowed";
            return verdict;
        }
    }
    // De-duplicate case-insensitively: "Charles", "Charles (2)", ...
    auto taken = [&](const std::string& candidate) {
        std::string lower = LowerAscii(candidate);
        for (const std::string& other : takenNames)
            if (LowerAscii(other) == lower) return true;
        return false;
    };
    if (taken(name)) {
        for (int i = 2; i < 100; ++i) {
            char suffix[16];
            std::snprintf(suffix, sizeof(suffix), " (%d)", i);
            std::string base = name;
            size_t cap = 24 - std::string(suffix).size();
            if (base.size() > cap) base.resize(cap);
            while (!base.empty() && base.back() == ' ') base.pop_back();
            std::string candidate = base + suffix;
            if (!taken(candidate)) {
                name = candidate;
                break;
            }
        }
    }
    verdict.ok = true;
    verdict.name = name;
    return verdict;
}

std::string FilterChatText(const std::string& text,
                           const ValidationConfig& config, bool* changed) {
    if (changed) *changed = false;
    if (!config.enabled || !config.chatFilter) return text;
    if (!ContainsBlockedWord(text, config)) return text;
    // Censor per whitespace token: any token containing a blocked
    // word (folded) becomes "***". Separator-split evasions across
    // tokens ("f u c k") are caught by ContainsBlockedWord above
    // but censored only if a token matches; acceptable for chat.
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == ' ' || text[i] == '\t') {
            out.push_back(text[i++]);
            continue;
        }
        size_t start = i;
        while (i < text.size() && text[i] != ' ' && text[i] != '\t') ++i;
        std::string token = text.substr(start, i - start);
        Folded folded = Fold(token);
        bool blocked = false;
        for (const char* word : kBlockedWords)
            if (WordMatches(folded, word)) blocked = true;
        for (const std::string& word : config.extraBlockedWords)
            if (WordMatches(folded, word)) blocked = true;
        if (blocked) {
            out += "***";
            if (changed) *changed = true;
        } else {
            out += token;
        }
    }
    if (changed && !*changed) {
        // Evasion split across tokens: censor the whole line rather
        // than let it through readable.
        *changed = true;
        return "***";
    }
    return out;
}

} // namespace ne::net
