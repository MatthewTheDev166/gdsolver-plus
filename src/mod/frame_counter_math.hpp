#pragma once
// Pure C++ frame-window counter math, NaNDL precision solver, hardness curve, and .fpc I/O.
// Kept free of Geode/Cocos headers so standalone CLI unit tests compile cleanly.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace p1::framecount {

struct ClickWindow {
    int index = 0;
    int pressTick = 0;
    int releaseTick = 0;
    bool isRelease = false;
    bool isP2 = false;
    float x = 0.f;
    float y = 0.f;
    int earlyOk = 0;
    int lateOk = 0;
    int window = 1;
    double progPrecision = 0.0;
    // Non-serialized neighbor bounds computed from paired per-player press spans.
    int prevBoundTick = 0;
    int nextPressTick = 0;
};

struct CountSummary {
    bool valid = false;
    int totalClicks = 0;
    int countedClicks = 0;
    bool earlyExit = false;
    int stopTick = 0;
    float stopX = 0.f;
    float stopPct = 0.f;
    int maxWinUsed = 10;
    double precisionSigma = 0.0;
    double peakCps = 0.0;
    int hardness = 1;
    bool rangePartial = false;
    int rangeStartIdx = -1;
    int rangeEndIdx = -1;
    float rangeStartX = -1.f;
    float rangeEndX = -1.f;
    int rangeStartTick = 0;
    int rangeEndTick = 0;
    std::array<int, 16> bins{};   // bins[1..15] counts exact windows
};

struct CountFile {
    CountSummary summary;
    std::vector<ClickWindow> clicks;
};

inline std::string countFilePath(const std::string& solPath) {
    return solPath + ".fpc";
}

// Monotonic playback speed multiplier for ding.mp3: harder (smaller window) = deeper pitch.
inline float dingPitchForWindow(int w) {
    switch (std::clamp(w, 1, 15)) {
        case 1: return 0.56f;
        case 2: return 0.63f;
        case 3: return 0.70f;
        case 4: return 0.77f;
        case 5: return 0.84f;
        case 6: return 0.88f;
        case 7: return 0.94f;
        case 8: return 0.98f;
        case 9: return 1.04f;
        case 10: return 1.08f;
        default: return 1.12f;
    }
}

// NaNDL expected completion time E[T_C(L)] in seconds for a sequence of (t_i, N_i) timings
// at f = 240 Hz (https://nandl.pages.dev/#formula).
inline double expectedCompletionSec(const std::vector<std::pair<double, int>>& tight, double L) {
    constexpr double kInvSqrt2 = 0.70710678118654752440;
    double r = 1.0;
    double eta = 0.0;
    for (const auto& [t, N] : tight) {
        const double w = static_cast<double>(N) / 240.0;
        const double s = 0.5 * w * L;
        const double p = std::clamp(std::erf(s * kInvSqrt2), 1e-300, 1.0);
        const double q = 1.0 - p;
        eta += t * r * q;
        r *= p;
    }
    const double tN = tight.back().first;
    const double pC = r;
    if (pC <= 1e-300) return 1e300;
    eta += tN * pC;
    return eta / pC;
}

// Solve L* = { L in R : E[T_C(L)] = 86400s (24h) } on the prefix clicks[0..prefixCount).
// Only inputs within [1, maxWin] contribute, matching frame-window counters so easy
// opening sections remain at 0.00 until tight clicks appear.
inline double computePrecisionSigma(const std::vector<ClickWindow>& clicks, size_t prefixCount, int maxWin,
                                    int baseTick = 0) {
    std::vector<std::pair<double, int>> tight;
    const size_t lim = std::min(prefixCount, clicks.size());
    tight.reserve(lim);
    const int origin = std::max(0, baseTick);
    for (size_t i = 0; i < lim; ++i) {
        const auto& c = clicks[i];
        if (c.window >= 1 && c.window <= maxWin) {
            const int relTick = std::max(1, c.pressTick - origin);
            const double tSec = static_cast<double>(relTick) / 240.0;
            tight.emplace_back(tSec, c.window);
        }
    }
    if (tight.empty()) return 0.0;
    double lo = 1e-4, hi = 1e5;
    while (expectedCompletionSec(tight, hi) > 86400.0 && hi < 1e8) {
        hi *= 2.0;
    }
    for (int it = 0; it < 80; ++it) {
        const double mid = 0.5 * (lo + hi);
        if (expectedCompletionSec(tight, mid) > 86400.0) lo = mid;
        else hi = mid;
    }
    return 0.5 * (lo + hi);
}

