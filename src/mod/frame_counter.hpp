#pragma once
// Live Frame-Window Counter engine, checkpoint bank, NaNDL Replay Count HUD & world circles,
// and pitch-shifted ding SFX player. Included right before HUD rendering in src/mod/hud.hpp.

#include "mod/frame_counter_math.hpp"
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/loader/Mod.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <vector>

namespace p1 {
namespace framecount {

enum class Mode {
    Off = 0,
    CountingBaseline = 1,
    CountingProbe = 2,
    Viewing = 3
};

constexpr int kProbeWorldTag = 0x464357;      // "FCW": probe trajectory & hitbox CCDrawNode
constexpr int kViewWorldTag = 0x464356;       // "FCV": replay circles CCDrawNode
constexpr int kViewLabelsTag = 0x46434C;      // "FCL": pooled world numbers container
constexpr int kHudChartTag = 0x464310;        // top-left bucket chart labels (+0..+6)
constexpr int kHudLastTag = 0x464320;         // top-right FRAMES (+0) / MS (+1)
constexpr int kHudPrecTag = 0x464330;         // bottom-left Precision readout
constexpr int kHudStatusTag = 0x464340;       // center-bottom COUNTING.. / ETA / Ctrl prompt (+0..+2)

struct BaselineSample {
    float y = 0.f;
    float vy = 0.f;
    uint8_t mode = 0;   // 0=cube, 1=ship, 2=ball, 3=ufo, 4=wave, 5=robot, 6=spider, 7=swing
    bool upsideDown = false;
    bool onGround = false;
};

inline Mode g_mode = Mode::Off;
inline bool g_noKill = false;
inline bool g_died = false;
inline bool g_restoring = false;
inline bool g_probingStep = false;
inline bool g_earlyAbort = false;

inline std::string g_solPath;
inline int g_levelId = 0;
inline int g_maxProbe = 10;
inline int g_maxHudWin = 10;
inline bool g_countReleases = false;
inline bool g_dingEnabled = true;
inline bool g_showTrajectory = false;
inline bool g_twoPlayer = false;

inline int g_cutoffTick = -1;
inline float g_cutoffX = -1.f;
inline float g_stopPct = 0.f;

inline int g_rangeStartIdx = -1;
inline int g_rangeEndIdx = -1;
inline float g_rangeStartX = -1.f;
inline float g_rangeEndX = -1.f;
inline int g_rangeStartTick = -1;
inline bool g_pendingStartSeek = false;

// Active dataset (during probing or replay viewing)
inline CountFile g_file;
inline std::vector<InputCmd> g_sortedPlanInputs;
inline std::vector<std::shared_ptr<cpflight::Rec>> g_cps;
inline std::vector<std::pair<float, float>> g_baselinePath;    // every 4 ticks: (x, y) for P1
inline std::vector<std::pair<float, float>> g_baselinePath2;   // every 4 ticks: (x, y) for P2
inline std::vector<BaselineSample> g_baselineSamples;          // per-tick P1 telemetry
inline std::vector<BaselineSample> g_baselineSamples2;         // per-tick P2 telemetry
inline int g_baselineEndTick = 0;

// Probing loop cursor & visual feedback
inline size_t g_curClick = 0;
inline int g_probeDir = -1;           // -1 = sweeping early, +1 = sweeping late
inline int g_probeDelta = 0;          // 1..g_maxProbe
inline int g_curEarlyOk = 0;
inline int g_curLateOk = 0;
inline std::vector<InputCmd> g_probeInputs;
inline size_t g_probeCursor = 0;
inline std::vector<std::pair<float, float>> g_probePath;
inline float g_probeBoxX = 0.f, g_probeBoxY = 0.f;
inline bool g_probeHasBox = false;
inline bool g_probeBoxOk = true;
inline std::chrono::steady_clock::time_point g_probeT0{};
inline int g_probeDoneClicks = 0;
inline int g_curCpIdx = -2;   // cached verified checkpoint index for current click (-1 = tick 0, -2 = unset)

// Closed-loop flight recovery pilot state (Tier 2 probes in Ship/Wave/UFO/Swing)
inline bool g_recoveryMode = false;
inline bool g_recoveryP2 = false;
inline int g_recLock1Start = 0;
inline int g_recLock1End = -1;
inline bool g_recLock1Down = false;
inline int g_recLock2Start = 0;
inline int g_recLock2End = -1;
inline bool g_recLock2Down = false;
inline int g_recoveryCurDown[2] = {0, 0};
inline int g_recoveryLastTapTick = -100;

// Viewing replay state (ding dedup + cached HUD state)
inline int g_lastDingTick = -1;
inline int g_lastDingClickIdx = -1;
inline size_t g_drawnForCount = static_cast<size_t>(-1);
inline const void* g_drawnForLayer = nullptr;

inline bool isActive() { return g_mode != Mode::Off; }
inline bool isBaseline() { return g_mode == Mode::CountingBaseline; }
inline bool isProbing() { return g_mode == Mode::CountingProbe; }
inline bool isCounting() { return g_mode == Mode::CountingBaseline || g_mode == Mode::CountingProbe; }
inline bool isViewing() { return g_mode == Mode::Viewing; }
inline bool hideItermapTrajectory() { return isActive() && (!isViewing() || !g_showTrajectory); }

inline uint8_t playerModeCode(PlayerObject* p) {
    if (!p) return 0;
    if (p->m_isShip) return 1;
    if (p->m_isBall) return 2;
    if (p->m_isBird) return 3;
    if (p->m_isDart) return 4;
    if (p->m_isRobot) return 5;
    if (p->m_isSpider) return 6;
    if (p->m_isSwing) return 7;
    return 0;
}
inline bool isFlightMode(uint8_t m) { return m == 1 || m == 3 || m == 4 || m == 7; }

inline void releaseCheckpoints() {
    for (auto& r : g_cps) {
        if (r && r->cp) {
            r->cp->release();
            r->cp = nullptr;
        }
    }
    g_cps.clear();
}

inline void clearWorldNodes(PlayLayer* pl) {
    if (!pl || !pl->m_objectLayer) return;
    pl->m_objectLayer->removeChildByTag(kProbeWorldTag);
    pl->m_objectLayer->removeChildByTag(kViewWorldTag);
    pl->m_objectLayer->removeChildByTag(kViewLabelsTag);
}

inline void clearSceneOverlays() {
    auto* pl = PlayLayer::get();
    if (pl) clearWorldNodes(pl);
    auto* parent = pl ? pl->getParent() : nullptr;
    if (!parent) return;
    for (int i = 0; i < 8; ++i) parent->removeChildByTag(kHudChartTag + i);
    parent->removeChildByTag(kHudLastTag);
    parent->removeChildByTag(kHudLastTag + 1);
    parent->removeChildByTag(kHudPrecTag);
    parent->removeChildByTag(kHudStatusTag);
    parent->removeChildByTag(kHudStatusTag + 1);
    parent->removeChildByTag(kHudStatusTag + 2);
}

inline void reset() {
    clearSceneOverlays();
    releaseCheckpoints();
    g_mode = Mode::Off;
    g_noKill = false;
    g_died = false;
    g_restoring = false;
    g_probingStep = false;
    g_earlyAbort = false;
    g_solPath.clear();
    g_levelId = 0;
    g_cutoffTick = -1;
    g_cutoffX = -1.f;
    g_stopPct = 0.f;
    g_twoPlayer = false;
    g_rangeStartIdx = -1;
    g_rangeEndIdx = -1;
    g_rangeStartX = -1.f;
    g_rangeEndX = -1.f;
    g_rangeStartTick = -1;
    g_pendingStartSeek = false;
    g_file = CountFile{};
    g_sortedPlanInputs.clear();
    g_baselinePath.clear();
    g_baselinePath2.clear();
    g_baselineSamples.clear();
    g_baselineSamples2.clear();
    g_baselineEndTick = 0;
    g_curClick = 0;
    g_probeDir = -1;
    g_probeDelta = 0;
    g_curEarlyOk = 0;
    g_curLateOk = 0;
    g_probeInputs.clear();
    g_probeCursor = 0;
    g_probePath.clear();
    g_probeHasBox = false;
    g_probeDoneClicks = 0;
    g_curCpIdx = -2;
    g_recoveryMode = false;
    g_recoveryP2 = false;
    g_recLock1Start = 0;
    g_recLock1End = -1;
    g_recLock1Down = false;
    g_recLock2Start = 0;
    g_recLock2End = -1;
    g_recLock2Down = false;
    g_recoveryCurDown[0] = 0;
    g_recoveryCurDown[1] = 0;
    g_recoveryLastTapTick = -100;
    g_lastDingTick = -1;
    g_lastDingClickIdx = -1;
    g_drawnForCount = static_cast<size_t>(-1);
    g_drawnForLayer = nullptr;
}

inline void buildClicksFromPlan(const std::vector<InputCmd>& plan, bool includeReleases, std::vector<ClickWindow>& out) {
    out.clear();
    struct Span { int press; int release; };
    std::vector<Span> spans[2];
    bool down[2] = {false, false};
    for (const auto& cmd : plan) {
        const int p = cmd.p2 ? 1 : 0;
        if (cmd.down && !down[p]) {
            down[p] = true;
            spans[p].push_back({cmd.step, INT_MAX});
        } else if (!cmd.down && down[p]) {
            down[p] = false;
            if (!spans[p].empty()) spans[p].back().release = cmd.step;
        }
    }
    for (int p = 0; p < 2; ++p) {
        const bool isP2 = (p == 1);
        for (size_t j = 0; j < spans[p].size(); ++j) {
            const int nextPress = (j + 1 < spans[p].size()) ? spans[p][j + 1].press : INT_MAX;
            const int prevBound = (j == 0) ? 0
                : (spans[p][j - 1].release < INT_MAX ? spans[p][j - 1].release + 1 : spans[p][j - 1].press + 1);

            ClickWindow cw;
            cw.pressTick = spans[p][j].press;
            cw.releaseTick = (spans[p][j].release < INT_MAX) ? spans[p][j].release : spans[p][j].press;
            cw.isRelease = false;
            cw.isP2 = isP2;
            cw.prevBoundTick = prevBound;
            cw.nextPressTick = nextPress;
            out.push_back(cw);

            if (includeReleases && spans[p][j].release < INT_MAX) {
                ClickWindow rel;
                rel.pressTick = spans[p][j].release;
                rel.releaseTick = spans[p][j].release;
                rel.isRelease = true;
                rel.isP2 = isP2;
                rel.prevBoundTick = spans[p][j].press + 1;
                rel.nextPressTick = nextPress;
                out.push_back(rel);
            }
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const ClickWindow& a, const ClickWindow& b) {
        if (a.pressTick != b.pressTick) return a.pressTick < b.pressTick;
        if (a.isP2 != b.isP2) return !a.isP2 && b.isP2;
        return !a.isRelease && b.isRelease;
    });
    for (size_t i = 0; i < out.size(); ++i) {
        out[i].index = static_cast<int>(i);
    }
}

inline std::string resolveDingPath() {
    static std::string s_path;
    static bool s_checked = false;
    if (!s_checked) {
        s_checked = true;
        const std::filesystem::path dir(geode::Mod::get()->getResourcesDir().string());
        std::error_code ec;
        if (std::filesystem::exists(dir / "ding.wav", ec)) {
            s_path = (dir / "ding.wav").string();
        } else if (std::filesystem::exists(dir / "ding.mp3", ec)) {
            s_path = (dir / "ding.mp3").string();
        }
    }
    return s_path;
}

inline void preloadDing() {
    if (!g_dingEnabled) return;
    const std::string& p = resolveDingPath();
    if (p.empty()) return;
    if (auto* eng = FMODAudioEngine::sharedEngine()) {
        eng->preloadEffect(p);
    }
}

inline bool startCounting(int levelId, const std::string& solPath, const std::vector<InputCmd>& plan,
                          bool countReleases, int maxHudWin, bool dingOn,
                          int rangeStartIdx, int rangeEndIdx, float rangeStartX, float rangeEndX) {
    reset();
    g_levelId = levelId;
    g_solPath = solPath;
    g_countReleases = countReleases;
    g_maxHudWin = std::clamp(maxHudWin, 5, 15);
    g_maxProbe = std::clamp(std::max(10, g_maxHudWin), 10, 15);
    g_dingEnabled = dingOn;
    g_showTrajectory = g_uiCountTrajectory;
    g_rangeStartIdx = rangeStartIdx;
    g_rangeEndIdx = rangeEndIdx;
    g_rangeStartX = rangeStartX;
    g_rangeEndX = rangeEndX;
    g_rangeStartTick = (rangeStartX > 0.f) ? -1 : 0;
    buildClicksFromPlan(plan, countReleases, g_file.clicks);
    g_file.summary.totalClicks = static_cast<int>(g_file.clicks.size());
    g_file.summary.maxWinUsed = g_maxHudWin;
    g_file.summary.rangePartial = (rangeStartIdx >= 0 || rangeEndIdx >= 0);
    g_file.summary.rangeStartIdx = rangeStartIdx;
    g_file.summary.rangeEndIdx = rangeEndIdx;
    g_file.summary.rangeStartX = rangeStartX;
    g_file.summary.rangeEndX = rangeEndX;
    if (g_file.clicks.empty()) {
        // Still allow baseline + finish with 0 clicks
        g_file.summary.hardness = 1;
        g_file.summary.precisionSigma = 0.0;
    }
    g_mode = Mode::CountingBaseline;
    return true;
}

inline bool startViewing(int levelId, const std::string& solPath, const CountFile& cf,
                         int maxHudWin, bool dingOn) {
    reset();
    g_levelId = levelId;
    g_solPath = solPath;
    g_file = cf;
    g_maxHudWin = std::clamp(maxHudWin, 5, 15);
    g_dingEnabled = dingOn;
    g_showTrajectory = g_uiCountTrajectory;
    // Recompute progressive precision / bins dynamically for current maxHudWin preference
    recomputeSummary(g_file, g_maxHudWin);
    if (g_file.summary.earlyExit && g_file.summary.stopTick > 0) {
        g_cutoffTick = g_file.summary.stopTick;
        g_cutoffX = g_file.summary.stopX;
        g_stopPct = g_file.summary.stopPct;
    } else if (g_file.summary.rangeEndTick > 0) {
        g_cutoffTick = g_file.summary.rangeEndTick;
        g_cutoffX = g_file.summary.rangeEndX;
    }
    g_pendingStartSeek = (g_file.summary.rangeStartTick > 36);
    g_mode = Mode::Viewing;
    preloadDing();
    return true;
}

inline void requestEarlyAbort() {
    if (isCounting()) g_earlyAbort = true;
}

// Called every tick during Phase A baseline replay before advancing.
inline void recordBaselineTick(int tick, PlayerObject* p, PlayerObject* p2 = nullptr) {
    if (g_mode != Mode::CountingBaseline || !p) return;
    const float px = p->getPositionX();
    const float py = p->getPositionY();
    if (g_rangeStartX > 0.f && g_rangeStartTick < 0) {
        if ((g_cfg.partialRange && g_cfg.startPosIdx >= 0 && g_rangeStartIdx == g_cfg.startPosIdx)
            || px >= g_rangeStartX - 2.f) {
            g_rangeStartTick = tick;
        }
    }
    if (tick >= 0 && (tick % 4 == 0)) {
        if (g_baselinePath.empty() || g_baselinePath.size() < 200000) {
            g_baselinePath.emplace_back(px, py);
        }
        if (p2 && (g_baselinePath2.empty() || g_baselinePath2.size() < 200000)) {
            g_baselinePath2.emplace_back(p2->getPositionX(), p2->getPositionY());
        }
    }
    auto captureSample = [](std::vector<BaselineSample>& samples, int t, PlayerObject* pl) {
        if (!pl || t < 0 || t >= 2000000) return;
        if (static_cast<size_t>(t) >= samples.size()) {
            samples.resize(static_cast<size_t>(t) + 1);
        }
        auto& bs = samples[t];
        bs.y = pl->getPositionY();
        bs.vy = static_cast<float>(pl->m_yVelocity);
        bs.mode = playerModeCode(pl);
        bs.upsideDown = pl->m_isUpsideDown;
        bs.onGround = pl->m_isOnGround;
    };
    captureSample(g_baselineSamples, tick, p);
    if (p2) captureSample(g_baselineSamples2, tick, p2);

    // Latch exact world positions at each click's pressTick (per player).
    auto it = std::lower_bound(g_file.clicks.begin(), g_file.clicks.end(), tick,
                               [](const ClickWindow& c, int t) { return c.pressTick < t; });
    for (; it != g_file.clicks.end() && it->pressTick == tick; ++it) {
        PlayerObject* target = (it->isP2 && p2) ? p2 : p;
        it->x = target->getPositionX();
        it->y = target->getPositionY();
    }
}

inline void onBaselineComplete(int endTick, float endPct, bool twoPlayerLevel = false) {
    if (g_mode != Mode::CountingBaseline) return;
    g_baselineEndTick = std::max(1, endTick);
    g_stopPct = endPct;
    g_twoPlayer = twoPlayerLevel;
    const bool hasStartBound = (g_rangeStartX > 0.f);
    std::vector<ClickWindow> kept;
    kept.reserve(g_file.clicks.size());
    for (auto& c : g_file.clicks) {
        if (c.isP2 && !twoPlayerLevel) continue;
        if (c.pressTick > g_baselineEndTick) continue;
        if (hasStartBound && (g_rangeStartTick < 0 || c.pressTick < g_rangeStartTick)) continue;
        if (!c.isRelease && c.releaseTick < c.pressTick) c.releaseTick = g_baselineEndTick;
        if (c.nextPressTick > g_baselineEndTick) c.nextPressTick = g_baselineEndTick;
        c.index = static_cast<int>(kept.size());
        kept.push_back(c);
    }
    g_file.clicks = std::move(kept);
    g_sortedPlanInputs.clear();
    g_sortedPlanInputs.reserve(g_cfg.inputs.size());
    for (const auto& cmd : g_cfg.inputs) {
        if (cmd.p2 && !twoPlayerLevel) continue;
        g_sortedPlanInputs.push_back(cmd);
    }
    std::stable_sort(g_sortedPlanInputs.begin(), g_sortedPlanInputs.end(),
                     [](const InputCmd& a, const InputCmd& b) {
                         if (a.step != b.step) return a.step < b.step;
                         return !a.p2 && b.p2;
                     });
    g_file.summary.totalClicks = static_cast<int>(g_file.clicks.size());
    g_file.summary.rangePartial = (g_rangeStartIdx >= 0 || g_rangeEndIdx >= 0);
    g_file.summary.rangeStartIdx = g_rangeStartIdx;
    g_file.summary.rangeEndIdx = g_rangeEndIdx;
    g_file.summary.rangeStartX = g_rangeStartX;
    g_file.summary.rangeEndX = g_rangeEndX;
    g_file.summary.rangeStartTick = (hasStartBound && g_rangeStartTick > 0) ? g_rangeStartTick : 0;
    g_file.summary.rangeEndTick = (g_rangeEndX > 0.f) ? g_baselineEndTick : 0;
    g_curClick = 0;
    g_probeDir = -1;
    g_probeDelta = 0;
    g_curEarlyOk = 0;
    g_curLateOk = 0;
    g_probeDoneClicks = 0;
    g_probeT0 = std::chrono::steady_clock::now();
    g_mode = Mode::CountingProbe;
}

inline void playDingForWindow(int w) {
    if (!g_dingEnabled || ::audio::silent() || ::audio::effectsMuted()) return;
    const std::string& s_path = resolveDingPath();
    if (s_path.empty()) return;
    if (auto* eng = FMODAudioEngine::sharedEngine()) {
        eng->playEffect(s_path, dingPitchForWindow(w), 1.f, 0.9f);
    }
}

inline void onReplayTick(int tick) {
    if (g_mode != Mode::Viewing) return;
    if (tick < g_lastDingTick) {
        // Level restarted or scrubbed backwards: reset audio trigger cursor and fall through.
        g_lastDingClickIdx = -1;
    }
    if (::audio::silent() || ::audio::effectsMuted()) {
        g_lastDingTick = tick;
        return;
    }
    for (size_t i = static_cast<size_t>(g_lastDingClickIdx + 1); i < g_file.clicks.size(); ++i) {
        const auto& c = g_file.clicks[i];
        if (c.pressTick > tick) break;
        g_lastDingClickIdx = static_cast<int>(i);
        // Only ring on tight windows (<= maxHudWin) and skip backlog jumps if seeking forward many ticks.
        if (c.window >= 1 && c.window <= g_maxHudWin && (tick - c.pressTick) <= 12) {
            playDingForWindow(c.window);
        }
    }
    g_lastDingTick = tick;
}

inline void feedProbeInputs(GJBaseGameLayer* gl, int tick) {
    if (!gl || !g_probingStep) return;
    while (g_probeCursor < g_probeInputs.size() && g_probeInputs[g_probeCursor].step <= tick) {
        const auto& in = g_probeInputs[g_probeCursor];
        if (!in.p2 || g_twoPlayer) {
            g_injecting = true;
            gl->handleButton(in.down, 1, !in.p2);
            g_injecting = false;
            g_recoveryCurDown[in.p2 ? 1 : 0] = in.down ? 1 : 0;
        }
        ++g_probeCursor;
    }
}

// Closed-loop flight recovery pilot: obeys committed shift window strictly first, then
// steers Ship/Wave/UFO/Swing back toward the recorded baseline corridor (for P1 or P2),
// while continuing to feed scheduled inputs for the partner player in 2-player mode.
inline void feedRecoveryInput(GJBaseGameLayer* gl, PlayerObject* p1, PlayerObject* p2, int tick) {
    if (!gl || !p1 || !g_probingStep) return;
    if (tick < g_recLock1Start) {
        feedProbeInputs(gl, tick);
        return;
    }
    const bool recP2 = g_recoveryP2 && g_twoPlayer && p2;
    PlayerObject* p = recP2 ? p2 : p1;
    const auto& samples = (recP2 && !g_baselineSamples2.empty()) ? g_baselineSamples2 : g_baselineSamples;
    const int pSlot = recP2 ? 1 : 0;
    const uint8_t m = playerModeCode(p);
    const bool locked = (tick <= g_recLock1End) || (g_recLock2End >= 0 && tick <= g_recLock2End);
    const bool inFlight = locked || isFlightMode(m);

    auto applyDownSlot = [&](int slot, bool down) {
        if ((g_recoveryCurDown[slot] != 0) != down) {
            g_injecting = true;
            gl->handleButton(down, 1, slot == 0);
            g_injecting = false;
            g_recoveryCurDown[slot] = down ? 1 : 0;
        }
    };

    // Always keep partner player's baseline inputs synchronized; also drain stale edges for the
    // recovering player while the closed-loop pilot owns it, or feed them once back on ground modes.
    while (g_probeCursor < g_probeInputs.size() && g_probeInputs[g_probeCursor].step <= tick) {
        const auto& in = g_probeInputs[g_probeCursor];
        if (in.p2 != recP2) {
            if (!in.p2 || g_twoPlayer) {
                applyDownSlot(in.p2 ? 1 : 0, in.down);
            }
        } else if (!inFlight && in.step == tick) {
            applyDownSlot(pSlot, in.down);
        }
        ++g_probeCursor;
    }

    if (tick <= g_recLock1End) {
        applyDownSlot(pSlot, g_recLock1Down);
        return;
    }
    if (g_recLock2End >= 0 && tick <= g_recLock2End) {
        applyDownSlot(pSlot, g_recLock2Down);
        return;
    }
    if (!isFlightMode(m) || samples.empty()) return;

    const int idx = std::clamp(tick, 0, static_cast<int>(samples.size()) - 1);
    const BaselineSample& target = samples[idx];
    const float y = p->getPositionY();
    const float vy = static_cast<float>(p->m_yVelocity);
    const float dir = p->m_isUpsideDown ? -1.f : 1.f;

    if (m == 4) {
        // Wave: tight proportional follower
        const float err = (target.y - y) * dir;
        if (err > 1.2f) applyDownSlot(pSlot, true);
        else if (err < -1.2f) applyDownSlot(pSlot, false);
    } else if (m == 1) {
        // Ship: PD velocity + height controller
        const float err = (target.y - y) * dir + 14.0f * (target.vy - vy) * dir;
        applyDownSlot(pSlot, err > 0.f);
    } else if (m == 7) {
        // Swing: toggle pulse when heading away from target height/velocity
        const float err = (target.y - y) * dir + 12.0f * (target.vy - vy) * dir;
        const bool wantTap = (err > 3.5f) && (tick - g_recoveryLastTapTick >= 4);
        if (wantTap) {
            g_recoveryLastTapTick = tick;
            applyDownSlot(pSlot, true);
        } else {
            applyDownSlot(pSlot, false);
        }
    } else if (m == 3) {
        // UFO: jump pulse when below corridor and not rising fast
        const float yErr = (target.y - y) * dir;
        const float vyErr = (target.vy - vy) * dir;
        if (yErr > 4.5f && vyErr > -0.5f && (tick - g_recoveryLastTapTick >= 7)) {
            g_recoveryLastTapTick = tick;
            applyDownSlot(pSlot, true);
        } else {
            applyDownSlot(pSlot, false);
        }
    }
}

inline cocos2d::ccColor3B bucketColor3B(int win) {
    if (win <= 1) return {255, 65, 65};       // 1: red
    if (win == 2) return {255, 145, 60};      // 2: orange
    if (win == 3) return {255, 225, 80};      // 3: yellow
    if (win == 4) return {255, 255, 255};     // 4: white
    if (win <= 6) return {110, 245, 130};     // 5-6: green
    if (win <= 8) return {120, 215, 255};     // 7-8: cyan
    return {150, 175, 255};                   // 9-10+: periwinkle
}

inline cocos2d::ccColor4F bucketColor4F(int win, float alpha = 0.9f) {
    const auto c = bucketColor3B(win);
    return {c.r / 255.f, c.g / 255.f, c.b / 255.f, alpha};
}

inline cocos2d::CCLabelBMFont* ensureSceneLabel(cocos2d::CCNode* parent, int tag, float scale,
                                                cocos2d::CCPoint anchor, cocos2d::CCPoint pos,
                                                bool visible, int zOrder = 10000) {
    using namespace cocos2d;
    auto* lbl = geode::cast::typeinfo_cast<CCLabelBMFont*>(parent->getChildByTag(tag));
    if (!visible) {
        if (lbl) lbl->setVisible(false);
        return nullptr;
    }
    if (!lbl) {
        lbl = CCLabelBMFont::create("", "bigFont.fnt");
        lbl->setTag(tag);
        parent->addChild(lbl, zOrder);
    }
    lbl->setVisible(true);
    lbl->setScale(scale);
    lbl->setAnchorPoint(anchor);
    lbl->setPosition(pos);
    return lbl;
}

// Draws world-space probe trajectory + replay circles/numbers AND screen-space charts/precision.
inline void updateOverlay(cocos2d::CCNode* sceneParent, PlayLayer* pl, float leftTopY) {
    using namespace cocos2d;
    if (!sceneParent || !isActive()) return;
    const auto winSize = CCDirector::sharedDirector()->getWinSize();

    // Determine how many clicks have completed/passed up to current playback tick.
    const size_t activeCount = isViewing()
        ? [&]() {
              size_t n = 0;
              for (const auto& c : g_file.clicks) {
                  if (c.pressTick <= g_tick) ++n;
                  else break;
              }
              return n;
          }()
        : g_curClick;

    // Tally NaN GD buckets over clicks[0..activeCount)
    int b9 = 0, b7 = 0, b5 = 0, b4 = 0, b3 = 0, b2 = 0, b1 = 0;
    int lastWin = 0;
    double lastPrec = 0.0;
    for (size_t i = 0; i < activeCount && i < g_file.clicks.size(); ++i) {
        const auto& c = g_file.clicks[i];
        lastPrec = c.progPrecision;
        if (c.window < 1 || c.window > g_maxHudWin) continue;
        lastWin = c.window;
        if (c.window == 1) ++b1;
        else if (c.window == 2) ++b2;
        else if (c.window == 3) ++b3;
        else if (c.window == 4) ++b4;
        else if (c.window <= 6) ++b5;
        else if (c.window <= 8) ++b7;
        else ++b9;
    }

    // 1. Top-left chart rows (visible in CountingProbe and Viewing)
    const bool showChart = isProbing() || isViewing();
    const char* topLabel = (g_maxHudWin > 10) ? nullptr : "9-10";
    char topDyn[16];
    if (!topLabel) {
        std::snprintf(topDyn, sizeof(topDyn), "9-%d", g_maxHudWin);
        topLabel = topDyn;
    }
    struct RowDef { const char* name; int count; ccColor3B col; };
    const RowDef rows[7] = {
        {topLabel, b9, {150, 175, 255}},
        {"7-8",    b7, {120, 215, 255}},
        {"5-6",    b5, {110, 245, 130}},
        {"4",      b4, {255, 255, 255}},
        {"3",      b3, {255, 225, 80}},
        {"2",      b2, {255, 145, 60}},
        {"1",      b1, {255, 65, 65}}
    };
    float chartY = std::min(leftTopY - 6.f, winSize.height - 26.f);
    for (int i = 0; i < 7; ++i) {
        auto* lbl = ensureSceneLabel(sceneParent, kHudChartTag + i, 0.42f, ccp(0.f, 1.f),
                                     ccp(10.f, chartY - i * 15.f), showChart);
        if (lbl) {
            char buf[40];
            std::snprintf(buf, sizeof(buf), "%s: %d", rows[i].name, rows[i].count);
            if (std::string_view(lbl->getString()) != buf) lbl->setString(buf);
            lbl->setColor(rows[i].col);
        }
    }

    // 2. Top-right <W> FRAMES / <ms> MS (visible when a tight click was passed in Viewing)
    const bool showLast = isViewing() && lastWin > 0;
    auto* fLbl = ensureSceneLabel(sceneParent, kHudLastTag, 0.45f, ccp(1.f, 1.f),
                                  ccp(winSize.width - 10.f, winSize.height - 12.f), showLast);
    auto* mLbl = ensureSceneLabel(sceneParent, kHudLastTag + 1, 0.42f, ccp(1.f, 1.f),
                                  ccp(winSize.width - 10.f, winSize.height - 28.f), showLast);
    if (showLast && fLbl && mLbl) {
        char fBuf[32], mBuf[32];
        std::snprintf(fBuf, sizeof(fBuf), "%d FRAME%s", lastWin, lastWin == 1 ? "" : "S");
        const double ms = static_cast<double>(lastWin) * 1000.0 / 240.0;
        std::snprintf(mBuf, sizeof(mBuf), "%.2f MS", ms);
        if (std::string_view(fLbl->getString()) != fBuf) fLbl->setString(fBuf);
        if (std::string_view(mLbl->getString()) != mBuf) mLbl->setString(mBuf);
        const auto col = bucketColor3B(lastWin);
        fLbl->setColor(col);
        mLbl->setColor(col);
    }

    // 3. Bottom-left NaNDL Precision readout (XX.XX)
    auto* pLbl = ensureSceneLabel(sceneParent, kHudPrecTag, 0.65f, ccp(0.f, 0.f),
                                  ccp(12.f, 12.f), isViewing());
    if (pLbl) {
        char pBuf[32];
        std::snprintf(pBuf, sizeof(pBuf), "%.2f", lastPrec);
        if (std::string_view(pLbl->getString()) != pBuf) pLbl->setString(pBuf);
        pLbl->setColor({255, 255, 255});
    }

    // 4. Center-bottom live counting progress & ETA
    const bool countingUi = isCounting();
    auto* sLbl = ensureSceneLabel(sceneParent, kHudStatusTag, 0.56f, ccp(0.5f, 0.f),
                                  ccp(winSize.width * 0.5f, 44.f), countingUi);
    auto* eLbl = ensureSceneLabel(sceneParent, kHudStatusTag + 1, 0.48f, ccp(0.5f, 0.f),
                                  ccp(winSize.width * 0.5f, 22.f), countingUi);
    auto* hLbl = ensureSceneLabel(sceneParent, kHudStatusTag + 2, 0.38f, ccp(0.5f, 0.f),
                                  ccp(winSize.width * 0.5f, 68.f),
                                  countingUi && g_saveQuitHoldRem >= 0.0);
    if (countingUi && sLbl && eLbl) {
        if (isBaseline()) {
            const float pct = pl ? pl->getCurrentPercent() : 0.f;
            char sBuf[64];
            std::snprintf(sBuf, sizeof(sBuf), "VERIFYING REPLAY.. %.0f%%", pct);
            sLbl->setString(sBuf);
            eLbl->setString("Collecting checkpoints...");
        } else {
            const size_t total = g_file.clicks.size();
            const size_t done = std::min(g_curClick + 1, total);
            char sBuf[64];
            std::snprintf(sBuf, sizeof(sBuf), "COUNTING.. %zu/%zu", done, total);
            sLbl->setString(sBuf);
            const double elapsedSec = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - g_probeT0).count();
            if (g_probeDoneClicks > 0 && elapsedSec > 0.05) {
                const double rate = elapsedSec / static_cast<double>(g_probeDoneClicks);
                const size_t rem = (total > g_curClick) ? (total - g_curClick) : 0;
                const int eta = std::max(0, static_cast<int>(std::llround(rate * static_cast<double>(rem))));
                char eBuf[64];
                if (eta >= 60) std::snprintf(eBuf, sizeof(eBuf), "ETA ~%dm %ds", eta / 60, eta % 60);
                else std::snprintf(eBuf, sizeof(eBuf), "ETA ~%ds", eta);
                eLbl->setString(eBuf);
            } else {
                eLbl->setString("ETA calculating...");
            }
        }
        if (hLbl) {
            char hBuf[64];
            std::snprintf(hBuf, sizeof(hBuf), "HOLD RCTRL TO STOP & REPLAY: %.1fs", g_saveQuitHoldRem);
            hLbl->setString(hBuf);
            hLbl->setColor({255, 225, 70});
        }
    }

