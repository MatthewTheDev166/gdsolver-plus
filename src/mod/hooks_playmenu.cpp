// The play menu: the popup a level's play button opens, where the session's mode is chosen.
#include "mod/playlayer_helpers.hpp"
#include "mod/level_warnings.hpp"
#include "mod/window_guard.hpp"
#include "mod/gd_compat.hpp"
#include "mod/notify.hpp"
#include "mod/gdr2_export.hpp"
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/LevelPage.hpp>
#include <Geode/modify/EditLevelLayer.hpp>
#include <Geode/modify/CCMenuItemSpriteExtra.hpp>
#include <Geode/ui/Popup.hpp>
#ifdef GEODE_IS_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <shobjidl.h>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#endif
#include "mod/ui_popup.hpp"   // the layout helpers, and on 2.209 the popup base and the scroll window: see that file
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <string_view>

using namespace p1;
namespace ui = gdsolver::ui;

#if GEODE_COMP_GD_VERSION >= 22090 && !defined(GDSOLVER_GEODE6)
using PopupBase = ui::Popup;
#else
using PopupBase = geode::Popup;
#endif

// ---- The play menu ---------------------------------------------------------------------------
// Pressing a level's play button opens this instead of starting the level: the three modes side
// by side -- Normal (play it yourself), Replay (a stored solution) and Solve (solve it here) --
// the Coins switch under them, and Start. Start hands the press back to the game's own onPlay,
// so every check the game makes before a level starts (a song that is not downloaded, the
// object-count warning, ...) still happens, in the game's own words; and it arms the chosen mode
// for this level (g_uiArmedLevel), which PlayLayer::init reads and disarms.
//
// Three screens start a level, each with its own play button: the main-level wheel (LevelPage),
// the page of an online or downloaded level (LevelInfoLayer) and a locally saved one
// (EditLevelLayer). Each hook lets the press straight through when the game would not start a
// level from it anyway -- the early-outs its own onPlay takes, read in the 2.2081 binary -- so
// the menu never opens in front of a press that does nothing. A platformer level is let through
// as well: the solver does not play platformer mode, so there is nothing to choose.
namespace playmenu {

// Set while Start hands the press back, so the hook it goes through lets it pass.
inline bool g_passing = false;

// A session in progress is not interfered with: an autorun or a suite drives itself.
inline bool sessionBusy() { return g_started && !g_sessionOver; }

// A click on the play button opens the menu (the default). The setting "play-menu" is that; off, a click plays the level, as
// without the mod, and the menu opens on a hold instead (holdOpens, below): a way to the menu is always left, so the setting
// can be turned either way from the menu itself.
inline bool wanted() {
    if (g_passing || sessionBusy()) return false;
    return Mod::get()->getSettingValue<bool>("play-menu");
}
inline bool holdOpens() {
    if (g_passing || sessionBusy()) return false;
    return !Mod::get()->getSettingValue<bool>("play-menu");
}

// What the menu has to know about a level before it opens: whether the game will play it in
// platformer mode, and how many coins it has. Both come from the level string -- the header's
// kA22 is the mode setting the game plays by, and a coin is an object with ID 142 (secret) or
// 1329 (user), the two the solver collects (solver.hpp) -- so a local level is judged by what it
// is now rather than by fields its last save or the server filled in.
struct LevelFacts {
    bool platformer = false;
    int coins = 0;
    bool random = false;   // uses the game's random numbers (isRandomObject)
    // What the model cannot express (red) and whether it holds objects from 2.0 on (yellow,
    // custom levels only) -- see level_warnings.hpp.
    uint32_t unmodelled = 0;
    bool newer = false;
    int newest = 0;          // the newest version among them (22 = 2.2): Findings::newest
    bool official = false;   // a main level (GJLevelType::Main), where the yellow note is not shown
    std::string newerIds = "none";   // which objects from 2.0 on, for the log (newerSummary)
    // Reads the attempt count or keeps items across attempts, and the attempt pin is on
    // (cfg attemptone: every attempt is the first; or cfg attemptauto where only the count reaches play: every attempt
    // reads the same count): solved as one fixed attempt, a yellow note rather than a red one.
    bool attempts = false;
    // Two-player mode (header kA10): the second player is planned too, so it is a yellow note (the support is
    // experimental and a level whose press switches the other player's world is not solved), not a red one.
    bool twoPlayer = false;
    // Reads the attempt count or keeps items across attempts, but only what is shown depends on it
    // (levelwarn::attemptReachesPlay): no note, a line in the log.
    bool attemptShown = false;
    float maxX = 0.f;
    std::vector<float> startPosXs;
};

// The key's value in a "k,v,k,v" run, or empty.
inline std::string_view valueOf(std::string_view kv, std::string_view key) {
    size_t p = 0;
    while (p < kv.size()) {
        const size_t c1 = kv.find(',', p);
        if (c1 == std::string_view::npos) break;
        const size_t c2 = kv.find(',', c1 + 1);
        const size_t e = (c2 == std::string_view::npos) ? kv.size() : c2;
        if (kv.substr(p, c1 - p) == key) return kv.substr(c1 + 1, e - c1 - 1);
        if (c2 == std::string_view::npos) break;
        p = c2 + 1;
    }
    return {};
}

// Does this object make the level depend on GD's random numbers? A Random or Advanced Random
// trigger (1912, 2068) always does. An area or enter effect trigger (3006-3015, 3017-3021) does
// when any of its variances is set: the keys are the ones EnterEffectObject::getSaveString
// (0x496630) writes for the fields EnterEffectInstance::loadValuesFromObject (0x1387a0) copies
// into the variances areaenv reads -- 223 length, 221 offset, 253 offset y, 219 distance,
// 232 angle, 238 x move, 240 y move, 234 x scale, 236 y scale, 285 rotation. -99 is an edit
// trigger's "leave as it is". Checked on lv22: its Area Move writes 222,1500 and 223,500 (length
// 1500 +- 500) and its Edit Area Move 218,700 and 219,150 (distance 700 +- 150).
inline bool isRandomObject(std::string_view obj, std::string_view id) {
    if (id == "1912" || id == "2068") return true;
    int n = 0;
    for (char ch : id) {
        if (ch < '0' || ch > '9') return false;
        n = n * 10 + (ch - '0');
    }
    if (n < 3006 || n > 3021 || n == 3016) return false;
    for (std::string_view key : {"223", "221", "253", "219", "232", "238", "240", "234", "236",
                                 "285"}) {
        const auto v = valueOf(obj, key);
        if (!v.empty() && v != "0" && v != "-99") return true;
    }
    return false;
}

inline std::string decompressLevelString(GJGameLevel* level, bool mainLevel) {
    if (!level) return {};
    std::string s = mainLevel
        ? std::string(LocalLevelManager::sharedState()->getMainLevelString(
              level->m_levelID.value()))
        : std::string(level->m_levelString);
    // The main levels' files (Resources/levels/N.txt) begin with whitespace before the data --
    // Polargeist's with four spaces -- and a test for "H4sI" at position 0 left them compressed,
    // so every official level read as having no coins. Trim before looking.
    const size_t b = s.find_first_not_of(" \t\r\n");
    const size_t e = s.find_last_not_of(" \t\r\n");
    s = (b == std::string::npos) ? std::string() : s.substr(b, e - b + 1);
    return gdcompat::rawLevelString(std::move(s));    // the stored, compressed form: gzip ("H4sI") or zlib ("eJ", a level made before 2.0)
}

// Fallback for already-saved StartPos solutions whose .range lacks a PlayLayer::timeForPos-sampled
// startFrame: integrate GD's level speed timeline from x=0 to StartPos #startIdx.
inline long long estimateStartPosFrame(GJGameLevel* level, bool mainLevel, int startIdx) {
    if (startIdx < 0) return 0;
    const std::string s = decompressLevelString(level, mainLevel);
    if (s.empty() || s.find(';') == std::string::npos) return 0;
    const std::string_view all(s);
    const size_t head = all.find(';');
    const auto speedPxPerSecForId = [](int id) -> double {
        switch (id) {
            case 200: return 251.16;
            case 201: return 311.58;
            case 202: return 387.42;
            case 203: return 468.00;
            case 1334: return 576.00;
            default: return 311.58;
        }
    };
    static constexpr int kStartSpeed[] = {201, 200, 202, 203, 1334};
    int kA4 = 0;
    if (const auto sA4 = valueOf(all.substr(0, head), "kA4"); !sA4.empty()) {
        kA4 = std::atoi(std::string(sA4).c_str());
    }
    const double initSpeed = speedPxPerSecForId((kA4 >= 0 && kA4 < 5) ? kStartSpeed[kA4] : 201);

    std::vector<float> spXs;
    struct SpPortal { float x; double speed; bool checked; };
    std::vector<SpPortal> portals;
    bool anyChecked = false;
    for (size_t pos = head; pos != std::string_view::npos;) {
        const size_t end = all.find(';', pos + 1);
        const auto obj = all.substr(pos + 1, end == std::string_view::npos
                                                 ? std::string_view::npos : end - pos - 1);
        const auto id = valueOf(obj, "1");
        const auto xs = valueOf(obj, "2");
        if (!xs.empty()) {
            char* ep = nullptr;
            const float x = std::strtof(std::string(xs).c_str(), &ep);
            if (ep != nullptr && ep != xs.data() && std::isfinite(x)) {
                if (id == "31") {
                    spXs.push_back(x);
                } else if (id == "200" || id == "201" || id == "202" || id == "203" || id == "1334") {
                    const int pid = std::atoi(std::string(id).c_str());
                    const bool chk = (valueOf(obj, "13") == "1");
                    if (chk) anyChecked = true;
                    portals.push_back({x, speedPxPerSecForId(pid), chk});
                }
            }
        }
        pos = end;
    }
    std::sort(spXs.begin(), spXs.end());
    if (startIdx >= (int)spXs.size()) return 0;
    const float targetX = spXs[(size_t)startIdx];
    if (targetX <= 0.f) return 0;
    std::sort(portals.begin(), portals.end(), [](const SpPortal& a, const SpPortal& b) {
        return a.x < b.x;
    });
    double t = 0.0;
    double curX = 0.0;
    double curSpeed = initSpeed;
    for (const auto& p : portals) {
        if (anyChecked && !p.checked) continue;
        if (p.x > targetX) break;
        if (p.x > curX) {
            t += ((double)p.x - curX) / curSpeed;
            curX = (double)p.x;
        }
        curSpeed = p.speed;
    }
    if ((double)targetX > curX) t += ((double)targetX - curX) / curSpeed;
    return std::max(0LL, (long long)std::llround(t * 240.0));
}

inline LevelFacts readLevel(GJGameLevel* level, bool mainLevel) {
    LevelFacts f;
    f.official = level->m_levelType == GJLevelType::Main;
    // The main-level wheel builds its levels without their string (LevelSelectLayer::init asks
    // getMainLevel for none); LevelPage::playStep3 fetches it from LocalLevelManager just before
    // the level starts, and so does this.
    std::string s = decompressLevelString(level, mainLevel);
    if (s.empty() || s.find(';') == std::string::npos) {
        // No readable level string (or decompression left an unparsed blob): fall back to the fields.
        f.platformer = level->isPlatformer();
        f.twoPlayer = level->m_twoPlayerMode;
        f.coins = level->m_coins;
        return f;
    }
    const std::string_view all(s);
    const size_t head = all.find(';');
    f.platformer = valueOf(all.substr(0, head), "kA22") == "1" || level->isPlatformer();
    for (size_t pos = head; pos != std::string_view::npos;) {
        const size_t end = all.find(';', pos + 1);
        const auto obj = all.substr(pos + 1, end == std::string_view::npos
                                                 ? std::string_view::npos : end - pos - 1);
        const auto id = valueOf(obj, "1");
        if (id == "142" || id == "1329") ++f.coins;
        if (!f.random && isRandomObject(obj, id)) f.random = true;
        const auto xs = valueOf(obj, "2");
        if (!xs.empty()) {
            char* ep = nullptr;
            const float x = std::strtof(std::string(xs).c_str(), &ep);
            if (ep != nullptr && ep != xs.data() && std::isfinite(x)) {
                if (x > f.maxX) f.maxX = x;
                if (id == "31") f.startPosXs.push_back(x);
            }
        }
        pos = end;
    }
    std::sort(f.startPosXs.begin(), f.startPosXs.end());
    const auto w = levelwarn::scan(all, f.platformer);
    f.unmodelled = w.unmodelled;
    f.newer = w.newer;
    f.newest = w.newest;
    f.newerIds = levelwarn::newerSummary(w);
    f.attemptShown = w.attemptShown;
    if (f.unmodelled & levelwarn::kTwoPlayer) {
        f.unmodelled &= ~levelwarn::kTwoPlayer;
        f.twoPlayer = true;
    }
    if (level->m_twoPlayerMode) f.twoPlayer = true;
#ifdef GEODE_IS_WINDOWS
    // With the attempt pin (cfg attemptone, hooks_attempt.cpp) the model is no longer blind to such
    // a level: every attempt is its first. What it still cannot do -- a level that opens only after
    // dying -- is what the yellow note says.
    if (g_attemptOne && (f.unmodelled & levelwarn::kAttemptDependent)) {
        f.unmodelled &= ~levelwarn::kAttemptDependent;
        f.attempts = true;
    }
    // The attempt pin the mod puts on such a level by itself (cfg attemptauto, level_entry.hpp: the count reads 1 on every attempt, and
    // the shadow's Item Compare reads the same 1) is one fixed level while the bot drives it: the yellow note, as with attemptone. Where
    // the kept items reach play too (Findings::attemptKeeps) the pin also stops them being carried into the next attempt (T58,
    // g_attemptAutoKeeps), so that level is fixed too and goes yellow like the rest (it used to stay red).
    else if (g_attemptAuto && g_attemptCount < 0 && (f.unmodelled & levelwarn::kAttemptDependent)) {
        f.unmodelled &= ~levelwarn::kAttemptDependent;
        f.attempts = true;
    }
#endif
    return f;
}

inline const char* describe(int mode, bool coins) {
    switch (mode) {
        case UI_MODE_FWCOUNT:
            return coins ? "Measure per-click frame windows & hardness (coin route)."
                         : "Measure each click's frame window & level hardness.";
        case UI_MODE_REPLAY:
            return coins ? "Play back the stored coin solution for this level."
                         : "Play back the stored solution for this level.";
        case UI_MODE_SOLVE:
            return coins ? "Solve for the end and every coin here and now,\n"
                           "then play the solution through."
                         : "Solve the level here and now,\nthen play the solution through.";
        default:
            return "Play it yourself. The mod stays idle,\nand your progress records as usual.";
    }
}

inline const cocos2d::ccColor3B kWhite{255, 255, 255};
inline const cocos2d::ccColor3B kDim{110, 110, 110};
inline const cocos2d::ccColor3B kRefused{255, 140, 140};
// The notes under the Coins row: red for what the model cannot express, yellow for the newer
// objects it is still being measured against, and a plain blue for the random-number line, which
// states a fact rather than warning.
inline const cocos2d::ccColor3B kWarnRed{255, 100, 100};
inline const cocos2d::ccColor3B kWarnYellow{255, 215, 70};
inline const cocos2d::ccColor3B kInfoBlue{160, 205, 255};

// What each search choice is: the detail behind Options' (i) button, and the Solve menu's one line.
inline const char* describeSearch(int s) {
    switch (s) {
        case UI_SEARCH_BEAM:
            return "Experimental: keeps the best states each tick. More likely not to be solved. Follows coin routes.";
        case UI_SEARCH_MONTECARLO:
            return "Experimental: random playouts. More likely not to be solved. With Coins, or on a level with rotation, "
                   "control windows or item gates, it cannot follow the call and the DP answers it (the log says so).";
        default:
            return "The reachability DP, which the solver is built around.";
    }
}

// The saved Avoid glitches choice. It used to be a checkbox (the saved bool "play-glitch"): a saved on
// reads as "Glitches only", an off as "Off"; the new key ("play-glitch-mode") wins once there is one.
inline int savedGlitchMode() {
    const int m = Mod::get()->getSavedValue<int>("play-glitch-mode", -1);
    if (m >= 0) return std::clamp(m, 0, UI_GLITCH_COUNT - 1);
    return Mod::get()->getSavedValue<bool>("play-glitch", false) ? UI_GLITCH_ONLY : UI_GLITCH_OFF;
}

// What each Avoid glitches choice is: the detail behind Options' (i) button, and the Solve menu's one line.
inline const char* describeGlitch(int g) {
    switch (g) {
        case UI_GLITCH_ONLY:
            return "Drops the routes that need frame-level precision, the gaps no hand can thread. "
                   "The level may not be solved.";
        case UI_GLITCH_WAVE:
            return "Also keeps the wave's button changes no faster than a hand can, keeps the wave off the "
                   "terrain, and prefers fewer button changes and a line nearer the middle of its corridor. "
                   "Experimental: where no route keeps that, it is dropped for that stretch (and the screen "
                   "says so).";
        default:
            return "Search as usual.";
    }
}

inline const char* describeSecSolve(bool on) {
    return on ? "A wall only the game can search past is handed to the section search, which asks the game."
              : "Solve never hands a wall to the section search: a wall only the game can search past will not "
                "be solved.";
}

// The whole of an Options choice, every value with its name, one paragraph each, for its (i) button.
inline std::vector<std::string> glitchDetails() {
    std::vector<std::string> v;
    for (int g = 0; g < UI_GLITCH_COUNT; ++g)
        v.push_back(std::string(uiGlitchName(g)) + (g == UI_GLITCH_OFF ? " (default)" : "") + ": " + describeGlitch(g));
    return v;
}

inline std::vector<std::string> searchDetails() {
    std::vector<std::string> v;
    for (int i = 0; i < UI_SEARCH_COUNT; ++i)
        v.push_back(std::string(uiSearchName(i)) + (i == UI_SEARCH_DP ? " (default)" : "") + ": " + describeSearch(i));
    return v;
}

inline std::vector<std::string> holdPlayDetails() {
    return {"Unchecked (default): a click on a level's Play button opens this menu first.",
            "Checked: a click on Play starts the level at once, as without the mod, and the menu opens when the button is held "
            "(a ring fills around it). For when you mostly play the levels yourself."};
}

inline std::vector<std::string> replayStepDetails() {
    return {"On: the replay is advanced in fixed steps of 1/60 s. It no longer depends on the length of the frames. On a monitor faster than 60 Hz the motion looks like 60 fps.",
            "Off (default): the replay runs on the game's own frame time, as it does without the mod."};
}

inline std::vector<std::string> secSolveDetails() {
    return {std::string("On (default): ") + describeSecSolve(true), std::string("Off: ") + describeSecSolve(false)};
}

inline std::vector<std::string> partialRangeDetails() {
    return {"Off (default): solves and replays the full level from 0% to 100%, ignoring StartPos placements.",
            "On: lets you choose a StartPos (or Level Start) to start from and a later StartPos (or Level End) to stop at.",
            "Greyed out when the level has no StartPos objects."};
}

inline std::vector<std::string> startAtDetails() {
    return {"Where the solver and replay begin the run: Level Start (0%) or any StartPos sorted left to right.",
            "Only active when Partial range is checked."};
}

inline std::vector<std::string> finishAtDetails() {
    return {"Where the solver and replay finish: a StartPos strictly after Start at, or Level End (100%).",
            "Replaying a partial range stops (dies) once passing the Finish StartPos."};
}

inline std::vector<std::string> countReleasesDetails() {
    return {"Off (default): counts only press timings (clicks/taps).",
            "On: also measures release timings (useful for tight wave or ship holds)."};
}

inline std::vector<std::string> countDingDetails() {
    return {"On (default): plays a pitch-shifted bell ding on each tight click during Replay Count.",
            "Tighter frame windows play a deeper ding; wider windows play a higher ding."};
}

inline std::vector<std::string> countMaxWinDetails() {
    return {"Only inputs with a frame window up to this limit enter the chart, NaNDL Precision, world circles, and ding SFX.",
            "Default is 10 frames (matching NaN GD's 1..10 range)."};
}

// What an (i) button opens: the detail in a small popup whose text scrolls when it is longer than the
// window (the game's own alert grows with its text and runs off the screen on the longer ones).
// The geometry, all in the popup's own units (the numbers a port to other UI parts needs):
//   kW x kH            the frame;
//   kAreaW x kAreaH    the scrolling window, its left edge (kW - kAreaW) / 2 from the frame's, its bottom kAreaY above the frame's;
//   kBarW + kBarGap    the strip at the window's right edge that the text leaves free for the scrollbar: text wraps at
//                      kAreaW - kBarW - kBarGap, and the bar sits inside the window, its centre kBarW / 2 + 2 from the edge;
//   the bar is as tall as the window, and hidden when the text fits in it.
// Each paragraph is a label of its own, one line of kParaGap between them, so the gap is the same whatever the font does with a
// blank line. A label's wrap width is taken as given (it is not divided by the label's scale), so a scaled label is made
// with the width it should have on screen.
class InfoPopup : public PopupBase {
public:
    static InfoPopup* create(const char* title, const std::vector<std::string>& paragraphs) {
        auto* r = new InfoPopup();
        if (r->init(title, paragraphs)) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }

protected:
    static constexpr float kW = 340.f, kH = 236.f, kAreaW = 300.f, kAreaH = 150.f, kAreaY = 54.f;
    static constexpr float kBarW = 8.f, kBarGap = 8.f, kParaGap = 7.f, kScale = .7f;