// Smoothly maps NaNDL precision (sigma/s) to a 1..10 Hardness rating.
inline int computeHardness1To10(double precisionSigma) {
    if (precisionSigma <= 5.0) return 1;
    const double num = std::log10(precisionSigma / 5.0);
    const double den = std::log10(350.0 / 5.0);
    const double raw = 1.0 + 9.0 * (num / den);
    return std::clamp(static_cast<int>(std::lround(raw)), 1, 10);
}

// Recomputes bins, progressive prefix precision, final precisionSigma, peakCps, and hardness for `cf`.
inline void recomputeSummary(CountFile& cf, int maxWin) {
    maxWin = std::clamp(maxWin, 1, 15);
    cf.summary.bins.fill(0);
    cf.summary.maxWinUsed = maxWin;
    cf.summary.countedClicks = static_cast<int>(cf.clicks.size());

    double lastSigma = 0.0;
    std::vector<int> pressTicks;
    pressTicks.reserve(cf.clicks.size());
    for (size_t i = 0; i < cf.clicks.size(); ++i) {
        auto& c = cf.clicks[i];
        if (!c.isRelease) pressTicks.push_back(c.pressTick);
        if (c.window >= 1 && c.window <= 15) {
            ++cf.summary.bins[c.window];
        }
        if (c.window >= 1 && c.window <= maxWin) {
            lastSigma = computePrecisionSigma(cf.clicks, i + 1, maxWin, cf.summary.rangeStartTick);
        }
        c.progPrecision = lastSigma;
    }
    std::sort(pressTicks.begin(), pressTicks.end());
    size_t peak = 0;
    size_t left = 0;
    for (size_t right = 0; right < pressTicks.size(); ++right) {
        while (pressTicks[right] - pressTicks[left] >= 240) ++left;
        peak = std::max(peak, right - left + 1);
    }
    cf.summary.peakCps = static_cast<double>(peak);
    cf.summary.precisionSigma = lastSigma;
    cf.summary.hardness = computeHardness1To10(lastSigma);
    cf.summary.valid = true;
}

inline bool writeCountFile(const std::string& solPath, const CountFile& cf) {
    if (solPath.empty()) return false;
    const std::string path = countFilePath(solPath);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << "fpc_v=1\n";
        f << "totalClicks=" << cf.summary.totalClicks << "\n";
        f << "countedClicks=" << cf.summary.countedClicks << "\n";
        f << "earlyExit=" << (cf.summary.earlyExit ? 1 : 0) << "\n";
        f << "stopTick=" << cf.summary.stopTick << "\n";
        f << "stopX=" << cf.summary.stopX << "\n";
        f << "stopPct=" << cf.summary.stopPct << "\n";
        f << "maxWinUsed=" << cf.summary.maxWinUsed << "\n";
        f << "precisionSigma=" << cf.summary.precisionSigma << "\n";
        f << "peakCps=" << cf.summary.peakCps << "\n";
        f << "hardness=" << cf.summary.hardness << "\n";
        f << "rangePartial=" << (cf.summary.rangePartial ? 1 : 0) << "\n";
        f << "rangeStartIdx=" << cf.summary.rangeStartIdx << "\n";
        f << "rangeEndIdx=" << cf.summary.rangeEndIdx << "\n";
        f << "rangeStartX=" << cf.summary.rangeStartX << "\n";
        f << "rangeEndX=" << cf.summary.rangeEndX << "\n";
        f << "rangeStartTick=" << cf.summary.rangeStartTick << "\n";
        f << "rangeEndTick=" << cf.summary.rangeEndTick << "\n";
        f << "bins=";
        for (int w = 1; w <= 15; ++w) {
            f << (w > 1 ? "," : "") << cf.summary.bins[w];
        }
        f << "\n";
        for (const auto& c : cf.clicks) {
            f << "c," << c.index << "," << c.pressTick << "," << c.releaseTick << ","
              << (c.isRelease ? 1 : 0) << "," << c.x << "," << c.y << ","
              << c.earlyOk << "," << c.lateOk << "," << c.window << ","
              << c.progPrecision << "," << (c.isP2 ? 1 : 0) << "\n";
        }
        if (!f.good()) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
    return !ec;
}