    // 5. World-space overlays on PlayLayer::m_objectLayer
    if (!pl || !pl->m_objectLayer) return;

    // 5a. Probe trajectory & blue hitbox box during CountingProbe
    if (isProbing()) {
        auto* dn = geode::cast::typeinfo_cast<CCDrawNode*>(pl->m_objectLayer->getChildByTag(kProbeWorldTag));
        if (!dn) {
            dn = CCDrawNode::create();
            dn->setTag(kProbeWorldTag);
            pl->m_objectLayer->addChild(dn, 1 << 20);
        }
        dn->setVisible(true);
        dn->clear();
        // Local baseline path window around active click (uses P2 path when probing a P2 click)
        if (g_curClick < g_file.clicks.size()) {
            const auto& activeCw = g_file.clicks[g_curClick];
            const float cx = activeCw.x;
            const auto& bpath = (activeCw.isP2 && !g_baselinePath2.empty()) ? g_baselinePath2 : g_baselinePath;
            const ccColor4F baseCol{0.25f, 0.90f, 0.35f, 0.65f};
            for (size_t i = 1; i < bpath.size(); ++i) {
                if (bpath[i].first < cx - 360.f) continue;
                if (bpath[i - 1].first > cx + 520.f) break;
                dn->drawSegment(ccp(bpath[i - 1].first, bpath[i - 1].second),
                                ccp(bpath[i].first, bpath[i].second), 1.5f, baseCol);
            }
        }
        // Probe curve & blue hitbox square
        const ccColor4F probeCol = g_probeBoxOk ? ccColor4F{0.24f, 0.72f, 1.f, 0.95f}
                                                : ccColor4F{1.f, 0.32f, 0.32f, 0.95f};
        for (size_t i = 1; i < g_probePath.size(); ++i) {
            dn->drawSegment(ccp(g_probePath[i - 1].first, g_probePath[i - 1].second),
                            ccp(g_probePath[i].first, g_probePath[i].second), 1.8f, probeCol);
        }
        if (g_probeHasBox) {
            const float r = 15.f;
            CCPoint v[4] = {
                ccp(g_probeBoxX - r, g_probeBoxY - r),
                ccp(g_probeBoxX + r, g_probeBoxY - r),
                ccp(g_probeBoxX + r, g_probeBoxY + r),
                ccp(g_probeBoxX - r, g_probeBoxY + r)
            };
            dn->drawPolygon(v, 4, {0.2f, 0.7f, 1.f, 0.18f}, 1.5f, {0.2f, 0.78f, 1.f, 0.98f});
        }
    } else if (auto* dn = pl->m_objectLayer->getChildByTag(kProbeWorldTag)) {
        dn->setVisible(false);
    }