    bool init(const char* title, const std::vector<std::string>& paragraphs) {
        using namespace cocos2d;
        if (!PopupBase::init(kW, kH)) return false;
        this->setID("play-menu-info"_spr);
        this->setTitle(title);
        const float wrapW = kAreaW - kBarW - kBarGap;
        std::vector<CCLabelBMFont*> labels;
        float textH = 0.f;
        for (const std::string& para : paragraphs) {
            auto* label = CCLabelBMFont::create(para.c_str(), "chatFont.fnt", wrapW, kCCTextAlignmentLeft);
            label->setScale(kScale);
            label->setAnchorPoint({0.f, 1.f});
            textH += ui::scaledContentHeight(label) + (labels.empty() ? 0.f : kParaGap);
            labels.push_back(label);
        }
        const float contentH = std::max(kAreaH, textH + 4.f);
        auto* scroll = ui::ScrollLayer::create(CCSize{kAreaW, kAreaH});
        m_scroll = scroll;
        scroll->m_contentLayer->setContentSize({kAreaW, contentH});
        float y = contentH;
        for (auto* label : labels) {
            label->setPosition({0.f, y});
            scroll->m_contentLayer->addChild(label);
            y -= ui::scaledContentHeight(label) + kParaGap;
        }
        scroll->scrollToTop();
        scroll->ignoreAnchorPointForPosition(true);
        scroll->setAnchorPoint({0.f, 0.f});
        scroll->setPosition({(kW - kAreaW) / 2.f, kAreaY});
        scroll->setID("info-scroll"_spr);
        m_mainLayer->addChild(scroll);
        if (contentH > kAreaH + .5f) {
            // The bar is centred on its position (the track is drawn about the layer's centre), and as tall as the window.
            auto* bar = ui::Scrollbar::create(scroll);
            bar->setPosition({(kW + kAreaW) / 2.f - kBarW / 2.f - 2.f, kAreaY + kAreaH / 2.f});
            bar->setID("info-scrollbar"_spr);
            m_mainLayer->addChild(bar);
        }

        auto* okSpr = ButtonSprite::create("OK", "goldFont.fnt", "GJ_button_01.png", .8f);
        auto* ok = CCMenuItemSpriteExtra::create(okSpr, this, menu_selector(InfoPopup::onOk));
        ok->setID("ok-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, ok, Anchor::Bottom, ccp(0, 26.f));
        return true;
    }

    ui::ScrollLayer* m_scroll = nullptr;

    void onOk(CCObject*) { this->onClose(nullptr); }

    void keyDown(cocos2d::enumKeyCodes key, double p1) override {
        if (key == cocos2d::enumKeyCodes::KEY_Enter) { onOk(nullptr); return; }
#if defined(GDSOLVER_GEODE6)
        if (m_scroll) {
            using K = cocos2d::enumKeyCodes;
            float dy = 0.f;
            if (key == K::KEY_Up) dy = -24.f;
            else if (key == K::KEY_Down) dy = 24.f;
            else if (key == K::KEY_PageUp) dy = -kAreaH;
            else if (key == K::KEY_PageDown) dy = kAreaH;
            if (dy != 0.f) {
                const float maxScroll = std::max(0.f, m_scroll->m_contentLayer->getScaledContentSize().height - kAreaH);
                m_scroll->scrollToFromTop(std::clamp(m_scroll->getScrollFromTop() + dy, 0.f, maxScroll));
                return;
            }
        }
#elif GEODE_COMP_GD_VERSION >= 22090
        // The text scrolls from the keyboard too (a touch drag is the other way).
        if (m_scroll) {
            using K = cocos2d::enumKeyCodes;
            if (key == K::KEY_Up) { m_scroll->scrollBy(-24.f); return; }
            if (key == K::KEY_Down) { m_scroll->scrollBy(24.f); return; }
            if (key == K::KEY_PageUp) { m_scroll->scrollBy(-kAreaH); return; }
            if (key == K::KEY_PageDown) { m_scroll->scrollBy(kAreaH); return; }
        }
#endif
        PopupBase::keyDown(key, p1);
    }
};

inline void showInfo(const char* title, const std::vector<std::string>& paragraphs) {
    if (auto* p = InfoPopup::create(title, paragraphs)) p->show();
}

// Confirmation popup used by Replay Options -> Delete All Solves (built on PopupBase for 2.209 ABI safety).
class ConfirmDeletePopup : public PopupBase {
public:
    static ConfirmDeletePopup* create(std::string levelName, std::function<void()> onConfirm) {
        auto* r = new ConfirmDeletePopup();
        if (r->init(std::move(levelName), std::move(onConfirm))) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }

protected:
    std::function<void()> m_onConfirm;

    bool init(std::string levelName, std::function<void()> onConfirm) {
        using namespace cocos2d;
        if (!PopupBase::init(300.f, 152.f)) return false;
        this->setID("play-menu-confirm-delete"_spr);
        m_onConfirm = std::move(onConfirm);
        const bool countsOnly = (levelName.rfind("counts for ", 0) == 0);
        this->setTitle(countsOnly ? "Delete Level Counts" : "Delete All Solves");

        const std::string prompt = countsOnly
            ? ("Delete all saved " + levelName + "?")
            : ("Delete all saved solves for\n" + levelName + "?");
        auto* lbl = CCLabelBMFont::create(prompt.c_str(), "chatFont.fnt", 270.f, kCCTextAlignmentCenter);
        lbl->setScale(.72f);
        ui::limitNodeWidth(lbl, 270.f, .72f, .35f);
        lbl->setID("confirm-delete-text"_spr);
        ui::addChildAtPosition(m_mainLayer, lbl, Anchor::Center, ccp(0.f, 12.f));

        auto* warn = CCLabelBMFont::create(
            countsOnly ? "Saved solutions are kept untouched." : "All presets and coin solves will be removed.",
            "chatFont.fnt");
        warn->setScale(.55f);
        warn->setColor(kWarnYellow);
        warn->setID("confirm-delete-warn"_spr);
        ui::addChildAtPosition(m_mainLayer, warn, Anchor::Center, ccp(0.f, -14.f));

        auto* delSpr = ButtonSprite::create("Delete", 76, true, "goldFont.fnt", "GJ_button_06.png", 28.f, .65f);
        auto* delBtn = CCMenuItemSpriteExtra::create(delSpr, this, menu_selector(ConfirmDeletePopup::onDelete));
        delBtn->setID("confirm-delete-yes"_spr);
        ui::addChildAtPosition(m_buttonMenu, delBtn, Anchor::Bottom, ccp(-54.f, 24.f));

        auto* cancelSpr = ButtonSprite::create("Cancel", 76, true, "goldFont.fnt", "GJ_button_04.png", 28.f, .65f);
        auto* cancelBtn = CCMenuItemSpriteExtra::create(cancelSpr, this, menu_selector(ConfirmDeletePopup::onCancel));
        cancelBtn->setID("confirm-delete-cancel"_spr);
        ui::addChildAtPosition(m_buttonMenu, cancelBtn, Anchor::Bottom, ccp(54.f, 24.f));
        return true;
    }

    void onDelete(CCObject*) {
        auto cb = std::move(m_onConfirm);
        this->onClose(nullptr);
        if (cb) cb();
    }

    void onCancel(CCObject*) { this->onClose(nullptr); }

    void keyDown(cocos2d::enumKeyCodes key, double p1) override {
        if (key == cocos2d::enumKeyCodes::KEY_Enter) { onDelete(nullptr); return; }
        PopupBase::keyDown(key, p1);
    }
};

// ---- Options: the settings the mod has that a player might want ----------------------------------
// A second popup over the menu, opened by its Options button (Solve only). Two kinds of rows. The choices about how Solve searches --
// whether it may hand a wall to the section search, Avoid glitches (off, the glitch margins, or those plus the wave's behaviour) and
// which search answers the calls -- go back to the menu at once (onChange), which shows its warnings; nothing of them is kept until
// the menu's Start. And one of the mod's own settings (mod.json), "play-menu", shown here as its inverse (Hold Play to open this menu)
// and written to the setting as it is changed: Geode's settings page is not there on every game version the mod runs on. What each
// row means is behind an (i) button next to it. No key list and no way to rebind keys is shown here: the keys are the settings
// page's. Solve faster is not a setting at all any more (cfg dpplainbeside=3 still starts it).
class Options : public PopupBase {
public:
    using Change = std::function<void(int, int, bool, bool, int, int)>;   // glitch, search, secSolve, partialRange, startIdx, finishIdx
    using ReplayChange = std::function<void(bool)>;                       // the Replay form: fixed replay step on or off
    using CountChange = std::function<void(bool, bool, int, bool, int, int)>;  // countReleases, countDing, maxWin, partialRange, startIdx, finishIdx
    using DeletedCallback = std::function<void()>;
    // The form a Replay has: the fixed replay step, Hold Play, Macro Export Folder, and Delete All Solves.
    static Options* createReplay(bool replayStep, int levelId, std::string levelName, bool hasAnySolves,
                                 ReplayChange onChange, DeletedCallback onDeleted = nullptr) {
        auto* r = new Options();
        r->m_replayForm = true;
        if (r->initReplay(replayStep, levelId, std::move(levelName), hasAnySolves, std::move(onChange), std::move(onDeleted))) {
            r->autorelease();
            return r;
        }
        delete r;
        return nullptr;
    }
    static Options* createCount(bool countReleases, bool countDing, int maxWin,
                                bool partialRange, int startPosIdx, int finishPosIdx,
                                float maxX, std::vector<float> startPosXs,
                                int levelId, std::string levelName, bool hasAnyCounts,
                                CountChange onChange, DeletedCallback onDeleted = nullptr) {
        auto* r = new Options();
        if (r->initCount(countReleases, countDing, maxWin, partialRange, startPosIdx, finishPosIdx,
                         maxX, std::move(startPosXs), levelId, std::move(levelName), hasAnyCounts,
                         std::move(onChange), std::move(onDeleted))) {
            r->autorelease();
            return r;
        }
        delete r;
        return nullptr;
    }
    static Options* create(int glitch, int search, bool secSolve,
                           bool partialRange, int startPosIdx, int finishPosIdx,
                           float maxX, std::vector<float> startPosXs, Change onChange) {
        auto* r = new Options();
        if (r->init(glitch, search, secSolve, partialRange, startPosIdx, finishPosIdx,
                    maxX, std::move(startPosXs), std::move(onChange))) {
            r->autorelease();
            return r;
        }
        delete r;
        return nullptr;
    }

protected:
    int m_glitch = UI_GLITCH_OFF;
    int m_search = UI_SEARCH_DP;
    bool m_secSolve = true;
    bool m_partialRange = false;
    int m_startPosIdx = -1;
    int m_finishPosIdx = -1;
    float m_maxX = 0.f;
    std::vector<float> m_startPosXs;
    bool m_replayForm = false;
    bool m_replayStep = false;
    bool m_countForm = false;
    bool m_countReleases = false;
    bool m_countDing = true;
    int m_countMaxWin = 10;
    int m_levelId = 0;
    std::string m_levelName;
    bool m_hasAnySolves = false;
    ReplayChange m_onReplay;
    CountChange m_onCount;
    DeletedCallback m_onDeleted;
    ButtonSprite* m_deleteSpr = nullptr;
    CCMenuItemSpriteExtra* m_deleteBtn = nullptr;
    CCMenuItemToggler* m_stepToggle = nullptr;
    CCMenuItemToggler* m_relToggle = nullptr;
    CCMenuItemToggler* m_dingToggle = nullptr;
    cocos2d::CCLabelBMFont* m_maxWinValue = nullptr;
    Change m_onChange;
    CCMenuItemToggler* m_secToggle = nullptr;
    CCMenuItemToggler* m_menuToggle = nullptr;
    CCMenuItemToggler* m_partialToggle = nullptr;
    cocos2d::CCLabelBMFont* m_partialLabel = nullptr;
    cocos2d::CCLabelBMFont* m_menuNote = nullptr;
    cocos2d::CCLabelBMFont* m_glitchValue = nullptr;
    cocos2d::CCLabelBMFont* m_searchValue = nullptr;
    cocos2d::CCLabelBMFont* m_startAtTitle = nullptr;
    cocos2d::CCLabelBMFont* m_startAtValue = nullptr;
    CCMenuItemSpriteExtra* m_startAtLeft = nullptr;
    CCMenuItemSpriteExtra* m_startAtRight = nullptr;
    cocos2d::CCLabelBMFont* m_finishAtTitle = nullptr;
    cocos2d::CCLabelBMFont* m_finishAtValue = nullptr;
    CCMenuItemSpriteExtra* m_finishAtLeft = nullptr;
    CCMenuItemSpriteExtra* m_finishAtRight = nullptr;
    cocos2d::CCLabelBMFont* m_exportPathLabel = nullptr;

    static std::string getExportFolderPath() {
        const std::string defPath = (geode::dirs::getGameDir() / "replays").string();
        std::string p = Mod::get()->getSavedValue<std::string>("export-path", defPath);
        if (p.empty()) {
            p = defPath;
        }
        return p;
    }

    static void setExportFolderPath(const std::string& p) {
        Mod::get()->setSavedValue<std::string>("export-path", p);
    }

    static constexpr float kW = 300.f, kSolveW = 336.f, kSolveH = 398.f;

    float fitScale() const {
        const float winH = cocos2d::CCDirector::sharedDirector()->getWinSize().height;
        const float h = m_mainLayer->getContentSize().height;
        const float btnH = m_closeBtn ? m_closeBtn->getScaledContentSize().height : 30.f;
        const float over = std::max(0.f, btnH / 2.f - 3.f);
        const float half = h / 2.f + over;
        const float room = winH / 2.f - 6.f;
        return (half > room && half > 0.f) ? room / half : 1.f;
    }

public:
    void show() override {
        PopupBase::show();
        const float s = fitScale();
        if (s >= 1.f) return;
        using namespace cocos2d;
        m_mainLayer->stopAllActions();
        m_mainLayer->setScale(0.1f * s);
        m_mainLayer->runAction(CCEaseElasticOut::create(CCScaleTo::create(0.5f, s), 0.6f));
    }

protected:
    // A checkbox with its label and its (i) button, the three centred as a row (as the menu's rows are).
    CCMenuItemToggler* addToggleRow(const char* id, const char* text, float y, bool on, cocos2d::SEL_MenuHandler handler, int infoWhat,
                                    cocos2d::CCLabelBMFont** labelOut = nullptr) {
        using namespace cocos2d;
        auto* toggle = CCMenuItemToggler::createWithStandardSprites(this, handler, .6f);
        toggle->toggle(on);
        toggle->setID((std::string(Mod::get()->getID()) + "/" + id + "-toggle").c_str());
        auto* label = CCLabelBMFont::create(text, "bigFont.fnt");
        label->setScale(.45f);
        label->setAnchorPoint({0.f, .5f});
        label->setID((std::string(Mod::get()->getID()) + "/" + id + "-label").c_str());
        const float boxW = 18.f, gap = 6.f, infoGap = 16.f;
        const float labelW = ui::scaledContentWidth(label);
        // the checkbox, the label and the (i) button as one row, centred
        const float left = -(boxW + gap + labelW + infoGap + 8.f) / 2.f;
        ui::addChildAtPosition(m_buttonMenu, toggle, Anchor::Top, ccp(left + boxW / 2.f, y));
        ui::addChildAtPosition(m_mainLayer, label, Anchor::Top, ccp(left + boxW + gap, y));
        infoButton(id, left + boxW + gap + labelW + infoGap, y, infoWhat);
        if (labelOut) *labelOut = label;
        return toggle;
    }