inline bool parseSummaryLine(const std::string& line, CountSummary& s) {
    const auto eq = line.find('=');
    if (eq == std::string::npos) return false;
    const std::string key = line.substr(0, eq);
    const std::string val = line.substr(eq + 1);
    if (key == "totalClicks") s.totalClicks = std::atoi(val.c_str());
    else if (key == "countedClicks") s.countedClicks = std::atoi(val.c_str());
    else if (key == "earlyExit") s.earlyExit = (std::atoi(val.c_str()) != 0);
    else if (key == "stopTick") s.stopTick = std::atoi(val.c_str());
    else if (key == "stopX") s.stopX = std::strtof(val.c_str(), nullptr);
    else if (key == "stopPct") s.stopPct = std::strtof(val.c_str(), nullptr);
    else if (key == "maxWinUsed") s.maxWinUsed = std::clamp(std::atoi(val.c_str()), 1, 15);
    else if (key == "precisionSigma") s.precisionSigma = std::strtod(val.c_str(), nullptr);
    else if (key == "peakCps") s.peakCps = std::strtod(val.c_str(), nullptr);
    else if (key == "hardness") s.hardness = std::clamp(std::atoi(val.c_str()), 1, 10);
    else if (key == "rangePartial") s.rangePartial = (std::atoi(val.c_str()) != 0);
    else if (key == "rangeStartIdx") s.rangeStartIdx = std::atoi(val.c_str());
    else if (key == "rangeEndIdx") s.rangeEndIdx = std::atoi(val.c_str());
    else if (key == "rangeStartX") s.rangeStartX = std::strtof(val.c_str(), nullptr);
    else if (key == "rangeEndX") s.rangeEndX = std::strtof(val.c_str(), nullptr);
    else if (key == "rangeStartTick") s.rangeStartTick = std::max(0, std::atoi(val.c_str()));
    else if (key == "rangeEndTick") s.rangeEndTick = std::max(0, std::atoi(val.c_str()));
    else if (key == "bins") {
        std::istringstream ss(val);
        std::string tok;
        int w = 1;
        while (std::getline(ss, tok, ',') && w <= 15) {
            s.bins[w++] = std::atoi(tok.c_str());
        }
    } else if (key == "fpc_v") {
        s.valid = true;
    }
    return true;
}

inline bool readCountSummary(const std::string& solPath, CountSummary& out) {
    out = CountSummary{};
    std::ifstream f(countFilePath(solPath), std::ios::binary);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line.rfind("c,", 0) == 0) break;
        parseSummaryLine(line, out);
    }
    return out.valid;
}

inline bool readCountFile(const std::string& solPath, CountFile& out) {
    out = CountFile{};
    std::ifstream f(countFilePath(solPath), std::ios::binary);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line.rfind("c,", 0) == 0) {
            ClickWindow c{};
            int rel = 0;
            int p2 = 0;
            if (std::sscanf(line.c_str(), "c,%d,%d,%d,%d,%f,%f,%d,%d,%d,%lf,%d",
                            &c.index, &c.pressTick, &c.releaseTick, &rel,
                            &c.x, &c.y, &c.earlyOk, &c.lateOk, &c.window,
                            &c.progPrecision, &p2) >= 9) {
                c.isRelease = (rel != 0);
                c.isP2 = (p2 != 0);
                out.clicks.push_back(c);
            }
        } else {
            parseSummaryLine(line, out.summary);
        }
    }
    return out.summary.valid;
}

inline int deleteLevelCounts(const std::string& dataDir, int levelId) {
    const std::string prefix = "solution_lv" + std::to_string(levelId) + "_";
    int removed = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dataDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string fname = entry.path().filename().string();
        if (fname.rfind(prefix, 0) == 0 && fname.size() > 4
            && fname.compare(fname.size() - 4, 4, ".fpc") == 0) {
            if (std::filesystem::remove(entry.path(), ec)) ++removed;
        }
    }
    return removed;
}

}  // namespace p1::framecount