    // 5b. Replay Count in-world circles & window numbers (cached by last drawn click index)
    if (isViewing()) {
        auto* dn = geode::cast::typeinfo_cast<CCDrawNode*>(pl->m_objectLayer->getChildByTag(kViewWorldTag));
        if (!dn) {
            dn = CCDrawNode::create();
            dn->setTag(kViewWorldTag);
            pl->m_objectLayer->addChild(dn, (1 << 20) - 1);
        }
        auto* lblRoot = pl->m_objectLayer->getChildByTag(kViewLabelsTag);
        if (!lblRoot) {
            lblRoot = CCNode::create();
            lblRoot->setTag(kViewLabelsTag);
            pl->m_objectLayer->addChild(lblRoot, 1 << 20);
        }
        dn->setVisible(true);
        lblRoot->setVisible(true);

        if (g_drawnForLayer != pl || g_drawnForCount != activeCount) {
            g_drawnForLayer = pl;
            g_drawnForCount = activeCount;
            dn->clear();
            auto* children = lblRoot->getChildren();
            size_t poolIdx = 0;
            constexpr int kSegs = 36;
            constexpr float kRad = 11.f;
            for (size_t i = 0; i < activeCount && i < g_file.clicks.size(); ++i) {
                const auto& c = g_file.clicks[i];
                if (c.window < 1 || c.window > g_maxHudWin) continue;
                const ccColor4F col = bucketColor4F(c.window, 0.98f);
                const ccColor4F outerDark{0.f, 0.f, 0.f, 0.90f};
                const ccColor4F innerDark{0.f, 0.f, 0.f, 0.78f};
                CCPoint poly[kSegs];
                for (int s = 0; s < kSegs; ++s) {
                    const float a = 6.2831853f * s / kSegs;
                    poly[s] = ccp(c.x + std::cos(a) * kRad, c.y + std::sin(a) * kRad);
                }
                // Pass 1: crisp outer black outline
                for (int s = 0; s < kSegs; ++s) {
                    dn->drawSegment(poly[s], poly[(s + 1) % kSegs], 2.4f, outerDark);
                }
                // Pass 2: smooth solid colored ring on top (no zebra striping)
                for (int s = 0; s < kSegs; ++s) {
                    dn->drawSegment(poly[s], poly[(s + 1) % kSegs], 1.45f, col);
                }
                // Pass 3: crisp inner hairline black border
                const float rIn = kRad - 1.55f;
                for (int s = 0; s < kSegs; ++s) {
                    const float a0 = 6.2831853f * s / kSegs;
                    const float a1 = 6.2831853f * (s + 1) / kSegs;
                    dn->drawSegment(ccp(c.x + std::cos(a0) * rIn, c.y + std::sin(a0) * rIn),
                                    ccp(c.x + std::cos(a1) * rIn, c.y + std::sin(a1) * rIn),
                                    0.65f, innerDark);
                }
                CCLabelBMFont* nLbl = nullptr;
                if (children && poolIdx < static_cast<size_t>(children->count())) {
                    nLbl = geode::cast::typeinfo_cast<CCLabelBMFont*>(children->objectAtIndex(poolIdx));
                }
                if (!nLbl) {
                    nLbl = CCLabelBMFont::create("", "bigFont.fnt");
                    nLbl->setAnchorPoint({0.f, 0.5f});
                    lblRoot->addChild(nLbl);
                }
                nLbl->setScale(0.34f);
                char wBuf[16];
                std::snprintf(wBuf, sizeof(wBuf), "%d", c.window);
                nLbl->setString(wBuf);
                nLbl->setColor(bucketColor3B(c.window));
                nLbl->setPosition(ccp(c.x + kRad + 3.5f, c.y));
                nLbl->setVisible(true);
                ++poolIdx;
            }
            if (children) {
                for (size_t k = poolIdx; k < static_cast<size_t>(children->count()); ++k) {
                    if (auto* unused = geode::cast::typeinfo_cast<CCNode*>(children->objectAtIndex(k))) {
                        unused->setVisible(false);
                    }
                }
            }
        }
    } else {
        if (auto* dn = pl->m_objectLayer->getChildByTag(kViewWorldTag)) dn->setVisible(false);
        if (auto* lr = pl->m_objectLayer->getChildByTag(kViewLabelsTag)) lr->setVisible(false);
    }
}

static const bool s_regHooks = (
    p1::g_frameCountResetHook = &reset,
    p1::g_frameCountStartHook = &startCounting,
    p1::g_frameCountViewHook = &startViewing,
    p1::g_frameCountCountingHook = &isCounting,
    p1::g_frameCountViewingHook = &isViewing,
    p1::g_frameCountAbortHook = &requestEarlyAbort,
    p1::g_frameCountHideItermapHook = &hideItermapTrajectory,
    true
);

}  // namespace framecount
}  // namespace p1