    // An (i) button at (x, y) from the top edge: the game's own information icon, which opens `what`.
    void infoButton(const char* id, float x, float y, int what) {
        using namespace cocos2d;
        auto* spr = CCSprite::createWithSpriteFrameName("GJ_infoIcon_001.png");
        spr->setScale(.6f);
        auto* btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(Options::onInfo));
        btn->setTag(what);
        btn->setID((std::string(Mod::get()->getID()) + "/" + id + "-info").c_str());
        ui::addChildAtPosition(m_buttonMenu, btn, Anchor::Top, ccp(x, y));
    }

    // A choice between names: its title (with its (i) button), and its value between two arrows (as the
    // game's own resolution choice is). The arrows' tag is the direction.
    cocos2d::CCLabelBMFont* choiceRow(const char* title, const char* id, float y, cocos2d::SEL_MenuHandler onArrow,
                                      cocos2d::CCLabelBMFont*& value, int infoWhat,
                                      CCMenuItemSpriteExtra** leftOut = nullptr,
                                      CCMenuItemSpriteExtra** rightOut = nullptr,
                                      float arrowX = 95.f) {
        using namespace cocos2d;
        // node ids carry the mod's id, as `"..."_spr` does for a literal
        const std::string base = std::string(Mod::get()->getID()) + "/" + id;
        auto* t = CCLabelBMFont::create(title, "goldFont.fnt");
        t->setScale(.7f);
        t->setID((base + "-title").c_str());
        ui::addChildAtPosition(m_mainLayer, t, Anchor::Top, ccp(0, y));
        infoButton(id, ui::scaledContentWidth(t) / 2.f + 16.f, y, infoWhat);
        value = CCLabelBMFont::create("", "bigFont.fnt");
        value->setID((base + "-value").c_str());
        ui::addChildAtPosition(m_mainLayer, value, Anchor::Top, ccp(0, y - 24.f));
        for (int dir : {-1, 1}) {
            auto* spr = CCSprite::createWithSpriteFrameName(dir < 0 ? "edit_leftBtn_001.png"
                                                                    : "edit_rightBtn_001.png");
            spr->setScale(.9f);
            auto* btn = CCMenuItemSpriteExtra::create(spr, this, onArrow);
            btn->setTag(dir);
            btn->setID((base + (dir < 0 ? "-left" : "-right")).c_str());
            ui::addChildAtPosition(m_buttonMenu, btn, Anchor::Top, ccp(arrowX * dir, y - 24.f));
            if (dir < 0 && leftOut) *leftOut = btn;
            if (dir > 0 && rightOut) *rightOut = btn;
        }
        return t;
    }

    // The Replay form: 294 high; the fixed replay step row (with its (i)), the Hold Play row and its note,
    // the Macro Export Folder row (path on its own full-width row, Browse + Reset below it), Delete All Solves, and OK.
    bool initReplay(bool replayStep, int levelId, std::string levelName, bool hasAnySolves,
                    ReplayChange onChange, DeletedCallback onDeleted) {
        using namespace cocos2d;
        if (!PopupBase::init(kW, 294.f)) return false;
        this->setID("play-menu-options"_spr);
        m_replayStep = replayStep;
        m_levelId = levelId;
        m_levelName = std::move(levelName);
        m_hasAnySolves = hasAnySolves;
        m_onReplay = std::move(onChange);
        m_onDeleted = std::move(onDeleted);
        this->setTitle("Options");
        m_stepToggle = addToggleRow("replay-step", "Fixed replay step", -48.f, m_replayStep, menu_selector(Options::onReplayStep), 4);
        m_menuToggle = addToggleRow("menu", "Hold Play to open this menu", -82.f, !Mod::get()->getSettingValue<bool>("play-menu"),
                                    menu_selector(Options::onMenuSetting), 3);
        m_menuNote = CCLabelBMFont::create("", "chatFont.fnt");
        m_menuNote->setScale(.55f);
        m_menuNote->setColor(kWarnYellow);
        m_menuNote->setID("menu-note"_spr);
        ui::addChildAtPosition(m_mainLayer, m_menuNote, Anchor::Top, ccp(0, -98.f));

        auto* exportLabel = CCLabelBMFont::create("Macro Export Folder", "goldFont.fnt");
        exportLabel->setScale(.55f);
        exportLabel->setID("export-folder-label"_spr);
        ui::addChildAtPosition(m_mainLayer, exportLabel, Anchor::Top, ccp(0, -120.f));

        const std::string curPath = getExportFolderPath();
        m_exportPathLabel = CCLabelBMFont::create(curPath.c_str(), "chatFont.fnt");
        m_exportPathLabel->setID("export-path-label"_spr);
        m_exportPathLabel->setColor({210, 230, 255});
        ui::limitNodeWidth(m_exportPathLabel, 268.f, .52f, .24f);
        ui::addChildAtPosition(m_mainLayer, m_exportPathLabel, Anchor::Top, ccp(0.f, -142.f));

        auto* browseSpr = ButtonSprite::create("Browse", 60, true, "goldFont.fnt", "GJ_button_04.png", 26.f, .55f);
        auto* browseBtn = CCMenuItemSpriteExtra::create(browseSpr, this, menu_selector(Options::onBrowse));
        browseBtn->setID("export-browse-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, browseBtn, Anchor::Top, ccp(-42.f, -172.f));

        auto* resetSpr = ButtonSprite::create("Reset", 60, true, "goldFont.fnt", "GJ_button_04.png", 26.f, .55f);
        auto* resetBtn = CCMenuItemSpriteExtra::create(resetSpr, this, menu_selector(Options::onResetExportPath));
        resetBtn->setID("export-reset-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, resetBtn, Anchor::Top, ccp(42.f, -172.f));

        m_deleteSpr = ButtonSprite::create("Delete All Solves", 146, true, "goldFont.fnt", "GJ_button_06.png", 26.f, .52f);
        m_deleteBtn = CCMenuItemSpriteExtra::create(m_deleteSpr, this, menu_selector(Options::onDeleteAllSolves));
        m_deleteBtn->setID("delete-all-solves-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, m_deleteBtn, Anchor::Top, ccp(0.f, -214.f));
        syncDeleteButtonState();

        auto* okSpr = ButtonSprite::create("OK", "goldFont.fnt", "GJ_button_01.png", .8f);
        auto* ok = CCMenuItemSpriteExtra::create(okSpr, this, menu_selector(Options::onOk));
        ok->setID("ok-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, ok, Anchor::Bottom, ccp(0.f, 22.f));
        showMenuNote(!Mod::get()->getSettingValue<bool>("play-menu"));
        return true;
    }

    void syncDeleteButtonState() {
        if (!m_deleteBtn || !m_deleteSpr) return;
        m_deleteBtn->setEnabled(m_hasAnySolves);
        const auto c = m_hasAnySolves ? kWhite : kDim;
        if (m_deleteSpr->m_BGSprite) m_deleteSpr->m_BGSprite->setColor(c);
        if (m_deleteSpr->m_label) m_deleteSpr->m_label->setColor(c);
    }

    bool initCount(bool countReleases, bool countDing, int maxWin,
                   bool partialRange, int startPosIdx, int finishPosIdx,
                   float maxX, std::vector<float> startPosXs,
                   int levelId, std::string levelName, bool hasAnyCounts,
                   CountChange onChange, DeletedCallback onDeleted) {
        using namespace cocos2d;
        if (!PopupBase::init(kSolveW, 416.f)) return false;
        this->setID("play-menu-options"_spr);
        m_countForm = true;
        m_countReleases = countReleases;
        m_countDing = countDing;
        m_countMaxWin = std::clamp(maxWin, 5, 15);
        m_maxX = maxX;
        m_startPosXs = std::move(startPosXs);
        m_partialRange = partialRange && !m_startPosXs.empty();
        m_startPosIdx = startPosIdx;
        m_finishPosIdx = finishPosIdx;
        clampRange();
        m_levelId = levelId;
        m_levelName = std::move(levelName);
        m_hasAnySolves = hasAnyCounts;
        m_onCount = std::move(onChange);
        m_onDeleted = std::move(onDeleted);
        this->setTitle("Count Options");

        m_relToggle = addToggleRow("count-releases", "Count releases too", -46.f, m_countReleases,
                                   menu_selector(Options::onCountReleases), 8);
        m_dingToggle = addToggleRow("count-ding", "Ding sound effect", -74.f, m_countDing,
                                    menu_selector(Options::onCountDing), 9);
        choiceRow("Max counted window", "count-maxwin", -102.f, menu_selector(Options::onCountMaxWin),
                  m_maxWinValue, 10, nullptr, nullptr, 86.f);
        m_menuToggle = addToggleRow("menu", "Hold Play to open this menu", -156.f,
                                    !Mod::get()->getSettingValue<bool>("play-menu"),
                                    menu_selector(Options::onMenuSetting), 3);
        m_menuNote = CCLabelBMFont::create("", "chatFont.fnt");
        m_menuNote->setScale(.55f);
        m_menuNote->setColor(kWarnYellow);
        m_menuNote->setID("menu-note"_spr);
        ui::addChildAtPosition(m_mainLayer, m_menuNote, Anchor::Top, ccp(0, -172.f));

        m_partialToggle = addToggleRow("partial-range", "Partial range", -192.f, m_partialRange,
                                       menu_selector(Options::onPartialRange), 5, &m_partialLabel);
        m_startAtTitle = choiceRow("Start at", "start-at", -220.f, menu_selector(Options::onStartAt),
                                   m_startAtValue, 6, &m_startAtLeft, &m_startAtRight, 108.f);
        m_finishAtTitle = choiceRow("Finish at", "finish-at", -274.f, menu_selector(Options::onFinishAt),
                                    m_finishAtValue, 7, &m_finishAtLeft, &m_finishAtRight, 108.f);
        if (m_startPosXs.empty()) {
            m_partialToggle->setEnabled(false);
            tintToggle(m_partialToggle, kDim);
            if (m_partialLabel) m_partialLabel->setColor(kDim);
        }

        m_deleteSpr = ButtonSprite::create("Delete Level Counts", 156, true, "goldFont.fnt", "GJ_button_06.png", 26.f, .52f);
        m_deleteBtn = CCMenuItemSpriteExtra::create(m_deleteSpr, this, menu_selector(Options::onDeleteAllCounts));
        m_deleteBtn->setID("delete-all-counts-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, m_deleteBtn, Anchor::Top, ccp(0.f, -338.f));
        syncDeleteButtonState();

        auto* okSpr = ButtonSprite::create("OK", "goldFont.fnt", "GJ_button_01.png", .8f);
        auto* ok = CCMenuItemSpriteExtra::create(okSpr, this, menu_selector(Options::onOk));
        ok->setID("ok-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, ok, Anchor::Bottom, ccp(0.f, 24.f));

        refreshCount();
        showMenuNote(!Mod::get()->getSettingValue<bool>("play-menu"));
        return true;
    }

    void refreshCount() {
        if (m_maxWinValue) {
            std::string s = std::to_string(m_countMaxWin) + " frames";
            m_maxWinValue->setString(s.c_str());
            ui::limitNodeWidth(m_maxWinValue, 140.f, .55f, .3f);
            m_maxWinValue->setColor(kWhite);
        }
        refreshRangeUi();
    }

    void notifyCountChanged() {
        if (m_onCount) {
            m_onCount(m_countReleases, m_countDing, m_countMaxWin,
                      m_partialRange, m_startPosIdx, m_finishPosIdx);
        }
    }

    void onCountReleases(CCObject*) {
        m_countReleases = !m_relToggle->isToggled();
        notifyCountChanged();
    }

    void onCountDing(CCObject*) {
        m_countDing = !m_dingToggle->isToggled();
        notifyCountChanged();
    }

    void onCountMaxWin(CCObject* sender) {
        const int dir = static_cast<cocos2d::CCNode*>(sender)->getTag();
        m_countMaxWin = std::clamp(m_countMaxWin + dir, 5, 15);
        refreshCount();
        notifyCountChanged();
    }

    void onDeleteAllCounts(CCObject*) {
        if (!m_hasAnySolves || m_levelId <= 0) return;
        Ref<Options> self = this;
        const std::string displayName = m_levelName.empty()
            ? ("level " + std::to_string(m_levelId))
            : m_levelName;
        auto* confirm = ConfirmDeletePopup::create("counts for " + displayName, [self, displayName]() {
            const int removed = deleteLevelCounts(self->m_levelId);
            self->m_hasAnySolves = false;
            self->syncDeleteButtonState();
            if (self->m_onDeleted) self->m_onDeleted();
            notify::show(removed > 0
                             ? ("Deleted saved counts for " + displayName)
                             : "No saved counts found to delete",
                         NotificationIcon::Success, 3.5f);
        });
        if (confirm) confirm->show();
    }

    void onDeleteAllSolves(CCObject*) {
        if (!m_hasAnySolves || m_levelId <= 0) return;
        Ref<Options> self = this;
        const std::string displayName = m_levelName.empty()
            ? ("level " + std::to_string(m_levelId))
            : m_levelName;
        auto* confirm = ConfirmDeletePopup::create(displayName, [self, displayName]() {
            const int removed = deleteLevelSolves(self->m_levelId);
            self->m_hasAnySolves = false;
            self->syncDeleteButtonState();
            if (self->m_onDeleted) self->m_onDeleted();
            notify::show(removed > 0
                             ? ("Deleted saved solves for " + displayName)
                             : "No saved solves found to delete",
                         NotificationIcon::Success, 3.5f);
        });
        if (confirm) confirm->show();
    }

    void onResetExportPath(CCObject*) {
        const std::string defPath = (geode::dirs::getGameDir() / "replays").string();
        setExportFolderPath(defPath);
        if (m_exportPathLabel) {
            m_exportPathLabel->setString(defPath.c_str());
            ui::limitNodeWidth(m_exportPathLabel, 268.f, .52f, .24f);
        }
    }

    void onBrowse(CCObject*) {
#ifdef GEODE_IS_WINDOWS
        static bool s_browseBusy = false;
        static std::chrono::steady_clock::time_point s_lastClose{};
        const auto now = std::chrono::steady_clock::now();
        if (s_browseBusy || (now - s_lastClose) < std::chrono::milliseconds(500)) {
            return;
        }
        s_browseBusy = true;

        HWND hwndOwner = GetActiveWindow();
        if (!hwndOwner) hwndOwner = GetForegroundWindow();

        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        IFileOpenDialog* pFileOpen = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pFileOpen)))) {
            DWORD dwOptions = 0;
            if (SUCCEEDED(pFileOpen->GetOptions(&dwOptions))) {
                pFileOpen->SetOptions(dwOptions | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            }
            pFileOpen->SetTitle(L"Select Macro Export Folder");
            std::string current = getExportFolderPath();
            if (!current.empty()) {
                IShellItem* pDefaultFolder = nullptr;
                std::filesystem::path curFsPath(current);
                std::error_code ec;
                if (!std::filesystem::exists(curFsPath, ec) && curFsPath.has_parent_path()) {
                    curFsPath = curFsPath.parent_path();
                }
                std::wstring wCurrent = curFsPath.wstring();
                if (SUCCEEDED(SHCreateItemFromParsingName(wCurrent.c_str(), nullptr, IID_PPV_ARGS(&pDefaultFolder)))) {
                    pFileOpen->SetFolder(pDefaultFolder);
                    pDefaultFolder->Release();
                }
            }
            if (SUCCEEDED(pFileOpen->Show(hwndOwner))) {
                IShellItem* pItem = nullptr;
                if (SUCCEEDED(pFileOpen->GetResult(&pItem))) {
                    PWSTR pszFilePath = nullptr;
                    if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszFilePath))) {
                        std::filesystem::path picked(pszFilePath);
                        std::string pickedStr = picked.string();
                        setExportFolderPath(pickedStr);
                        if (m_exportPathLabel) {
                            m_exportPathLabel->setString(pickedStr.c_str());
                            ui::limitNodeWidth(m_exportPathLabel, 268.f, .52f, .24f);
                        }
                        CoTaskMemFree(pszFilePath);
                    }
                    pItem->Release();
                }
            }
            pFileOpen->Release();
        }
        if (SUCCEEDED(hrCo)) {
            CoUninitialize();
        }
        s_lastClose = std::chrono::steady_clock::now();
        s_browseBusy = false;
#endif
    }

    // CCMenuItemToggler calls its target before it flips its own state (see the menu's onCoins).
    void onReplayStep(CCObject*) {
        m_replayStep = !m_stepToggle->isToggled();
        if (m_onReplay) m_onReplay(m_replayStep);
    }

