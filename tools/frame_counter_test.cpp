// Standalone unit tests for src/mod/frame_counter_math.hpp:
// NaNDL Precision (sigma/s), Hardness [1..10], ding pitch monotonicity, and .fpc roundtrip.
//
//   cmake --build build-dp --config Release --target framecounttest
//   build-dp/Release/framecounttest.exe

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

#include "mod/frame_counter_math.hpp"

using namespace p1::framecount;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main() {
    // 1. Empty or >maxWin-only clicks give L* = 0.0 and hardness = 1.
    {
        std::vector<ClickWindow> wide;
        for (int i = 0; i < 10; ++i) {
            ClickWindow c;
            c.index = i;
            c.pressTick = (i + 1) * 240;
            c.window = 14;
            wide.push_back(c);
        }
        const double L = computePrecisionSigma(wide, wide.size(), 10);
        CHECK(L == 0.0);
        CHECK(computeHardness1To10(L) == 1);
    }

    // 2. Synthetic Sakupen End bucket distribution reproduces ~282.64 sigma/s.
    {
        const int counts[11] = {0, 0, 14, 79, 98, 85, 251, 109, 117, 106, 242};
        int total = 0;
        for (int w = 2; w <= 10; ++w) total += counts[w];
        std::vector<ClickWindow> clicks;
        clicks.reserve(total);
        int idx = 0;
        for (int w = 2; w <= 10; ++w) {
            for (int k = 0; k < counts[w]; ++k) {
                ++idx;
                ClickWindow c;
                c.index = idx - 1;
                c.pressTick = static_cast<int>(std::llround((90.0 * idx / total) * 240.0));
                c.window = w;
                clicks.push_back(c);
            }
        }
        const double L = computePrecisionSigma(clicks, clicks.size(), 10);
        CHECK(L > 275.0 && L < 290.0);
        CHECK(computeHardness1To10(L) == 9 || computeHardness1To10(L) == 10);
    }

    // 3. Progressive precision stays 0 while wide, jumps on first tight click, and climbs on 1f.
    {
        CountFile cf;
        cf.summary.totalClicks = 4;
        ClickWindow c0; c0.index = 0; c0.pressTick = 240; c0.window = 15;
        ClickWindow c1; c1.index = 1; c1.pressTick = 480; c1.window = 9;
        ClickWindow c2; c2.index = 2; c2.pressTick = 960; c2.window = 1;
        ClickWindow c3; c3.index = 3; c3.pressTick = 1200; c3.window = 1;
        cf.clicks = {c0, c1, c2, c3};
        recomputeSummary(cf, 10);
        CHECK(cf.clicks[0].progPrecision == 0.0);
        CHECK(cf.clicks[1].progPrecision > 0.0);
        CHECK(cf.clicks[2].progPrecision > cf.clicks[1].progPrecision);
        CHECK(cf.clicks[3].progPrecision > cf.clicks[2].progPrecision);
        CHECK(cf.summary.precisionSigma == cf.clicks[3].progPrecision);
        CHECK(cf.summary.bins[1] == 2 && cf.summary.bins[9] == 1 && cf.summary.bins[15] == 1);
    }

    // 4. Hardness monotonicity across L values and clamping in [1..10].
    {
        CHECK(computeHardness1To10(0.0) == 1);
        CHECK(computeHardness1To10(5.0) == 1);
        CHECK(computeHardness1To10(40.0) >= 5 && computeHardness1To10(40.0) <= 6);
        CHECK(computeHardness1To10(350.0) == 10);
        CHECK(computeHardness1To10(1500.0) == 10);
        int prev = 1;
        for (double L : {5.0, 15.0, 40.0, 100.0, 220.0, 400.0}) {
            const int h = computeHardness1To10(L);
            CHECK(h >= prev && h >= 1 && h <= 10);
            prev = h;
        }
    }

    // 5. Ding pitch strictly decreases as window tightens 10 -> 1.
    {
        for (int w = 1; w < 10; ++w) {
            CHECK(dingPitchForWindow(w) < dingPitchForWindow(w + 1));
        }
    }

    // 6. .fpc write/read summary + full file roundtrip.
    {
        const auto tmpDir = std::filesystem::temp_directory_path() / "gdsolver_fpc_test";
        std::filesystem::create_directories(tmpDir);
        const std::string fakeSol = (tmpDir / "solution_lv999999_human.txt").string();
        CountFile cf;
        cf.summary.totalClicks = 2;
        cf.summary.earlyExit = true;
        cf.summary.stopTick = 600;
        cf.summary.stopX = 1234.5f;
        cf.summary.stopPct = 42.5f;
        cf.summary.rangePartial = true;
        cf.summary.rangeStartIdx = 1;
        cf.summary.rangeEndIdx = 3;
        cf.summary.rangeStartX = 450.5f;
        cf.summary.rangeEndX = 2450.25f;
        cf.summary.rangeStartTick = 120;
        cf.summary.rangeEndTick = 900;
        ClickWindow a{0, 120, 132, false, 300.f, 105.f, 1, 2, 4, 0.0};
        ClickWindow b{1, 500, 505, false, 950.f, 210.f, 0, 0, 1, 0.0};
        cf.clicks = {a, b};
        recomputeSummary(cf, 10);
        CHECK(writeCountFile(fakeSol, cf));

        CountSummary sumOut;
        CHECK(readCountSummary(fakeSol, sumOut));
        CHECK(sumOut.valid && sumOut.earlyExit && sumOut.stopTick == 600);
        CHECK(sumOut.rangePartial && sumOut.rangeStartIdx == 1 && sumOut.rangeEndIdx == 3);
        CHECK(std::abs(sumOut.rangeStartX - 450.5f) < 1e-2f);
        CHECK(std::abs(sumOut.rangeEndX - 2450.25f) < 1e-2f);
        CHECK(sumOut.rangeStartTick == 120 && sumOut.rangeEndTick == 900);
        CHECK(sumOut.hardness == cf.summary.hardness);
        CHECK(std::abs(sumOut.precisionSigma - cf.summary.precisionSigma) < 1e-4);

        CountFile fullOut;
        CHECK(readCountFile(fakeSol, fullOut));
        CHECK(fullOut.clicks.size() == 2);
        CHECK(fullOut.clicks[1].window == 1 && fullOut.clicks[1].pressTick == 500);
        CHECK(deleteLevelCounts(tmpDir.string(), 999999) == 1);
        std::error_code ec;
        std::filesystem::remove_all(tmpDir, ec);
    }

    // 7. Run-relative precision matches shifted Start-SP runs to unshifted 0% runs.
    {
        std::vector<ClickWindow> baseClicks, shiftedClicks;
        for (int i = 0; i < 6; ++i) {
            ClickWindow c;
            c.index = i;
            c.pressTick = 120 * (i + 1);
            c.window = (i % 2 == 0) ? 1 : 2;
            baseClicks.push_back(c);
            c.pressTick += 12000;
            shiftedClicks.push_back(c);
        }
        const double lBase = computePrecisionSigma(baseClicks, baseClicks.size(), 10, 0);
        const double lShifted = computePrecisionSigma(shiftedClicks, shiftedClicks.size(), 10, 12000);
        CHECK(lBase > 0.0 && std::abs(lBase - lShifted) < 1e-9);
    }

    if (g_fail) {
        std::printf("framecounttest: %d failures\n", g_fail);
        return 1;
    }
    std::printf("framecounttest: ok\n");
    return 0;
}