    bool init(int glitch, int search, bool secSolve,
              bool partialRange, int startPosIdx, int finishPosIdx,
              float maxX, std::vector<float> startPosXs, Change onChange) {
        using namespace cocos2d;
        if (!PopupBase::init(kSolveW, kSolveH)) return false;
        this->setID("play-menu-options"_spr);
        m_glitch = std::clamp(glitch, 0, UI_GLITCH_COUNT - 1);
        m_search = std::clamp(search, 0, UI_SEARCH_COUNT - 1);
        m_secSolve = secSolve;
        m_maxX = maxX;
        m_startPosXs = std::move(startPosXs);
        m_partialRange = partialRange && !m_startPosXs.empty();
        m_startPosIdx = startPosIdx;
        m_finishPosIdx = finishPosIdx;
        clampRange();
        m_onChange = std::move(onChange);
        this->setTitle("Options");

        m_secToggle = addToggleRow("section-search", "Section search", -46.f, m_secSolve, menu_selector(Options::onSecSolve), 0);
        choiceRow("Avoid glitches", "glitch", -76.f, menu_selector(Options::onGlitch), m_glitchValue, 1);
        choiceRow("Search", "search", -132.f, menu_selector(Options::onSearch), m_searchValue, 2);
        // The setting is stored as "play-menu" (on: a click on Play opens the menu); this row is its inverse, "hold Play to open the
        // menu", checked when the setting is off.
        m_menuToggle = addToggleRow("menu", "Hold Play to open this menu", -188.f, !Mod::get()->getSettingValue<bool>("play-menu"),
                                    menu_selector(Options::onMenuSetting), 3);
        m_menuNote = CCLabelBMFont::create("", "chatFont.fnt");
        m_menuNote->setScale(.55f);
        m_menuNote->setColor(kWarnYellow);
        m_menuNote->setID("menu-note"_spr);
        ui::addChildAtPosition(m_mainLayer, m_menuNote, Anchor::Top, ccp(0, -206.f));

        m_partialToggle = addToggleRow("partial-range", "Partial range", -224.f, m_partialRange,
                                       menu_selector(Options::onPartialRange), 5, &m_partialLabel);
        m_startAtTitle = choiceRow("Start at", "start-at", -254.f, menu_selector(Options::onStartAt),
                                   m_startAtValue, 6, &m_startAtLeft, &m_startAtRight, 108.f);
        m_finishAtTitle = choiceRow("Finish at", "finish-at", -310.f, menu_selector(Options::onFinishAt),
                                    m_finishAtValue, 7, &m_finishAtLeft, &m_finishAtRight, 108.f);

        if (m_startPosXs.empty()) {
            m_partialToggle->setEnabled(false);
            tintToggle(m_partialToggle, kDim);
            if (m_partialLabel) m_partialLabel->setColor(kDim);
        }

        auto* okSpr = ButtonSprite::create("OK", "goldFont.fnt", "GJ_button_01.png", .8f);
        auto* ok = CCMenuItemSpriteExtra::create(okSpr, this, menu_selector(Options::onOk));
        ok->setID("ok-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, ok, Anchor::Bottom, ccp(0.f, 24.f));

        refresh();
        showMenuNote(!Mod::get()->getSettingValue<bool>("play-menu"));
        return true;
    }

    static void tintBtn(CCMenuItemSpriteExtra* b, cocos2d::ccColor3B c) {
        if (!b) return;
        if (auto* spr = geode::cast::typeinfo_cast<cocos2d::CCSprite*>(b->getNormalImage())) spr->setColor(c);
    }

    static void tintToggle(CCMenuItemToggler* t, cocos2d::ccColor3B c) {
        if (!t) return;
        for (auto* b : {t->m_offButton, t->m_onButton})
            if (b) if (auto* spr = geode::cast::typeinfo_cast<cocos2d::CCSprite*>(b->getNormalImage())) spr->setColor(c);
    }

    std::vector<int> validFinishList() const {
        std::vector<int> out;
        const int n = (int)m_startPosXs.size();
        for (int i = std::max(0, m_startPosIdx + 1); i < n; ++i) out.push_back(i);
        out.push_back(-1);   // Level End (100%)
        return out;
    }

    void clampRange() {
        if (m_startPosXs.empty()) {
            m_partialRange = false;
            m_startPosIdx = -1;
            m_finishPosIdx = -1;
            return;
        }
        const int n = (int)m_startPosXs.size();
        m_startPosIdx = std::clamp(m_startPosIdx, -1, n - 1);
        if (m_finishPosIdx != -1 && (m_finishPosIdx <= m_startPosIdx || m_finishPosIdx >= n)) {
            m_finishPosIdx = -1;
        }
    }

    std::string formatRangePoint(int idx, bool isStart) const {
        if (m_startPosXs.empty()) return "No StartPos";
        if (idx < 0 || idx >= (int)m_startPosXs.size())
            return isStart ? "Level Start (0%)" : "Level End (100%)";
        const int pct = (m_maxX > 1.f)
            ? std::clamp<int>(std::lround(100.0 * m_startPosXs[idx] / m_maxX), 0, 99)
            : 0;
        return "SP #" + std::to_string(idx + 1) + " (" + std::to_string(pct) + "%)";
    }

    void showMenuNote(bool hold) {
        m_menuNote->setString(hold ? "Play starts the level at once. Hold it to open this menu." : "");
    }

    // The mod setting this page keeps, written as it is changed. CCMenuItemToggler calls its target before it flips
    // its own state (see the menu's onCoins), so the state the press leads to is the opposite of isToggled().
    void onMenuSetting(CCObject*) {
        const bool hold = !m_menuToggle->isToggled();
        Mod::get()->setSettingValue<bool>("play-menu", !hold);
        showMenuNote(hold);
    }

    void refreshRangeUi() {
        const bool rangeEnabled = m_partialRange && !m_startPosXs.empty();
        const auto cText = rangeEnabled ? kWhite : kDim;
        if (m_startAtTitle) m_startAtTitle->setColor(cText);
        if (m_finishAtTitle) m_finishAtTitle->setColor(cText);
        if (m_startAtValue) {
            m_startAtValue->setString(formatRangePoint(m_startPosIdx, true).c_str());
            ui::limitNodeWidth(m_startAtValue, 165.f, .55f, .28f);
            m_startAtValue->setColor(cText);
        }
        if (m_finishAtValue) {
            m_finishAtValue->setString(formatRangePoint(m_finishPosIdx, false).c_str());
            ui::limitNodeWidth(m_finishAtValue, 165.f, .55f, .28f);
            m_finishAtValue->setColor(cText);
        }
        for (auto* b : {m_startAtLeft, m_startAtRight, m_finishAtLeft, m_finishAtRight}) {
            if (!b) continue;
            b->setEnabled(rangeEnabled);
            tintBtn(b, cText);
        }
    }

    void refresh() {
        m_glitchValue->setString(uiGlitchName(m_glitch));
        ui::limitNodeWidth(m_glitchValue, 150.f, .6f, .3f);
        m_glitchValue->setColor(m_glitch == UI_GLITCH_OFF ? kWhite : kWarnYellow);
        m_searchValue->setString(m_search == UI_SEARCH_DP ? "DP (default)" : uiSearchName(m_search));
        ui::limitNodeWidth(m_searchValue, 150.f, .6f, .3f);
        m_searchValue->setColor(m_search == UI_SEARCH_DP ? kWhite : kWarnRed);

        refreshRangeUi();

        if (m_onChange) m_onChange(m_glitch, m_search, m_secSolve, m_partialRange, m_startPosIdx, m_finishPosIdx);
    }

    // CCMenuItemToggler calls its target before it flips its own state (see the menu's onCoins).
    void onSecSolve(CCObject*) {
        m_secSolve = !m_secToggle->isToggled();
        refresh();
    }

    void onPartialRange(CCObject*) {
        if (m_startPosXs.empty()) return;
        m_partialRange = !m_partialToggle->isToggled();
        if (m_partialRange && m_startPosIdx == -1 && m_finishPosIdx == -1) {
            m_startPosIdx = 0;
        }
        clampRange();
        if (m_countForm) {
            refreshCount();
            notifyCountChanged();
        } else {
            refresh();
        }
    }

    void onStartAt(CCObject* sender) {
        if (!m_partialRange || m_startPosXs.empty()) return;
        const int dir = static_cast<cocos2d::CCNode*>(sender)->getTag();
        const int choices = (int)m_startPosXs.size() + 1;
        const int curPos = m_startPosIdx + 1;
        const int nextPos = (curPos + dir + choices) % choices;
        m_startPosIdx = nextPos - 1;
        clampRange();
        if (m_countForm) {
            refreshCount();
            notifyCountChanged();
        } else {
            refresh();
        }
    }

    void onFinishAt(CCObject* sender) {
        if (!m_partialRange || m_startPosXs.empty()) return;
        const int dir = static_cast<cocos2d::CCNode*>(sender)->getTag();
        const auto list = validFinishList();
        int cur = (int)list.size() - 1;
        for (int i = 0; i < (int)list.size(); ++i) {
            if (list[i] == m_finishPosIdx) { cur = i; break; }
        }
        const int next = (cur + dir + (int)list.size()) % (int)list.size();
        m_finishPosIdx = list[next];
        if (m_countForm) {
            refreshCount();
            notifyCountChanged();
        } else {
            refresh();
        }
    }

    void onGlitch(CCObject* sender) {
        const int dir = static_cast<cocos2d::CCNode*>(sender)->getTag();
        m_glitch = (m_glitch + dir + UI_GLITCH_COUNT) % UI_GLITCH_COUNT;
        refresh();
    }

    void onSearch(CCObject* sender) {
        const int dir = static_cast<cocos2d::CCNode*>(sender)->getTag();
        m_search = (m_search + dir + UI_SEARCH_COUNT) % UI_SEARCH_COUNT;
        refresh();
    }

    void onOk(CCObject*) { this->onClose(nullptr); }

    // The (i) buttons: 0 Section search, 1 Avoid glitches, 2 Search, 3 Hold Play, 4 Replay step, 5..7 Partial range.
    void onInfo(CCObject* sender) {
        switch (static_cast<cocos2d::CCNode*>(sender)->getTag()) {
            case 0: showInfo("Section search", secSolveDetails()); break;
            case 1: showInfo("Avoid glitches", glitchDetails()); break;
            case 3: showInfo("Hold Play to open this menu", holdPlayDetails()); break;
            case 4: showInfo("Fixed replay step", replayStepDetails()); break;
            case 5: showInfo("Partial range", partialRangeDetails()); break;
            case 6: showInfo("Start at", startAtDetails()); break;
            case 7: showInfo("Finish at", finishAtDetails()); break;
            case 8: showInfo("Count releases too", countReleasesDetails()); break;
            case 9: showInfo("Ding sound effect", countDingDetails()); break;
            case 10: showInfo("Max counted window", countMaxWinDetails()); break;
            default: showInfo("Search", searchDetails()); break;
        }
    }

    // The arrow keys move the search, as they did when it was the only choice here; the glitch choice
    // takes the up and down keys.
    void keyDown(cocos2d::enumKeyCodes key, double p1) override {
        if (m_countForm) {
            if (key == cocos2d::enumKeyCodes::KEY_Left || key == cocos2d::enumKeyCodes::KEY_Right) {
                m_countMaxWin = std::clamp(m_countMaxWin + (key == cocos2d::enumKeyCodes::KEY_Left ? -1 : 1), 5, 15);
                refreshCount();
                notifyCountChanged();
                return;
            }
            if (key == cocos2d::enumKeyCodes::KEY_Enter) { onOk(nullptr); return; }
            PopupBase::keyDown(key, p1);
            return;
        }
        if (m_replayForm) {
            if (key == cocos2d::enumKeyCodes::KEY_Enter) { onOk(nullptr); return; }
            PopupBase::keyDown(key, p1);
            return;
        }
        if (key == cocos2d::enumKeyCodes::KEY_Left || key == cocos2d::enumKeyCodes::KEY_Right) {
            m_search = (m_search + (key == cocos2d::enumKeyCodes::KEY_Left ? -1 : 1)
                        + UI_SEARCH_COUNT) % UI_SEARCH_COUNT;
            refresh();
            return;
        }
        if (key == cocos2d::enumKeyCodes::KEY_Up || key == cocos2d::enumKeyCodes::KEY_Down) {
            m_glitch = (m_glitch + (key == cocos2d::enumKeyCodes::KEY_Up ? -1 : 1)
                        + UI_GLITCH_COUNT) % UI_GLITCH_COUNT;
            refresh();
            return;
        }
        if (key == cocos2d::enumKeyCodes::KEY_Enter) { onOk(nullptr); return; }
        PopupBase::keyDown(key, p1);
    }
};

class Popup : public PopupBase {
public:
    static Popup* create(GJGameLevel* level, LevelFacts facts, std::function<void()> play) {
        auto* r = new Popup();
        if (r->init(level, facts, std::move(play))) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }

protected:
    Ref<GJGameLevel> m_level;
    LevelFacts m_facts;
    std::function<void()> m_play;
    int m_mode = UI_MODE_NORMAL;
    bool m_coins = false;         // Solve tab's Coins choice
    bool m_replayCoins = false;   // Replay tab's Coins choice (auto-synced / locked by selected preset)
    bool m_countCoins = false;    // Count tab's Coins choice (auto-synced / locked by selected preset)
    bool m_started = false;
    ButtonSprite* m_modeSpr[UI_MODE_COUNT] = {};
    cocos2d::CCLabelBMFont* m_desc = nullptr;
    CCMenuItemToggler* m_coinToggle = nullptr;
    cocos2d::CCLabelBMFont* m_coinLabel = nullptr;
    // The Options popup's three choices (Solve only), and its button.
    int m_glitch = UI_GLITCH_OFF;
    bool m_secSolve = true;
    int m_search = UI_SEARCH_DP;
    bool m_partialRange = false;
    int m_startPosIdx = -1;
    int m_finishPosIdx = -1;
    bool m_countPartialRange = false;
    int m_countStartPosIdx = -1;
    int m_countFinishPosIdx = -1;
    bool m_replayStep = false;   // the Replay form of Options: fixed replay step (saved "play-replaystep")
    bool m_countReleases = false;
    bool m_countDing = true;
    int m_countMaxWin = 10;
    bool m_countTrajectory = false;
    bool m_replayTrajectory = true;
    CCMenuItemToggler* m_trajToggle = nullptr;
    cocos2d::CCLabelBMFont* m_trajLabel = nullptr;
    CCMenuItemSpriteExtra* m_optBtn = nullptr;
    cocos2d::CCLabelBMFont* m_note = nullptr;
    cocos2d::CCLabelBMFont* m_rngNote = nullptr;
    cocos2d::CCLabelBMFont* m_redNote = nullptr;
    cocos2d::CCLabelBMFont* m_yellowNote = nullptr;
    cocos2d::CCLabelBMFont* m_attemptNote = nullptr;
    cocos2d::CCLabelBMFont* m_twoNote = nullptr;
    cocos2d::CCLabelBMFont* m_versionNote = nullptr;
    // ONE line for everything Options changed (Avoid glitches, no section search, another search), red if
    // the search is an experiment and yellow otherwise, with an (i) button for what each costs.
    cocos2d::CCLabelBMFont* m_optNote = nullptr;
    CCMenuItemSpriteExtra* m_optInfo = nullptr;
    int m_levelId = 0;
    ButtonSprite* m_startSpr = nullptr;
    CCMenuItemSpriteExtra* m_startBtn = nullptr;
    ButtonSprite* m_exportSpr = nullptr;
    CCMenuItemSpriteExtra* m_exportBtn = nullptr;
    ButtonSprite* m_replayCountSpr = nullptr;
    CCMenuItemSpriteExtra* m_replayCountBtn = nullptr;
    cocos2d::CCLabelBMFont* m_replayStats = nullptr;
    cocos2d::CCLabelBMFont* m_countStats = nullptr;
    cocos2d::CCDrawNode* m_hardnessBar = nullptr;
    int m_profile = PROFILE_NORMAL;         // Solve tab's selected preset
    int m_replayProfile = PROFILE_NORMAL;   // Replay tab's selected preset
    int m_countProfile = PROFILE_HUMAN;     // Count tab's selected preset (prefers Human)
    cocos2d::CCLabelBMFont* m_profileDesc = nullptr;
    ButtonSprite* m_profileSpr[PROFILE_COUNT] = {};
    CCMenuItemSpriteExtra* m_profileBtn[PROFILE_COUNT] = {};

    // Visual tab order puts Count cleanly between Normal and Replay while preserving enum IDs.
    static constexpr int kTabOrder[UI_MODE_COUNT] = {
        UI_MODE_NORMAL, UI_MODE_FWCOUNT, UI_MODE_REPLAY, UI_MODE_SOLVE
    };

    // Non-overlapping spacious 4-tab layout.
    static constexpr float kW = 392.f, kH = 384.f;
    static constexpr float kModeY = -82.f, kDescY = -119.f, kCoinY = -151.f;   // from the top edge
    static constexpr float kProfileDescY = -173.f;
    static constexpr float kProfileRow1Y = -196.f, kProfileRow2Y = -224.f;
    static constexpr float kReplayStatsY = -250.f, kExportY = -278.f;
    static constexpr float kNoteY = 58.f, kStartY = 28.f;   // from the bottom edge
    static constexpr float kNoteRow = 14.f;   // the level's notes stack up from the bot note

    static std::string modVersion() { return Mod::get()->getVersion().toVString(); }

    // The version that filed the stored solution for (profile, coins) when it is not this one
    // ("an earlier version" for a solution filed before versions were written), or "".
    std::string olderSolve(int profile, bool coins) const {
        const std::string path = uiSolutionPath(m_levelId, coins, profile);
        std::vector<InputCmd> plan;
        if (!loadInputsFile(path, plan, true)) return {};
        const std::string v = readSolvedWith(path);
        if (v == modVersion()) return {};
        return v.empty() ? std::string("an earlier version") : v;
    }

    // The most notes the menu can show at once: the random-number line, and either red and
    // yellow (no stored solution for the Coins choice) or the version line (one stored by another
    // version).
    int noteCount() const {
        const int unsolved = (m_facts.unmodelled ? 1 : 0)
                             + (m_facts.newer && !m_facts.official ? 1 : 0)
                             + (m_facts.attempts ? 1 : 0)
                             + (m_facts.twoPlayer ? 1 : 0);
        bool anyOlder = false;
        for (int p = 0; p < PROFILE_COUNT && !anyOlder; ++p) {
            if (!olderSolve(p, false).empty()) anyOlder = true;
            if (m_facts.coins > 0 && !olderSolve(p, true).empty()) anyOlder = true;
        }
        const int solved = anyOlder ? 1 : 0;
        // ...and one row kept for the line about what Options changed, which comes and goes with the
        // choices (it is one line however many of them there are, with an (i) button for the detail).
        return std::max(unsolved, solved) + (m_facts.random ? 1 : 0) + 1;
    }

    cocos2d::CCLabelBMFont* makeNote(const std::string& text, const cocos2d::ccColor3B& color,
                                     const char* id) {
        using namespace cocos2d;
        auto* l = CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
        l->setScale(.55f);
        ui::limitNodeWidth(l, kW - 30.f, .55f, .3f);
        l->setColor(color);
        l->setID(id);
        ui::addChildAtPosition(m_mainLayer, l, Anchor::Bottom, ccp(0, kNoteY + kNoteRow));
        return l;
    }

    bool init(GJGameLevel* level, LevelFacts facts, std::function<void()> play) {
        using namespace cocos2d;
        m_facts = facts;
        m_levelId = levelKeyId(level);
        if (!PopupBase::init(kW, kH + kNoteRow * (float)std::max(0, noteCount() - 1)))
            return false;
        // Log stored solutions per preset for diagnostics.
        m_profile = std::clamp(Mod::get()->getSavedValue<int>("play-profile", PROFILE_NORMAL),
                               0, PROFILE_COUNT - 1);
        m_coins = g_uiCoins && m_facts.coins > 0;
        if (pickInitialReplaySelection()) {
            m_mode = UI_MODE_REPLAY;
        } else {
            m_mode = UI_MODE_SOLVE;
        }
        pickInitialCountSelection();

        this->setID("play-menu"_spr);
        m_level = level;
        m_facts = facts;
        m_play = std::move(play);

        this->setTitle("GD Solver");
        auto* name = CCLabelBMFont::create(level->m_levelName.c_str(), "bigFont.fnt");
        ui::limitNodeWidth(name, 280.f, .45f, .1f);
        name->setColor({200, 200, 255});
        name->setID("level-name"_spr);
        ui::addChildAtPosition(m_mainLayer, name, Anchor::Top, ccp(0, -46));

        auto idForMode = [](int m) -> const char* {
            switch (m) {
                case UI_MODE_FWCOUNT: return "count-button"_spr;
                case UI_MODE_REPLAY:  return "replay-button"_spr;
                case UI_MODE_SOLVE:   return "solve-button"_spr;
                default:              return "normal-button"_spr;
            }
        };
        for (int slot = 0; slot < UI_MODE_COUNT; ++slot) {
            const int m = kTabOrder[slot];
            m_modeSpr[m] = ButtonSprite::create(uiModeName(m), 62, true, "bigFont.fnt",
                                                "GJ_button_04.png", 28.f, .50f);
            auto* btn = CCMenuItemSpriteExtra::create(m_modeSpr[m], this,
                                                      menu_selector(Popup::onMode));
            btn->setTag(m);
            btn->setID(idForMode(m));
            ui::addChildAtPosition(m_buttonMenu, btn, Anchor::Top,
                                   ccp(-135.f + 90.f * slot, kModeY));
        }

        m_desc = CCLabelBMFont::create("", "chatFont.fnt", 300.f, kCCTextAlignmentCenter);
        m_desc->setScale(.75f);
        m_desc->setID("description"_spr);
        ui::addChildAtPosition(m_mainLayer, m_desc, Anchor::Top, ccp(0, kDescY));

        // The checkbox and its label, centred as a pair: the label is one of two lengths.
        const bool haveCoins = m_facts.coins > 0;
        m_coinToggle = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(Popup::onCoins), .6f);
        m_coinToggle->toggle(activeCoins());
        m_coinToggle->setID("coins-toggle"_spr);
        m_coinLabel = CCLabelBMFont::create(haveCoins ? "Coins" : "Coins: none in this level",
                                            "bigFont.fnt");
        m_coinLabel->setScale(haveCoins ? .45f : .35f);
        m_coinLabel->setAnchorPoint({0.f, .5f});
        m_coinLabel->setID("coins-label"_spr);
        // 18 units is the box as drawn at scale .6, measured on screen (63 px of a 1180 px wide
        // popup, 2026-09-26) -- the toggler's own content size is not the scaled sprite's.
        const float boxW = 18.f, gap = 6.f;
        const float left = -(boxW + gap + ui::scaledContentWidth(m_coinLabel)) / 2.f;
        ui::addChildAtPosition(m_buttonMenu, m_coinToggle, Anchor::Top,
                               ccp(left + boxW / 2.f, kCoinY));
        ui::addChildAtPosition(m_mainLayer, m_coinLabel, Anchor::Top,
                               ccp(left + boxW + gap, kCoinY));
        if (!haveCoins) {
            setCoinsToggleUi(false);
        }
        // Options: Avoid glitches and the search, choices about how Solve searches, so the button
        // is only shown there. They keep the last Start's choices (saved values), like Coins.
        m_glitch = savedGlitchMode();
        m_secSolve = Mod::get()->getSavedValue<bool>("play-secsolve", true);
        m_replayStep = Mod::get()->getSavedValue<bool>("play-replaystep", false);
        m_countReleases = Mod::get()->getSavedValue<bool>("play-count-releases", false);
        m_countDing = Mod::get()->getSavedValue<bool>("play-count-ding", true);
        m_countMaxWin = std::clamp(Mod::get()->getSavedValue<int>("play-count-maxwin", 10), 5, 15);
        m_countTrajectory = Mod::get()->getSavedValue<bool>("play-count-trajectory", false);
        m_replayTrajectory = Mod::get()->getSavedValue<bool>("play-replay-trajectory", true);
        m_trajToggle = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(Popup::onTrajectory), .6f);
        m_trajToggle->toggle(m_mode == UI_MODE_REPLAY ? m_replayTrajectory : m_countTrajectory);
        m_trajToggle->setID("count-trajectory-toggle"_spr);
        m_trajLabel = CCLabelBMFont::create("Trajectory", "bigFont.fnt");
        m_trajLabel->setScale(.42f);
        m_trajLabel->setAnchorPoint({0.f, .5f});
        m_trajLabel->setID("count-trajectory-label"_spr);
        ui::addChildAtPosition(m_buttonMenu, m_trajToggle, Anchor::Top, ccp(40.f, kCoinY));
        ui::addChildAtPosition(m_mainLayer, m_trajLabel, Anchor::Top, ccp(64.f, kCoinY));
        m_search = std::clamp(Mod::get()->getSavedValue<int>("play-search", UI_SEARCH_DP), 0,
                              UI_SEARCH_COUNT - 1);
        {
            auto* spr = ButtonSprite::create("Options", "goldFont.fnt", "GJ_button_04.png", .55f);
            m_optBtn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(Popup::onOptions));
            m_optBtn->setID("options-button"_spr);
            ui::addChildAtPosition(m_buttonMenu, m_optBtn, Anchor::TopRight, ccp(-46.f, -22.f));
        }

        // The promise the safety gate makes, where the choice is made (see botDriving).
        m_note = CCLabelBMFont::create("The bot drives: nothing is recorded.", "chatFont.fnt");
        m_note->setScale(.6f);
        m_note->setOpacity(150);
        m_note->setID("bot-note"_spr);
        ui::addChildAtPosition(m_mainLayer, m_note, Anchor::Bottom, ccp(0, kNoteY));
        m_rngNote = makeNote("This level uses random numbers: fixed while the bot drives.",
                             kInfoBlue, "random-note"_spr);
        // What the model cannot express, named (red); and, on a custom level, objects from 2.0 on
        // (yellow), named by the newest version among them. Neither refuses the run: see
        // level_warnings.hpp.
        m_redNote = makeNote("Not modelled by the solver: " + levelwarn::describe(m_facts.unmodelled)
                                 + ". Unlikely to be solved.",
                             kWarnRed, "unmodelled-note"_spr);
        m_yellowNote = makeNote("Its newest objects are from " + levelwarn::versionName(m_facts.newest)
                                    + ", where the solver is still being matched to the game: "
                                      "slower, and it may not be solved.",
                                kWarnYellow, "newer-objects-note"_spr);
        m_attemptNote = makeNote("It changes from attempt to attempt: the bot plays every attempt "
                                 "of it as the same one, so a level that opens only after dying "
                                 "will not be solved.",
                                 kWarnYellow, "attempt-note"_spr);
        m_twoNote = makeNote("A two-player level: both players are planned (experimental), and a "
                             "level where one player's press switches the other's world will not "
                             "be solved.",
                             kWarnYellow, "two-player-note"_spr);
        // A level already solved needs neither; solving it again with another version than the one
        // that did may still fail, and that is said instead (refresh fills it in).
        m_versionNote = makeNote("", kWarnYellow, "solved-version-note"_spr);
        // What Options changed narrows what a Solve can do on purpose (Avoid glitches, no section search),
        // or swaps the search for an experiment: one line for all of it, refresh words it, and an (i)
        // button says what each costs.
        m_optNote = makeNote("", kWarnYellow, "options-note"_spr);
        {
            auto* spr = CCSprite::createWithSpriteFrameName("GJ_infoIcon_001.png");
            spr->setScale(.5f);
            m_optInfo = CCMenuItemSpriteExtra::create(spr, this, menu_selector(Popup::onOptInfo));
            m_optInfo->setID("options-note-info"_spr);
            ui::addChildAtPosition(m_buttonMenu, m_optInfo, Anchor::Bottom, ccp(0, kNoteY + kNoteRow));
        }

        m_startSpr = ButtonSprite::create("Start", "goldFont.fnt", "GJ_button_01.png", .9f);
        m_startBtn = CCMenuItemSpriteExtra::create(m_startSpr, this,
                                                   menu_selector(Popup::onStart));
        m_startBtn->setID("start-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, m_startBtn, Anchor::Bottom, ccp(0, kStartY));

        m_exportSpr = ButtonSprite::create("Export Macro", 110, true, "goldFont.fnt", "GJ_button_04.png", 26.f, .6f);
        m_exportBtn = CCMenuItemSpriteExtra::create(m_exportSpr, this, menu_selector(Popup::onExportMacro));
        m_exportBtn->setID("export-macro-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, m_exportBtn, Anchor::Top, ccp(0.f, kExportY));

        m_replayCountSpr = ButtonSprite::create("Replay Count", 118, true, "goldFont.fnt", "GJ_button_04.png", 26.f, .58f);
        m_replayCountBtn = CCMenuItemSpriteExtra::create(m_replayCountSpr, this, menu_selector(Popup::onReplayCount));
        m_replayCountBtn->setID("replay-count-button"_spr);
        ui::addChildAtPosition(m_buttonMenu, m_replayCountBtn, Anchor::Top, ccp(0.f, kExportY));

        m_replayStats = CCLabelBMFont::create("", "chatFont.fnt");
        m_replayStats->setScale(.55f);
        m_replayStats->setColor({185, 235, 255});
        m_replayStats->setID("replay-stats"_spr);
        ui::addChildAtPosition(m_mainLayer, m_replayStats, Anchor::Top, ccp(0.f, kReplayStatsY));

        m_countStats = CCLabelBMFont::create("", "chatFont.fnt");
        m_countStats->setScale(.55f);
        m_countStats->setID("count-stats"_spr);
        ui::addChildAtPosition(m_mainLayer, m_countStats, Anchor::Top, ccp(0.f, kReplayStatsY + 4.f));

        m_hardnessBar = CCDrawNode::create();
        m_hardnessBar->setID("hardness-bar"_spr);
        ui::addChildAtPosition(m_mainLayer, m_hardnessBar, Anchor::Top, ccp(0.f, kReplayStatsY - 10.f));

        m_profileDesc = CCLabelBMFont::create("", "chatFont.fnt");
        m_profileDesc->setScale(.55f);
        m_profileDesc->setColor({210, 235, 255});
        m_profileDesc->setID("profile-desc"_spr);
        ui::addChildAtPosition(m_mainLayer, m_profileDesc, Anchor::Top, ccp(0.f, kProfileDescY));

        const float colX[3] = {-104.f, 0.f, 104.f};
        for (int p = 0; p < PROFILE_COUNT; ++p) {
            const float y = (p < 3) ? kProfileRow1Y : kProfileRow2Y;
            const float x = colX[p % 3];
            m_profileSpr[p] = ButtonSprite::create(uiProfileName(p), 76, true, "goldFont.fnt",
                                                  "GJ_button_04.png", 22.f, .38f);
            m_profileBtn[p] = CCMenuItemSpriteExtra::create(m_profileSpr[p], this,
                                                           menu_selector(Popup::onProfile));
            m_profileBtn[p]->setTag(p);
            std::string btnId = "profile-btn-" + std::to_string(p);
            m_profileBtn[p]->setID(btnId.c_str());
            ui::addChildAtPosition(m_buttonMenu, m_profileBtn[p], Anchor::Top, ccp(x, y));
        }

        refresh();
        return true;
    }

    // A popup taller than the screen loses its title and its Start button off the edges: GD's
    // design height is 320 whatever the window, and the notes add rows to the popup. The scale
    // that fits it with a margin, about its centre (m_mainLayer's anchor); 1 when it fits. The
    // close button sits on the top-left corner, 3 below and so mostly above the frame (Popup::init),
    // and counts: fitting the frame alone left a sliver of it off the top (2026-10-01).
    float fitScale() const {
        const float winH = cocos2d::CCDirector::sharedDirector()->getWinSize().height;
        const float h = m_mainLayer->getContentSize().height;
        const float btnH = m_closeBtn ? m_closeBtn->getScaledContentSize().height : 30.f;
        const float over = std::max(0.f, btnH / 2.f - 3.f);   // how far the button rises above
        const float half = h / 2.f + over;                     // centre to the highest point
        const float room = winH / 2.f - 6.f;
        return (half > room && half > 0.f) ? room / half : 1.f;
    }

public:
    // FLAlertLayer::show runs the popup's own entrance, an elastic scale from 0.1 to 1 on
    // m_mainLayer, which would undo any scale set before it. So the same entrance is run again,
    // to the scale that fits.
    void show() override {
        PopupBase::show();
        const float s = fitScale();
        if (s >= 1.f) return;
        using namespace cocos2d;
        m_mainLayer->stopAllActions();
        m_mainLayer->setScale(0.1f * s);
        m_mainLayer->runAction(CCEaseElasticOut::create(CCScaleTo::create(0.5f, s), 0.6f));
    }

    // For the diagnostic preview (cfg uishow): put the menu in a mode, and open the Options line's (i), as the presses would.
    void previewMode(int mode, bool openInfo) {
        m_mode = std::clamp(mode, 0, UI_MODE_COUNT - 1);
        refresh();
        if (openInfo) onOptInfo(nullptr);
    }

    // For the diagnostic (cfg uishow=press): choose a mode and press Start, as the player does -- the whole route short of the clicks.
    void pressStart(int mode) {
        m_mode = std::clamp(mode, 0, UI_MODE_COUNT - 1);
        refresh();
        onStart(nullptr);
    }

protected:

    static std::string formatRangeSpan(int startIdx, int finishIdx) {
        const std::string s = startIdx < 0 ? "0%" : ("SP #" + std::to_string(startIdx + 1));
        const std::string e = finishIdx < 0 ? "100%" : ("SP #" + std::to_string(finishIdx + 1));
        return s + " -> " + e;
    }

    std::string rangeSummary() const {
        if (!m_partialRange || m_facts.startPosXs.empty() || (m_startPosIdx < 0 && m_finishPosIdx < 0))
            return {};
        return formatRangeSpan(m_startPosIdx, m_finishPosIdx);
    }

    std::string countRangeSummary() const {
        if (!m_countPartialRange || m_facts.startPosXs.empty() || (m_countStartPosIdx < 0 && m_countFinishPosIdx < 0))
            return {};
        return formatRangeSpan(m_countStartPosIdx, m_countFinishPosIdx);
    }

    bool activeCoins() const {
        if (m_mode == UI_MODE_REPLAY) return m_replayCoins;
        if (m_mode == UI_MODE_FWCOUNT) return m_countCoins;
        return m_coins;
    }

    int activeProfile() const {
        if (m_mode == UI_MODE_REPLAY) return m_replayProfile;
        if (m_mode == UI_MODE_FWCOUNT) return m_countProfile;
        return m_profile;
    }

    // Replay needs a file it can play: one that is there and holds at least one input, which is
    // the test the session itself applies (loadInputsFile).
    bool hasSolutionFor(int profile, bool coins) const {
        if (coins && m_facts.coins <= 0) return false;
        std::vector<InputCmd> plan;
        return loadInputsFile(uiSolutionPath(m_levelId, coins, profile), plan, true);
    }

    bool presetHasAny(int profile) const {
        return hasSolutionFor(profile, false) || hasSolutionFor(profile, true);
    }

    bool anyPresetSolved() const {
        for (int p = 0; p < PROFILE_COUNT; ++p) {
            if (presetHasAny(p)) return true;
        }
        return false;
    }

    bool hasSolution() const {
        return hasSolutionFor(activeProfile(), activeCoins());
    }

    bool hasCountFor(int profile, bool coins) const {
        if (!hasSolutionFor(profile, coins)) return false;
        framecount::CountSummary cs;
        return framecount::readCountSummary(uiSolutionPath(m_levelId, coins, profile), cs);
    }

    bool presetHasAnyCount(int profile) const {
        return hasCountFor(profile, false) || hasCountFor(profile, true);
    }

    bool anyLevelCounts() const {
        for (int p = 0; p < PROFILE_COUNT; ++p) {
            if (presetHasAnyCount(p)) return true;
        }
        return false;
    }

    void syncCountCoinsForProfile() {
        const bool hasPlain = hasSolutionFor(m_countProfile, false);
        const bool hasCoins = hasSolutionFor(m_countProfile, true);
        if (hasCoins && !hasPlain) m_countCoins = true;
        else if (!hasCoins) m_countCoins = false;
        else if (hasCountFor(m_countProfile, true) && !hasCountFor(m_countProfile, false)) m_countCoins = true;
    }

    bool pickInitialCountSelection() {
        int chosen = -1;
        // Prefer Human first if solved (or already counted), else first counted, else first solved.
        if (presetHasAny(PROFILE_HUMAN)) {
            chosen = PROFILE_HUMAN;
        } else {
            for (int p = 0; p < PROFILE_COUNT && chosen < 0; ++p) {
                if (presetHasAnyCount(p)) chosen = p;
            }
            for (int p = 0; p < PROFILE_COUNT && chosen < 0; ++p) {
                if (presetHasAny(p)) chosen = p;
            }
        }
        if (chosen < 0) {
            m_countProfile = PROFILE_HUMAN;
            m_countCoins = false;
            return false;
        }
        m_countProfile = chosen;
        m_countCoins = hasCountFor(chosen, true) || (!hasCountFor(chosen, false) && !hasSolutionFor(chosen, false) && hasSolutionFor(chosen, true));
        syncCountCoinsForProfile();
        return true;
    }

    void syncReplayCoinsForProfile() {
        const bool hasPlain = hasSolutionFor(m_replayProfile, false);
        const bool hasCoins = hasSolutionFor(m_replayProfile, true);
        if (hasCoins && !hasPlain) m_replayCoins = true;
        else if (!hasCoins) m_replayCoins = false;
        // When both plain and coins exist for this preset, preserve the user's m_replayCoins toggle.
    }

    bool pickInitialReplaySelection() {
        int chosen = -1;
        if (presetHasAny(m_profile)) {
            chosen = m_profile;
        } else {
            for (int p = 0; p < PROFILE_COUNT; ++p) {
                if (presetHasAny(p)) { chosen = p; break; }
            }
        }
        if (chosen < 0) {
            m_replayProfile = PROFILE_NORMAL;
            m_replayCoins = false;
            return false;
        }
        m_replayProfile = chosen;
        m_replayCoins = hasSolutionFor(chosen, true);
        return true;
    }

    void setCoinsToggleUi(bool enabled) {
        if (!m_coinToggle) return;
        m_coinToggle->setEnabled(enabled);
        const auto c = enabled ? kWhite : kDim;
        for (auto* b : {m_coinToggle->m_offButton, m_coinToggle->m_onButton})
            if (b) if (auto* spr = geode::cast::typeinfo_cast<cocos2d::CCSprite*>(b->getNormalImage()))
                spr->setColor(c);
        if (m_coinLabel) m_coinLabel->setColor(c);
    }

    std::string formatReplayRangeStat(const SolutionRange& sr) const {
        if (!sr.active) return {};
        if (sr.partial && (sr.startIdx >= 0 || sr.endIdx >= 0)) {
            auto fmtEnd = [this](int idx, bool isStart) -> std::string {
                if (idx < 0) return isStart ? "0%" : "100%";
                std::string s = "SP #" + std::to_string(idx + 1);
                if (idx < (int)m_facts.startPosXs.size() && m_facts.maxX > 1.f) {
                    const int pct = std::clamp<int>(
                        std::lround(100.0 * m_facts.startPosXs[idx] / m_facts.maxX), 0, 99);
                    s += " (" + std::to_string(pct) + "%)";
                }
                return s;
            };
            return " | " + fmtEnd(sr.startIdx, true) + " -> " + fmtEnd(sr.endIdx, false);
        }
        if (sr.earlyExit) {
            char buf[40];
            std::snprintf(buf, sizeof(buf), " | Partial (%.0f%%)", sr.stopPct);
            return std::string(buf);
        }
        return {};
    }

    void refresh(bool syncCoinWidget = true, bool syncTrajWidget = true) {
        using namespace cocos2d;
        for (int m = 0; m < UI_MODE_COUNT; ++m)
            m_modeSpr[m]->updateBGImage(m == m_mode ? "GJ_button_01.png" : "GJ_button_04.png");
        const bool bot = m_mode != UI_MODE_NORMAL;
        const bool isReplay = (m_mode == UI_MODE_REPLAY);
        const bool isSolve = (m_mode == UI_MODE_SOLVE);
        const bool isCount = (m_mode == UI_MODE_FWCOUNT);

        if (isReplay) {
            if (!presetHasAny(m_replayProfile)) pickInitialReplaySelection();
            syncReplayCoinsForProfile();
        } else if (isCount) {
            if (!presetHasAny(m_countProfile)) pickInitialCountSelection();
            syncCountCoinsForProfile();
        }
        const bool curCoins = activeCoins();
        const int curProfile = activeProfile();

        m_coinToggle->setVisible(bot);
        m_coinLabel->setVisible(bot);
        if (isReplay) {
            const bool hasPlain = hasSolutionFor(m_replayProfile, false);
            const bool hasCoins = hasSolutionFor(m_replayProfile, true);
            setCoinsToggleUi(m_facts.coins > 0 && hasPlain && hasCoins);
        } else if (isCount) {
            const bool hasPlain = hasSolutionFor(m_countProfile, false);
            const bool hasCoins = hasSolutionFor(m_countProfile, true);
            setCoinsToggleUi(m_facts.coins > 0 && hasPlain && hasCoins);
        } else if (isSolve) {
            setCoinsToggleUi(m_facts.coins > 0);
        }
        if (syncCoinWidget && m_coinToggle->isToggled() != curCoins) {
            m_coinToggle->toggle(curCoins);
        }
        if (m_trajToggle && m_trajLabel) {
            const bool showTraj = (isCount || isReplay);
            const bool curTraj = isReplay ? m_replayTrajectory : m_countTrajectory;
            m_trajToggle->setVisible(showTraj);
            m_trajToggle->setEnabled(showTraj);
            m_trajLabel->setVisible(showTraj);
            if (syncTrajWidget && m_trajToggle->isToggled() != curTraj) {
                m_trajToggle->toggle(curTraj);
            }
            const float boxW = 18.f, gap = 6.f, midGap = 24.f;
            const float wCoin = boxW + gap + ui::scaledContentWidth(m_coinLabel);
            const float wTraj = boxW + gap + ui::scaledContentWidth(m_trajLabel);
            const float coinLeft = showTraj ? -(wCoin + midGap + wTraj) * 0.5f : -(wCoin * 0.5f);
            ui::updateAnchoredPosition(m_coinToggle, Anchor::Top, ccp(coinLeft + boxW * 0.5f, kCoinY));
            ui::updateAnchoredPosition(m_coinLabel, Anchor::Top, ccp(coinLeft + boxW + gap, kCoinY));
            if (showTraj) {
                const float trajLeft = coinLeft + wCoin + midGap;
                ui::updateAnchoredPosition(m_trajToggle, Anchor::Top, ccp(trajLeft + boxW * 0.5f, kCoinY));
                ui::updateAnchoredPosition(m_trajLabel, Anchor::Top, ccp(trajLeft + boxW + gap, kCoinY));
            }
        }

        m_optBtn->setVisible(isSolve || isReplay || isCount);
        m_optBtn->setEnabled(isSolve || isReplay || isCount);
        m_note->setVisible(bot);
        // The one line for what Options changed.
        const std::string rng = rangeSummary();
        const std::string crng = countRangeSummary();
        const bool warnSearch = m_glitch != UI_GLITCH_OFF || !m_secSolve || m_search != UI_SEARCH_DP;
        const bool optChanged = warnSearch || !rng.empty();
        const bool countOptChanged = !crng.empty();
        if (isCount) {
            if (countOptChanged) {
                m_optNote->setString(("Count range: " + crng + ".").c_str());
                ui::limitNodeWidth(m_optNote, kW - 60.f, .55f, .3f);
                m_optNote->setColor(kWarnYellow);
            }
        } else {
            std::string t;
            auto add = [&](const std::string& part) { t += (t.empty() ? "" : ", ") + part; };
            if (m_glitch != UI_GLITCH_OFF) add(std::string("Avoid glitches: ") + uiGlitchName(m_glitch));
            if (!m_secSolve) add("no section search");
            if (m_search != UI_SEARCH_DP) add(std::string("Search: ") + uiSearchName(m_search));
            if (!rng.empty()) add("Range: " + rng);
            const std::string tail = warnSearch ? ". The level is more likely not to be solved." : ".";
            m_optNote->setString((t + tail).c_str());
            ui::limitNodeWidth(m_optNote, kW - 60.f, .55f, .3f);
            m_optNote->setColor(m_search != UI_SEARCH_DP ? kWarnRed : kWarnYellow);
        }
        // Saying so here, rather than letting the session find out after the level has loaded,
        // is the point of asking before the level starts.
        const bool solved = hasSolution();
        const bool ok = (!isReplay && !isCount) || solved;
        // A level that draws on the game's random numbers is solved and replayed with them fixed
        // (rngfix): said here, so a replay outside the mod that goes differently is no surprise.
        // Above it, what the model cannot express (red) and, on a custom level, objects from 2.0 on
        // (yellow) -- for a level with no stored solution for the selected choice. One that has one
        // was solvable; Solve then says only when another version solved it. The ones shown stack
        // up from the bot note, red on top.
        const std::string older = (isSolve && solved) ? olderSolve(curProfile, curCoins)
                                                      : std::string();
        if (!older.empty()) {
            m_versionNote->setString(("Solved with " + older + ". Solving it again with "
                                      + modVersion() + " may not succeed.").c_str());
            ui::limitNodeWidth(m_versionNote, kW - 30.f, .55f, .3f);
        }
        float y = kNoteY;
        const bool showOptLine = (isSolve && optChanged) || (isCount && countOptChanged);
        const bool optShown = bot && showOptLine;
        m_optInfo->setVisible(optShown);
        m_optInfo->setEnabled(optShown);
        for (auto [label, show] :
             {std::pair{m_rngNote, m_facts.random},
              std::pair{m_optNote, showOptLine},
              std::pair{m_versionNote, !older.empty()},
              std::pair{m_yellowNote, !solved && m_facts.newer && !m_facts.official},
              std::pair{m_attemptNote, !solved && m_facts.attempts},
              std::pair{m_twoNote, !solved && m_facts.twoPlayer},
              std::pair{m_redNote, !solved && m_facts.unmodelled != 0}}) {
            label->setVisible(bot && show);
            if (bot && show) {
                y += kNoteRow;
                ui::updateAnchoredPosition(label, Anchor::Bottom, cocos2d::CCPoint(0.f, y));
                if (label == m_optNote)   // its (i) button sits to the right of the line
                    ui::updateAnchoredPosition(m_optInfo, Anchor::Bottom,
                                               cocos2d::CCPoint(ui::scaledContentWidth(label) / 2.f + 12.f, y));
            }
        }
        m_desc->setString(ok ? describe(m_mode, curCoins)
                             : (curCoins ? "No stored coin solution for this level yet.\n"
                                           "Solve it with Coins on first."
                                         : "No stored solution for this level yet.\n"
                                           "Solve it first."));
        m_desc->setColor(ok ? kWhite : kRefused);
        m_startBtn->setEnabled(ok);
        m_startSpr->setColor(ok ? kWhite : kDim);
        m_exportBtn->setVisible(isReplay);
        if (isReplay) {
            std::vector<InputCmd> plan;
            const std::string solPath = uiSolutionPath(m_levelId, m_replayCoins, m_replayProfile);
            const bool canExport = loadInputsFile(solPath, plan, true);
            m_exportBtn->setEnabled(canExport);
            m_exportSpr->setColor(canExport ? kWhite : kDim);
            if (m_replayStats) {
                m_replayStats->setVisible(canExport);
                if (canExport) {
                    const auto st = gdsolver::macro::computePlanStats(plan);
                    std::string line = gdsolver::macro::formatPlanStats(st);
                    line += formatReplayRangeStat(readSolutionRange(solPath));
                    m_replayStats->setString(line.c_str());
                    ui::limitNodeWidth(m_replayStats, kW - 28.f, .52f, .28f);
                }
            }
        } else {
            m_exportBtn->setEnabled(false);
            if (m_replayStats) m_replayStats->setVisible(false);
        }

        // Count tab: Hardness / Precision summary + Replay Count button
        const cocos2d::ccColor3B kBlueBtn{75, 165, 255};
        if (m_replayCountBtn) m_replayCountBtn->setVisible(isCount);
        if (m_countStats) m_countStats->setVisible(isCount);
        if (m_hardnessBar) {
            m_hardnessBar->setVisible(false);
            m_hardnessBar->clear();
        }
        if (isCount) {
            const std::string countSol = uiSolutionPath(m_levelId, m_countCoins, m_countProfile);
            framecount::CountSummary cs;
            const bool hasCount = hasSolutionFor(m_countProfile, m_countCoins)
                               && framecount::readCountSummary(countSol, cs);
            if (m_replayCountBtn && m_replayCountSpr) {
                m_replayCountBtn->setEnabled(hasCount);
                m_replayCountSpr->updateBGImage(hasCount ? "GJ_button_02.png" : "GJ_button_04.png");
                if (m_replayCountSpr->m_BGSprite) m_replayCountSpr->m_BGSprite->setColor(hasCount ? kWhite : kDim);
                if (m_replayCountSpr->m_label) m_replayCountSpr->m_label->setColor(hasCount ? kWhite : kDim);
            }
            if (m_countStats) {
                if (!solved) {
                    m_countStats->setString("Solve a preset first to count frame windows.");
                    m_countStats->setColor(kDim);
                } else if (!hasCount) {
                    m_countStats->setString("Not counted yet - press Start to measure frame windows.");
                    m_countStats->setColor({210, 220, 235});
                } else {
                    const int h = std::clamp(cs.hardness, 1, 10);
                    const ccColor3B tierCol = (h <= 3) ? ccColor3B{110, 245, 130}
                                            : (h <= 6) ? ccColor3B{255, 230, 85}
                                            : (h <= 8) ? ccColor3B{255, 155, 65}
                                                       : ccColor3B{255, 75, 75};
                    char sBuf[220];
                    const int b34 = cs.bins[3] + cs.bins[4];
                    const int b510 = cs.bins[5] + cs.bins[6] + cs.bins[7] + cs.bins[8] + cs.bins[9] + cs.bins[10];
                    const std::string rngTag = cs.rangePartial
                        ? (" | " + formatRangeSpan(cs.rangeStartIdx, cs.rangeEndIdx))
                        : std::string();
                    char sigTag[40] = "";
                    if (cs.precisionSigma > 0.0) {
                        std::snprintf(sigTag, sizeof(sigTag), " (%.0f sig/s)", cs.precisionSigma);
                    }
                    char cpsTag[32] = "";
                    if (cs.peakCps > 0.0) {
                        std::snprintf(cpsTag, sizeof(cpsTag), "  |  %.0f CPS", cs.peakCps);
                    }
                    std::snprintf(sBuf, sizeof(sBuf),
                                  "Hardness: %d / 10%s  |  1f:%d  2f:%d  3-4f:%d  5-10f:%d%s%s%s",
                                  h, sigTag, cs.bins[1], cs.bins[2], b34, b510,
                                  cpsTag, rngTag.c_str(),
                                  cs.earlyExit ? " [Partial]" : "");
                    m_countStats->setString(sBuf);
                    m_countStats->setColor(tierCol);
                    ui::limitNodeWidth(m_countStats, kW - 26.f, .52f, .28f);

                    if (m_hardnessBar) {
                        m_hardnessBar->setVisible(true);
                        const float segW = 14.f, gapW = 3.f, barH = 5.5f;
                        const float totalW = 10 * segW + 9 * gapW;
                        const float x0 = -totalW * 0.5f;
                        for (int s = 0; s < 10; ++s) {
                            const float sx = x0 + s * (segW + gapW);
                            const bool filled = (s < h);
                            const ccColor4F c4 = !filled ? ccColor4F{0.25f, 0.25f, 0.28f, 0.7f}
                                               : (h <= 3) ? ccColor4F{0.43f, 0.96f, 0.51f, 0.95f}
                                               : (h <= 6) ? ccColor4F{1.f, 0.90f, 0.33f, 0.95f}
                                               : (h <= 8) ? ccColor4F{1.f, 0.60f, 0.25f, 0.95f}
                                                          : ccColor4F{1.f, 0.30f, 0.30f, 0.95f};
                            CCPoint quad[4] = {
                                ccp(sx, -barH * 0.5f),
                                ccp(sx + segW, -barH * 0.5f),
                                ccp(sx + segW, barH * 0.5f),
                                ccp(sx, barH * 0.5f)
                            };
                            m_hardnessBar->drawPolygon(quad, 4, c4, 0.5f, {0.f, 0.f, 0.f, 0.4f});
                        }
                    }
                }
            }
        } else if (m_replayCountBtn) {
            m_replayCountBtn->setEnabled(false);
        }

        if (m_profileDesc) {
            m_profileDesc->setVisible(isSolve || isCount);
            if (isSolve) {
                m_profileDesc->setString(describeProfile(m_profile));
                ui::limitNodeWidth(m_profileDesc, kW - 28.f, .54f, .28f);
            } else if (isCount) {
                m_profileDesc->setString("Gray: Solved  |  Blue: Counted  |  Green: Selected");
                ui::limitNodeWidth(m_profileDesc, kW - 28.f, .52f, .28f);
            }
        }
        for (int p = 0; p < PROFILE_COUNT; ++p) {
            if (!m_profileBtn[p] || !m_profileSpr[p]) continue;
            m_profileBtn[p]->setVisible(bot);
            if (isSolve) {
                m_profileBtn[p]->setEnabled(true);
                m_profileSpr[p]->updateBGImage(p == m_profile ? "GJ_button_01.png" : "GJ_button_04.png");
                if (m_profileSpr[p]->m_BGSprite) m_profileSpr[p]->m_BGSprite->setColor(kWhite);
                if (m_profileSpr[p]->m_label) m_profileSpr[p]->m_label->setColor(kWhite);
            } else if (isReplay) {
                const bool pSolved = presetHasAny(p);
                const bool pSelected = pSolved && (p == m_replayProfile);
                m_profileBtn[p]->setEnabled(pSolved);
                // Green = selected preset, Bright Gray = other solved preset, Dim Gray = unsolved.
                m_profileSpr[p]->updateBGImage(pSelected ? "GJ_button_01.png" : "GJ_button_04.png");
                const ccColor3B bgCol = !pSolved ? kDim : kWhite;
                const ccColor3B lblCol = !pSolved ? kDim : kWhite;
                if (m_profileSpr[p]->m_BGSprite) m_profileSpr[p]->m_BGSprite->setColor(bgCol);
                if (m_profileSpr[p]->m_label) m_profileSpr[p]->m_label->setColor(lblCol);
            } else if (isCount) {
                const bool pSolved = presetHasAny(p);
                const bool pSelected = pSolved && (p == m_countProfile);
                const bool pCounted = hasCountFor(p, m_countCoins)
                    || (!hasSolutionFor(p, m_countCoins) && presetHasAnyCount(p));
                m_profileBtn[p]->setEnabled(pSolved);
                // Green = selected, Blue = counted, Bright Gray = solved uncounted, Dim Gray = unsolved.
                const char* bgTex = pSelected ? "GJ_button_01.png"
                                  : (pSolved && pCounted) ? "GJ_button_02.png" : "GJ_button_04.png";
                m_profileSpr[p]->updateBGImage(bgTex);
                const ccColor3B col = !pSolved ? kDim : kWhite;
                if (m_profileSpr[p]->m_BGSprite) m_profileSpr[p]->m_BGSprite->setColor(col);
                if (m_profileSpr[p]->m_label) m_profileSpr[p]->m_label->setColor(col);
            } else {
                m_profileBtn[p]->setEnabled(false);
            }
        }
    }

    void onProfile(CCObject* sender) {
        const int p = static_cast<cocos2d::CCNode*>(sender)->getTag();
        if (m_mode == UI_MODE_REPLAY) {
            if (!presetHasAny(p)) return;
            m_replayProfile = p;
            syncReplayCoinsForProfile();
        } else if (m_mode == UI_MODE_FWCOUNT) {
            if (!presetHasAny(p)) return;
            m_countProfile = p;
            syncCountCoinsForProfile();
        } else {
            m_profile = p;
        }
        refresh();
    }

    void onMode(CCObject* sender) {
        m_mode = static_cast<cocos2d::CCNode*>(sender)->getTag();
        refresh();
    }

    // CCMenuItemToggler calls its target BEFORE it flips its own state, so the state the press
    // leads to is the opposite of what isToggled() says here; pass syncCoinWidget=false so
    // refresh() does not pre-flip the button before CCMenuItemToggler::activate() toggles it.
    void onCoins(CCObject*) {
        const bool next = !m_coinToggle->isToggled();
        if (m_mode == UI_MODE_REPLAY) m_replayCoins = next;
        else if (m_mode == UI_MODE_FWCOUNT) m_countCoins = next;
        else m_coins = next;
        refresh(false, true);
    }

    void onTrajectory(CCObject*) {
        const bool next = !m_trajToggle->isToggled();
        if (m_mode == UI_MODE_REPLAY) {
            m_replayTrajectory = next;
            Mod::get()->setSavedValue<bool>("play-replay-trajectory", next);
        } else {
            m_countTrajectory = next;
            Mod::get()->setSavedValue<bool>("play-count-trajectory", next);
        }
        refresh(true, false);
    }

    void onReplayCount(CCObject*) {
        if (m_mode != UI_MODE_FWCOUNT || !hasCountFor(m_countProfile, m_countCoins)) return;
        launchSession(true);
    }

    void onExportMacro(CCObject*) {
        if (m_mode != UI_MODE_REPLAY || !hasSolutionFor(m_replayProfile, m_replayCoins)) return;
        std::vector<InputCmd> plan;
        const std::string path = uiSolutionPath(m_levelId, m_replayCoins, m_replayProfile);
        if (!loadInputsFile(path, plan, true) || plan.empty()) {
            notify::show("No inputs in solution", geode::NotificationIcon::Error, 3.f);
            return;
        }

        const std::string defFolder = (geode::dirs::getGameDir() / "replays").string();
        std::string exportFolder = Mod::get()->getSavedValue<std::string>("export-path", defFolder);
        if (exportFolder.empty()) {
            exportFolder = defFolder;
        }

        const SolutionRange sr = readSolutionRange(path);
        long long startFrameOffset = 0;
        if (sr.partial && sr.startIdx >= 0) {
            startFrameOffset = (sr.startFrame >= 0)
                ? sr.startFrame
                : estimateStartPosFrame(m_level, m_facts.official, sr.startIdx);
        }
        const long long frameOffset =
            startFrameOffset + static_cast<long long>(Mod::get()->getSettingValue<int64_t>("export-frame-offset"));

        std::string spSuffix;
        if (sr.partial && (sr.startIdx >= 0 || sr.endIdx >= 0)) {
            const std::string startPart = (sr.startIdx >= 0) ? std::to_string(sr.startIdx + 1) : "0%";
            const std::string endPart = (sr.endIdx >= 0) ? std::to_string(sr.endIdx + 1) : "100%";
            spSuffix = "-sp " + startPart + "-" + endPart;
        }

        std::string outFilename;
        std::string outError;
        const int coinsCount = m_replayCoins ? m_facts.coins : 0;
        const bool exported = gdsolver::macro::exportGdr2(
            std::filesystem::path(exportFolder),
            m_level->m_levelID.value(),
            m_level->m_levelName,
            coinsCount,
            plan,
            outFilename,
            outError,
            frameOffset,
            m_replayCoins,
            0,
            uiProfileName(m_replayProfile),
            spSuffix
        );

        if (exported) {
            std::string extra;
            if (sr.earlyExit) extra = " (partial: stops before 100%)";
            else if (sr.partial) extra = " (partial range)";
            if (m_facts.random) extra += " (RNG pinned: may differ outside mod)";
            const bool warn = m_facts.random || sr.earlyExit || sr.partial;
            notify::show("Exported " + outFilename + extra,
                         warn ? geode::NotificationIcon::Warning : geode::NotificationIcon::Success,
                         warn ? 4.5f : 3.f);
        } else {
            notify::show("Export failed: " + outError, geode::NotificationIcon::Error, 4.f);
        }
    }

    // The (i) beside the Options line: what each choice that is not the default costs.
    void onOptInfo(CCObject*) {
        if (m_mode == UI_MODE_FWCOUNT) {
            std::vector<std::string> v;
            const std::string crng = countRangeSummary();
            if (!crng.empty())
                v.push_back("Partial range (" + crng + "): measures clicks and precision only between the chosen start and finish points.");
            showInfo("Count options", v);
            return;
        }
        std::vector<std::string> v;
        if (m_glitch != UI_GLITCH_OFF)
            v.push_back(std::string("Avoid glitches, ") + uiGlitchName(m_glitch) + ": " + describeGlitch(m_glitch));
        if (!m_secSolve) v.push_back(std::string("No section search: ") + describeSecSolve(false));
        if (m_search != UI_SEARCH_DP)
            v.push_back(std::string("Search, ") + uiSearchName(m_search) + ": " + describeSearch(m_search));
        const std::string rng = rangeSummary();
        if (!rng.empty())
            v.push_back("Partial range (" + rng + "): only solves and replays between the chosen start and finish points.");
        showInfo("Solve options", v);
    }

    // Options over the menu; its choices come back here as they are made.
    void onOptions(CCObject*) {
        if (m_mode == UI_MODE_FWCOUNT) {
            Ref<Popup> me = this;
            if (auto* o = Options::createCount(
                    m_countReleases,
                    m_countDing,
                    m_countMaxWin,
                    m_countPartialRange,
                    m_countStartPosIdx,
                    m_countFinishPosIdx,
                    m_facts.maxX,
                    m_facts.startPosXs,
                    m_levelId,
                    m_level ? std::string(m_level->m_levelName) : std::string(),
                    anyLevelCounts(),
                    [me](bool rel, bool ding, int maxWin, bool partialRange, int startIdx, int finishIdx) {
                        me->m_countReleases = rel;
                        me->m_countDing = ding;
                        me->m_countMaxWin = maxWin;
                        me->m_countPartialRange = partialRange;
                        me->m_countStartPosIdx = startIdx;
                        me->m_countFinishPosIdx = finishIdx;
                        Mod::get()->setSavedValue<bool>("play-count-releases", rel);
                        Mod::get()->setSavedValue<bool>("play-count-ding", ding);
                        Mod::get()->setSavedValue<int>("play-count-maxwin", maxWin);
                        me->refresh();
                    },
                    [me]() { me->refresh(); })) {
                o->show();
            }
            return;
        }
        if (m_mode == UI_MODE_REPLAY) {
            Ref<Popup> me = this;
            if (auto* o = Options::createReplay(
                    m_replayStep,
                    m_levelId,
                    m_level ? std::string(m_level->m_levelName) : std::string(),
                    anyPresetSolved(),
                    [me](bool on) { me->m_replayStep = on; },
                    [me]() {
                        me->pickInitialReplaySelection();
                        me->refresh();
                    })) {
                o->show();
            }
            return;
        }
        if (m_mode != UI_MODE_SOLVE) return;
        Ref<Popup> self = this;
        auto* o = Options::create(
            m_glitch, m_search, m_secSolve,
            m_partialRange, m_startPosIdx, m_finishPosIdx,
            m_facts.maxX, m_facts.startPosXs,
            [self](int glitch, int search, bool secSolve, bool partialRange, int startIdx, int finishIdx) {
                self->m_glitch = glitch;
                self->m_search = search;
                self->m_secSolve = secSolve;
                self->m_partialRange = partialRange;
                self->m_startPosIdx = startIdx;
                self->m_finishPosIdx = finishIdx;
                self->refresh();
            });
        if (o) o->show();
    }

    void onStart(CCObject*) {
        if (!m_startBtn->isEnabled()) return;
        launchSession(false);
    }

    void launchSession(bool replayCount) {
        const bool chosenCoins = activeCoins();
        const int chosenProfile = activeProfile();
        g_uiMode = m_mode;
        g_uiCoins = chosenCoins;
        g_uiCountReplay = (m_mode == UI_MODE_FWCOUNT) && replayCount;
        g_uiCountReleases = m_countReleases;
        g_uiCountDing = m_countDing;
        g_uiCountMaxWin = m_countMaxWin;
        g_uiCountTrajectory = m_countTrajectory;
        g_uiReplayTrajectory = m_replayTrajectory;
        const bool effectiveCountPartial = (m_mode == UI_MODE_FWCOUNT) && !replayCount
                                        && m_countPartialRange && !m_facts.startPosXs.empty()
                                        && (m_countStartPosIdx >= 0 || m_countFinishPosIdx >= 0);
        g_uiCountPartialRange = effectiveCountPartial;
        g_uiCountStartPosIdx = effectiveCountPartial ? m_countStartPosIdx : -1;
        g_uiCountFinishPosIdx = effectiveCountPartial ? m_countFinishPosIdx : -1;
        g_uiCountStartX = (effectiveCountPartial && m_countStartPosIdx >= 0
                           && m_countStartPosIdx < (int)m_facts.startPosXs.size())
                          ? m_facts.startPosXs[m_countStartPosIdx] : -1.f;
        g_uiCountEndX = (effectiveCountPartial && m_countFinishPosIdx >= 0
                         && m_countFinishPosIdx < (int)m_facts.startPosXs.size())
                        ? m_facts.startPosXs[m_countFinishPosIdx] : -1.f;
        // Only a Solve asks; the choices themselves are kept for the next one either way.
        g_uiGlitchMode = m_mode == UI_MODE_SOLVE ? m_glitch : UI_GLITCH_OFF;
        g_uiGlitch = g_uiGlitchMode != UI_GLITCH_OFF;
        g_uiSecSolve = m_mode != UI_MODE_SOLVE || m_secSolve;
        g_uiReplayStep = (m_mode == UI_MODE_REPLAY || g_uiCountReplay) && m_replayStep;
        g_uiSearch = m_mode == UI_MODE_SOLVE ? m_search : UI_SEARCH_DP;
        g_uiProfile = (m_mode == UI_MODE_NORMAL) ? PROFILE_NORMAL : chosenProfile;
        const bool effectivePartial = (m_mode == UI_MODE_SOLVE) && m_partialRange && !m_facts.startPosXs.empty()
                                   && (m_startPosIdx >= 0 || m_finishPosIdx >= 0);
        g_uiPartialRange = effectivePartial;
        g_uiStartPosIdx = effectivePartial ? m_startPosIdx : -1;
        g_uiGoalStopIdx = effectivePartial ? m_finishPosIdx : -1;
        g_uiGoalStopX = (effectivePartial && m_finishPosIdx >= 0 && m_finishPosIdx < (int)m_facts.startPosXs.size())
                        ? m_facts.startPosXs[m_finishPosIdx]
                        : -1.f;
        g_uiArmedLevel = m_level.data();
        Mod::get()->setSavedValue<int>("play-mode", m_mode);
        if (m_mode == UI_MODE_SOLVE) {
            if (m_facts.coins > 0) Mod::get()->setSavedValue<bool>("play-coins", m_coins);
            // The checkbox's old key keeps meaning "any glitch avoidance", for a downgrade.
            Mod::get()->setSavedValue<int>("play-glitch-mode", m_glitch);
            Mod::get()->setSavedValue<bool>("play-glitch", m_glitch != UI_GLITCH_OFF);
            Mod::get()->setSavedValue<bool>("play-secsolve", m_secSolve);
            Mod::get()->setSavedValue<int>("play-search", m_search);
            Mod::get()->setSavedValue<int>("play-profile", m_profile);
        }
        if (m_mode == UI_MODE_FWCOUNT) {
            Mod::get()->setSavedValue<bool>("play-count-releases", m_countReleases);
            Mod::get()->setSavedValue<bool>("play-count-ding", m_countDing);
            Mod::get()->setSavedValue<int>("play-count-maxwin", m_countMaxWin);
            Mod::get()->setSavedValue<bool>("play-count-trajectory", m_countTrajectory);
        }
        if (m_mode == UI_MODE_REPLAY) {
            Mod::get()->setSavedValue<bool>("play-replaystep", m_replayStep);
            Mod::get()->setSavedValue<bool>("play-replay-trajectory", m_replayTrajectory);
        }
        log::info("play menu: {} lv{}{}{}{}{}, profile {} ({} coins in the level)", uiModeName(m_mode),
                  m_levelId,
                  (m_mode != UI_MODE_NORMAL && chosenCoins) ? " with coins" : "",
                  g_uiGlitch ? (std::string(" avoiding glitches (") + uiGlitchName(g_uiGlitchMode) + ")")
                             : std::string(),
                  g_uiSecSolve ? "" : ", no section search",
                  g_uiSearch != UI_SEARCH_DP ? std::string(", search ") + uiSearchName(g_uiSearch)
                                             : std::string(),
                  uiProfileName(chosenProfile),
                  m_facts.coins);
        // Close first: the game's onPlay may open an alert of its own (no song, high object
        // count), and that alert must not end up underneath this popup.
        auto play = std::move(m_play);
        m_started = true;
        this->onClose(nullptr);
        g_passing = true;
        play();
        g_passing = false;
    }

    // Closed without Start (the X, Escape): a mode an earlier Start armed for this level -- one
    // whose press the game then turned back with an alert of its own -- is withdrawn with it.
    void onClose(CCObject* sender) override {
        if (!m_started && g_uiArmedLevel == m_level.data()) g_uiArmedLevel = nullptr;
        PopupBase::onClose(sender);
    }

    void keyDown(cocos2d::enumKeyCodes key, double p1) override {
        if (key == cocos2d::enumKeyCodes::KEY_Enter) { onStart(nullptr); return; }
        if (key >= cocos2d::enumKeyCodes::KEY_One && key <= cocos2d::enumKeyCodes::KEY_Four) {
            const int slot = (int)key - (int)cocos2d::enumKeyCodes::KEY_One;
            m_mode = kTabOrder[slot];
            refresh();
            return;
        }
        PopupBase::keyDown(key, p1);
    }
};

// The menu for this press, or false to let the press through to the game untouched.
template <class Layer>
bool open(Layer* layer, GJGameLevel* level, CCObject* sender, bool mainLevel) {
    const LevelFacts facts = readLevel(level, mainLevel);
    if (facts.platformer) return false;
    // What the notes were decided from, so a note can be traced back to the objects behind it.
    log::info("play menu: lv{} checked: not modelled: {}; objects from 2.0 on: {}{}{}; random "
              "numbers: {}; changes by attempt (taken as the first): {}; changes by attempt in what "
              "is shown only: {}; two-player: {}",
              levelKeyId(level), levelwarn::describeAll(facts.unmodelled),
              facts.newerIds,
              facts.newer ? " (newest " + levelwarn::versionName(facts.newest) + ")" : std::string(),
              facts.official ? " (a main level: yellow not shown)" : "",
              facts.random ? "yes" : "no", facts.attempts ? "yes" : "no",
              facts.attemptShown ? "yes" : "no", facts.twoPlayer ? "yes" : "no");
    Ref<Layer> self = layer;
    Ref<CCObject> from = sender;
    auto* p = Popup::create(level, facts, [self, from] { self->onPlay(from.data()); });
    if (!p) return false;
    p->show();
    return true;
}

}  // namespace playmenu

// The last Start's choice, kept in the mod's saved values so it survives a restart. The menu opens
// on what the level has stored (Popup::init) and takes only the Coins choice from here, for Solve;
// the saved mode no longer sets the menu's first choice. g_uiMode is read by the session setup
// (uiConfigureSession) after a Start, and cfg `uimode=` (loadConfig) only presets it there.
$on_mod(Loaded) {
    if (!gdsolver::exeguard::allowed()) return;   // not this game build: nothing of the mod's runs (exe_guard.hpp)
    g_uiMode = std::clamp(Mod::get()->getSavedValue<int>("play-mode", UI_MODE_NORMAL),
                          0, UI_MODE_COUNT - 1);
    g_uiCoins = Mod::get()->getSavedValue<bool>("play-coins", false);
    g_uiGlitchMode = playmenu::savedGlitchMode();
    g_uiGlitch = g_uiGlitchMode != UI_GLITCH_OFF;
    g_uiSecSolve = Mod::get()->getSavedValue<bool>("play-secsolve", true);
    // The session reads g_uiSearch only after a Start, which sets it; the menu reads the saved
    // value itself. Left at the DP here, so nothing but a Start picks an experimental search.
    g_uiSearch = UI_SEARCH_DP;
    windowguard::noteLaunch();   // the size the save put the window at (window_guard.hpp)
}

// The early-outs below are the first tests each onPlay makes, by the offsets the 2.2081 binary
// tests them at. The asserts tie each to the member the bindings give that offset, so a
// bindings update that moves one fails here instead of opening the menu over a dead press.
static_assert(offsetof(LevelInfoLayer, m_isBusy) == gdoff::kLevelInfoBusy);
static_assert(offsetof(LevelInfoLayer, m_enterTransitionFinished) == gdoff::kLevelInfoTransitionDone);
static_assert(offsetof(LevelPage, m_isBusy) == gdoff::kLevelPageBusy);
static_assert(offsetof(EditLevelLayer, m_exiting) == gdoff::kEditLevelExiting);
static_assert(offsetof(GJGameLevel, m_requiredCoins) == gdoff::kLevelRequiredCoins);

// Online or downloaded levels. onPlay returns at once while busy or before the page has finished
// coming in, and hands a level that is not downloaded yet to the download; none of those start
// a level, so none of them get the menu. (The song and object-count alerts come after, from the
// game's own onPlay once Start has handed the press back.)
class $modify(PlayMenuLevelInfoLayer, LevelInfoLayer) {
    GDSOLVER_HOOK_GUARD()
    void onPlay(CCObject* sender) {
        if (!playmenu::wanted() || m_isBusy || !m_enterTransitionFinished || !m_level
            || this->shouldDownloadLevel()
            || !playmenu::open(this, m_level, sender, false))
            LevelInfoLayer::onPlay(sender);
    }

    // Two of those alerts, "No Song" (tag 9) and "High Objects" (tag 10), are questions:
    // confirming one sets the level's flag for it and calls onPlay again (FLAlert_Clicked, read
    // in the 2.2081 binary). That second call is the press the menu has already answered, so it
    // goes straight through -- without this it opened the menu a second time, and the level
    // started only on the second Start. Cancelling withdraws the mode the menu armed.
    void FLAlert_Clicked(FLAlertLayer* alert, bool btn2) {
        const int tag = alert ? alert->getTag() : 0;
        if (tag != 9 && tag != 10) return LevelInfoLayer::FLAlert_Clicked(alert, btn2);
        if (!btn2) {
            if (g_uiArmedLevel == m_level) g_uiArmedLevel = nullptr;
            return LevelInfoLayer::FLAlert_Clicked(alert, btn2);
        }
        playmenu::g_passing = true;
        LevelInfoLayer::FLAlert_Clicked(alert, btn2);
        playmenu::g_passing = false;
    }
};

// The main-level wheel. The page past the last level (id -1) and the tower's (-2) are not
// levels; a level still locked behind secret coins gets the game's own "Locked" alert.
class $modify(PlayMenuLevelPage, LevelPage) {
    GDSOLVER_HOOK_GUARD()
    void onPlay(CCObject* sender) {
        const int id = m_level ? m_level->m_levelID.value() : -1;
        const bool locked = m_level && m_level->m_requiredCoins
                                           > GameStatsManager::sharedState()->getStat("8");
        if (!playmenu::wanted() || m_isBusy || id <= 0 || locked
            || !playmenu::open(this, m_level, sender, true))
            LevelPage::onPlay(sender);
    }
};

// A locally saved level. Its onPlay sets m_exiting and leaves; a second press finds it set.
class $modify(PlayMenuEditLevelLayer, EditLevelLayer) {
    GDSOLVER_HOOK_GUARD()
    void onPlay(CCObject* sender) {
        if (!playmenu::wanted() || m_exiting || !m_level
            || !playmenu::open(this, m_level, sender, false))
            EditLevelLayer::onPlay(sender);
    }
};

// ---- Hold Play to open the menu ----------------------------------------------------------------
// With the setting "play-menu" off a click on a level's play button plays the level, as without the mod, and the menu opens when
// the button is HELD instead: so a way to the menu is always left, whichever way the setting stands, and the setting can be turned
// back from the menu itself (Options). While the button is held a ring fills around it (a cocos CCDrawNode, drawn from the
// button's own content size: a circle for a round button -- the online / saved level's page -- and the outline of the whole area
// for a wide one -- the main-level wheel's page, which is itself the button); when it is full the ring flashes and the menu opens,
// and the release that follows does not also play. Let go early and the ring is gone and the release is a plain click.
//
// The three buttons are found as the game builds them, not by their handler: the play menu of a LevelInfoLayer, the level menu of a
// LevelPage, and the biggest button of an EditLevelLayer's button menu.
namespace playhold {

constexpr float kSeconds = 0.6f;        // how long a hold takes to count
constexpr float kFlashSeconds = 0.28f;  // the ring's flash when it is full
constexpr int kTag = 0x504c48;          // "PLH": the effect's tag on the button

inline CCMenuItemSpriteExtra* g_swallow = nullptr;   // a hold opened the menu: the release that follows must not also play

enum class Kind { None, Info, Page, Edit };

// Which of the three screens this button is the play button of (and the layer), or None.
inline Kind kindOf(CCMenuItemSpriteExtra* it, cocos2d::CCNode** layerOut) {
    using namespace cocos2d;
    CCNode* menu = it->getParent();
    CCNode* layer = menu ? menu->getParent() : nullptr;
    *layerOut = layer;
    if (!layer) return Kind::None;
    if (auto* li = geode::cast::typeinfo_cast<LevelInfoLayer*>(layer))
        return menu == li->m_playBtnMenu ? Kind::Info : Kind::None;
    if (auto* lp = geode::cast::typeinfo_cast<LevelPage*>(layer))
        return menu == lp->m_levelMenu ? Kind::Page : Kind::None;
    if (auto* el = geode::cast::typeinfo_cast<EditLevelLayer*>(layer)) {
        if (menu != el->m_buttonMenu) return Kind::None;
        // The play button is the biggest of the page's buttons.
        float best = 0.f;
        CCNode* biggest = nullptr;
        for (auto* c : CCArrayExt<CCNode*>(menu->getChildren())) {
            auto* b = geode::cast::typeinfo_cast<CCMenuItemSpriteExtra*>(c);
            if (!b) continue;
            const auto s = b->getContentSize();
            if (s.width * s.height > best) { best = s.width * s.height; biggest = b; }
        }
        return biggest == it ? Kind::Edit : Kind::None;
    }
    return Kind::None;
}

// Whether the game would start a level from this press at all (the early-outs of each onPlay, as the hooks above test them), and
// the menu opening if it would.
inline bool canOpen(Kind k, cocos2d::CCNode* layer) {
    switch (k) {
        case Kind::Info: {
            auto* li = static_cast<LevelInfoLayer*>(layer);
            return !li->m_isBusy && li->m_enterTransitionFinished && li->m_level && !li->shouldDownloadLevel();
        }
        case Kind::Page: {
            auto* lp = static_cast<LevelPage*>(layer);
            const int id = lp->m_level ? lp->m_level->m_levelID.value() : -1;
            const bool locked = lp->m_level && lp->m_level->m_requiredCoins > GameStatsManager::sharedState()->getStat("8");
            return !lp->m_isBusy && id > 0 && !locked;
        }
        case Kind::Edit: {
            auto* el = static_cast<EditLevelLayer*>(layer);
            return !el->m_exiting && el->m_level;
        }
        default: return false;
    }
}
inline bool open(Kind k, cocos2d::CCNode* layer, CCMenuItemSpriteExtra* it) {
    if (!canOpen(k, layer)) return false;
    switch (k) {
        case Kind::Info: { auto* l = static_cast<LevelInfoLayer*>(layer); return playmenu::open(l, l->m_level, it, false); }
        case Kind::Page: { auto* l = static_cast<LevelPage*>(layer); return playmenu::open(l, l->m_level, it, true); }
        case Kind::Edit: { auto* l = static_cast<EditLevelLayer*>(layer); return playmenu::open(l, l->m_level, it, false); }
        default: return false;
    }
}

// The effect: a node on the button, centred on it, that draws the ring and keeps the time.
class Driver : public cocos2d::CCNode {
public:
    static Driver* create(CCMenuItemSpriteExtra* item, Kind kind, cocos2d::CCNode* layer) {
        auto* r = new Driver();
        if (r->init(item, kind, layer)) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
    bool fired() const { return m_fired; }
    void cancel() { this->removeFromParent(); }

protected:
    CCMenuItemSpriteExtra* m_item = nullptr;   // the node this is a child of: not retained
    Kind m_kind = Kind::None;
    cocos2d::CCNode* m_layer = nullptr;        // ditto
    cocos2d::CCDrawNode* m_draw = nullptr;
    cocos2d::CCSize m_size;
    bool m_round = false;
    float m_t = 0.f, m_flash = 0.f;
    bool m_fired = false;

    bool init(CCMenuItemSpriteExtra* item, Kind kind, cocos2d::CCNode* layer) {
        using namespace cocos2d;
        if (!CCNode::init()) return false;
        m_item = item;
        m_kind = kind;
        m_layer = layer;
        m_size = item->getContentSize();
        const float big = std::max(m_size.width, m_size.height);
        m_round = big > 0.f && std::abs(m_size.width - m_size.height) <= 0.12f * big;   // a round button's box is a square
        this->setPosition(ccp(m_size.width / 2.f, m_size.height / 2.f));
        this->setTag(kTag);
        m_draw = CCDrawNode::create();
        this->addChild(m_draw);
        this->scheduleUpdate();
        redraw(0.f, 1.f);
        return true;
    }

    // The ring: a faint track all the way round and the bright part up to `fraction`, clockwise from the top. All of it inside the
    // button's own box (a margin in from the edge), in coordinates about its centre.
    void redraw(float fraction, float alpha) {
        using namespace cocos2d;
        m_draw->clear();
        const float margin = 2.5f, thick = 1.7f;
        const ccColor4F track{1.f, 1.f, 1.f, 0.22f * alpha};
        const ccColor4F bar{1.f, 0.93f, 0.3f, alpha};
        if (m_round) {
            const float r = std::min(m_size.width, m_size.height) / 2.f - margin;
            const int total = 72;
            auto at = [&](int i) {
                const float a = 3.14159265f / 2.f - 2.f * 3.14159265f * (float(i) / total);
                return ccp(std::cos(a) * r, std::sin(a) * r);
            };
            for (int i = 0; i < total; ++i) m_draw->drawSegment(at(i), at(i + 1), thick, track);
            const int n = int(fraction * total + 0.5f);
            for (int i = 0; i < n; ++i) m_draw->drawSegment(at(i), at(i + 1), thick, bar);
        } else {
            const float hw = m_size.width / 2.f - margin, hh = m_size.height / 2.f - margin;
            const CCPoint c[5] = {ccp(-hw, hh), ccp(hw, hh), ccp(hw, -hh), ccp(-hw, -hh), ccp(-hw, hh)};   // clockwise from the top-left
            const float side[4] = {2 * hw, 2 * hh, 2 * hw, 2 * hh};
            const float L = side[0] + side[1] + side[2] + side[3];
            for (int e = 0; e < 4; ++e) m_draw->drawSegment(c[e], c[e + 1], thick, track);
            float left = fraction * L;
            for (int e = 0; e < 4 && left > 0.f; ++e) {
                const float f = std::min(1.f, left / side[e]);
                m_draw->drawSegment(c[e], ccp(c[e].x + (c[e + 1].x - c[e].x) * f, c[e].y + (c[e + 1].y - c[e].y) * f), thick, bar);
                left -= side[e];
            }
        }
    }

    void update(float dt) override {
        if (!m_fired) {
            m_t += dt;
            redraw(std::min(1.f, m_t / kSeconds), 1.f);
            if (m_t >= kSeconds) {
                m_fired = true;
                // The hold counts: open the menu now, and keep the release that follows from also playing.
                if (open(m_kind, m_layer, m_item)) g_swallow = m_item;
                else this->removeFromParent();   // nothing to open (the game would not play it either)
            }
        } else {
            m_flash += dt;
            const float k = m_flash / kFlashSeconds;
            if (k >= 1.f) { this->removeFromParent(); return; }
            redraw(1.f, 1.f - k);
            this->setScale(1.f + 0.1f * k);
        }
    }
};

inline void onSelected(CCMenuItemSpriteExtra* it) {
    g_swallow = nullptr;   // a stale one from a hold whose release never came
    if (!playmenu::holdOpens()) return;
    cocos2d::CCNode* layer = nullptr;
    const Kind k = kindOf(it, &layer);
    if (k == Kind::None || !canOpen(k, layer)) return;
    if (it->getChildByTag(kTag)) return;
    if (auto* d = Driver::create(it, k, layer)) it->addChild(d, 100);
}

inline void onUnselected(CCMenuItemSpriteExtra* it) {
    // Let go: before the ring is full it is gone and the release is a plain click; after, it is already flashing out on its own.
    if (auto* d = geode::cast::typeinfo_cast<Driver*>(it->getChildByTag(kTag)))
        if (!d->fired()) d->cancel();
}

inline bool swallow(CCMenuItemSpriteExtra* it) {
    if (g_swallow != it) return false;
    g_swallow = nullptr;
    return true;
}

}  // namespace playhold

class $modify(PlayHoldItem, CCMenuItemSpriteExtra) {
    GDSOLVER_HOOK_GUARD()
    void selected() {
        CCMenuItemSpriteExtra::selected();
        playhold::onSelected(this);
    }
    void unselected() {
        CCMenuItemSpriteExtra::unselected();
        playhold::onUnselected(this);
    }
    void activate() {
        if (playhold::swallow(this)) return;   // the hold opened the menu: this release is not a press
        CCMenuItemSpriteExtra::activate();
    }
};

// Diagnostic, cfg `uishow=infoplay[:<stars>][:z]`: the real route to the Play menu of an online / downloaded level, short of the click. A level (cfg
// `levelfile`, cfg `level` for its id, <stars> stars, default 0) is opened on a LevelInfoLayer the way the game opens one, and once the page has come in
// onPlay is called on it -- the hooked one above, so "play menu: lv<N> checked" in the Geode log (or its absence) is the answer, and the result lines say
// what the hook saw: the layer's m_isBusy and m_enterTransitionFinished by the bindings, and the bytes at +0x27d and +0x285. (Written for the update
// of 2.209: the hook read m_enterTransitionFinished at the old build's offset, which in the update is a byte of m_orbsIcon, the sprite pointer's byte 5,
// zero whenever that address is below 2^40.) With `:z` the byte at +0x27d is set to 0 just before the press: the case of the update's old offset reading a zero, made on purpose (it corrupts
// m_orbsIcon, which nothing reads before the process is closed). LevelInfoLayer::scene has no Windows address in the bindings, so its place in each build is here.
// Windows only: the two addresses are Windows RVAs and the bytes read are that layout's.
#if GEODE_COMP_GD_VERSION >= 22090 && defined(GEODE_IS_WINDOWS)
namespace infoplay {
inline void run(int stars, bool zero27d) {
    if (g_cfg.levelFile.empty()) { writeResult("infoplay: no cfg levelfile"); return; }
    std::ifstream f(g_cfg.levelFile, std::ios::binary);
    const std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto* level = GJGameLevel::create();
    level->m_levelName = "preview";
    level->m_levelID = g_cfg.levelId;
    level->m_levelType = GJLevelType::Saved;
    level->m_levelString = gdcompat::compressLevelString(raw);
    level->m_stars = stars;
    using SceneFn = cocos2d::CCScene* (*)(GJGameLevel*, bool);
    const auto scene = reinterpret_cast<SceneFn>(geode::base::get() + (GEODE_COMP_GD_VERSION >= 22091 ? 0x41bc20 : 0x418ec0));
    CCDirector::sharedDirector()->replaceScene(scene(level, false));
    writeResult("infoplay: lv" + std::to_string(g_cfg.levelId) + " stars=" + std::to_string(stars) + " opened");
    std::thread([id = (int)g_cfg.levelId, stars, zero27d] {
        std::this_thread::sleep_for(std::chrono::seconds(4));
        Loader::get()->queueInMainThread([id, stars, zero27d] {
            auto* running = CCDirector::sharedDirector()->getRunningScene();
            LevelInfoLayer* layer = nullptr;
            if (running)
                for (auto* c : CCArrayExt<CCNode*>(running->getChildren()))
                    if (auto* l = typeinfo_cast<LevelInfoLayer*>(c)) layer = l;
            if (!layer) { writeResult("infoplay: lv" + std::to_string(id) + " no LevelInfoLayer in the running scene"); return; }
            auto* raw = reinterpret_cast<unsigned char*>(layer);
            if (zero27d) raw[0x27d] = 0;
            writeResult("infoplay: lv" + std::to_string(id) + " stars=" + std::to_string(stars) + " m_isBusy=" + std::to_string((int)layer->m_isBusy)
                        + " m_enterTransitionFinished(bindings)=" + std::to_string((int)layer->m_enterTransitionFinished)
                        + " byte[0x27d]=" + std::to_string((int)raw[0x27d]) + " byte[0x285]=" + std::to_string((int)raw[0x285])
                        + " m_level=" + std::to_string(layer->m_level != nullptr ? 1 : 0) + (zero27d ? " (byte[0x27d] forced to 0)" : ""));
            layer->onPlay(nullptr);
            writeResult("infoplay: lv" + std::to_string(id) + " onPlay returned");
        });
    }).detach();
}
}  // namespace infoplay
#endif

// Diagnostic, cfg `uishow=<kind>` (default none): one of the popups above over the main menu 3 s after it appears, so a layout can be looked at
// (and photographed) without playing to it. info0 / info1 / info2 are Options' (i) texts; options is the Options popup with every choice moved off its
// default; info3 is the Hold Play row's; menu is the Solve menu for cfg level (a main level) or levelfile (a custom one), also with Options moved off the defaults.
// press is the player's route without the clicks: the menu for that level, in the mode cfg `uimode` names (1 Replay, 2 Solve), Start
// pressed, and the level entered through the play menu's own arming (g_uiArmedLevel), with the saved choices left as they are.
class $modify(PlayMenuPreview, MenuLayer) {
    GDSOLVER_HOOK_GUARD()
    bool init() {
        if (!MenuLayer::init()) return false;
        static bool once = false;
        if (!once) {
            once = true;
            this->scheduleOnce(schedule_selector(PlayMenuPreview::preview), 3.f);
        }
        return true;
    }

    void preview(float) {
        const std::string kind = g_cfg.uiShow;
        if (kind.empty()) return;
#if GEODE_COMP_GD_VERSION >= 22090 && defined(GEODE_IS_WINDOWS)
        if (kind.rfind("infoplay", 0) == 0) {
            infoplay::run(kind.size() > 9 && kind[8] == ':' ? std::atoi(kind.c_str() + 9) : 0,
                          kind.size() >= 2 && kind.compare(kind.size() - 2, 2, ":z") == 0);
            return;
        }
#endif
        if (kind == "info0") { playmenu::showInfo("Section search", playmenu::secSolveDetails()); return; }
        if (kind == "info1") { playmenu::showInfo("Avoid glitches", playmenu::glitchDetails()); return; }
        if (kind == "info2") { playmenu::showInfo("Search", playmenu::searchDetails()); return; }
        if (kind == "info3") { playmenu::showInfo("Hold Play to open this menu", playmenu::holdPlayDetails()); return; }
        if (kind == "info4") { playmenu::showInfo("Fixed replay step", playmenu::replayStepDetails()); return; }
        if (kind == "optionsreplay") {
            if (auto* o = playmenu::Options::createReplay(true, g_cfg.levelId, "Preview", true, nullptr)) o->show();
            return;
        }
        if (kind == "options") {
            if (auto* o = playmenu::Options::create(UI_GLITCH_WAVE, UI_SEARCH_BEAM, false, false, -1, -1, 1000.f, {250.f, 700.f}, nullptr)) o->show();
            return;
        }
        if (kind == "infolong") {   // a text longer than the window, to see the scroll and its bar
            auto v = playmenu::glitchDetails();
            for (auto s : playmenu::searchDetails()) v.push_back(s);
            for (auto s : playmenu::secSolveDetails()) v.push_back(s);
            playmenu::showInfo("Avoid glitches", v);
            return;
        }
        if (kind != "menu" && kind != "menuinfo" && kind != "press" && kind != "pressstep") return;
        // `press` leaves the saved choices alone: it is the player's route, not a layout photograph. `pressstep` is `press` with the
        // Replay form's Fixed replay step chosen first (the saved value the menu reads), to reach the option without a click.
        const bool press = kind == "press" || kind == "pressstep";
        if (kind == "pressstep") Mod::get()->setSavedValue<bool>("play-replaystep", true);
        if (!press) {
            Mod::get()->setSavedValue<int>("play-glitch-mode", UI_GLITCH_WAVE);
            Mod::get()->setSavedValue<bool>("play-secsolve", false);
            Mod::get()->setSavedValue<int>("play-search", UI_SEARCH_BEAM);
        }
        GJGameLevel* level = nullptr;
        bool mainLevel = false;
        if (!g_cfg.levelFile.empty()) {
            std::ifstream f(g_cfg.levelFile, std::ios::binary);
            const std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            level = GJGameLevel::create();
            level->m_levelName = "preview";
            level->m_levelID = g_cfg.levelId;
            level->m_levelType = GJLevelType::Editor;
            level->m_levelString = gdcompat::compressLevelString(raw);
        } else {
            level = GameLevelManager::get()->getMainLevel(g_cfg.levelId, false);
            mainLevel = true;
        }
        if (!level) return;
        if (press) {
            // The level page's own press ends in the same scene: the play menu is the only thing between this and the layer.
            auto enter = [level] {
                CCDirector::sharedDirector()->replaceScene(
                    CCTransitionFade::create(0.5f, PlayLayer::scene(level, false)));
            };
            if (auto* p = playmenu::Popup::create(level, playmenu::readLevel(level, mainLevel), enter)) {
                p->show();
                p->pressStart(g_uiMode);   // cfg uimode: 1 Replay, 2 Solve
            }
            return;
        }
        if (auto* p = playmenu::Popup::create(level, playmenu::readLevel(level, mainLevel), [] {})) {
            p->show();
            p->previewMode(UI_MODE_SOLVE, kind == "menuinfo");
        }
    }
};
