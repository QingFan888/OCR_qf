// tests/unit/status_layout_test.cpp
// 状态行布局纯逻辑回归测试（2026-12-09 状态栏文字显示 bug 修复，第二版）。
//
// 背景：状态栏文字显示不全、模糊。第一版把字号钳死在 [11,16]，方向错了——
// 用户要求「字体跟着变化 + 变大的时候往上移」。真正的根因是滚动区高度用
// 硬编码 `- 58` 扣状态栏空间，状态行按内容测量，字号大时行高超出预算，
// column 溢出分支把状态行排到滚动区之下、挤出窗口底部。
//
// 验证目标（对应 app/ui/status_layout.hpp 的三个纯函数）：
//   1. statusFontSize：跟随全局字号，只做下限保护，**不再有上限钳制**；
//   2. scrollHeightFor：字号变大时滚动区高度必须单调变小（这就是「往上移」），
//      且「主区总高 = 2*pad + 标题 + 滚动区 + 状态行 + 2*gap」恒不超过窗口高；
//   3. estimateTextWidth / truncateToWidth：宽度估算与按宽截断（保留自第一版）。
//
// 注意（本项目编码坑的教训）：断言标签用英文，期望值用显式 ASCII/UTF-8 构造。
#include "app/ui/status_layout.hpp"

#include <cmath>
#include <cstdio>
#include <string>

using namespace app::status_layout;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}
static void checkNear(float got, float want, float tol, const char* name) {
    const bool ok = (got >= want - tol) && (got <= want + tol);
    std::printf("[%s] %s (got=%.2f want~%.2f)\n", ok ? "PASS" : "FAIL", name, got, want);
    if (!ok) ++g_fail;
}

int main() {
    std::printf("=== status_layout (follow font + scroll budget) test ===\n");

    // ── 用例 1：状态行字号跟随全局，仅下限保护 ──
    std::printf("\n[case 1] statusFontSize follows global font (no upper clamp)\n");
    check(statusFontSize(13.0f) == 13.0f, "default 13 -> 13");
    check(statusFontSize(40.0f) == 40.0f, "large 40 -> 40 (NOT clamped to 16)");
    check(statusFontSize(24.0f) == 24.0f, "mid 24 -> 24");
    check(statusFontSize(5.0f) == kStatusFontMin, "tiny 5 -> floor 10");
    check(statusFontSize(0.0f) == kStatusFontMin, "zero -> floor 10");
    check(statusFontSize(-5.0f) == kStatusFontMin, "negative -> floor 10");

    // ── 用例 2：行高倍率与 SDK 默认一致 ──
    std::printf("\n[case 2] statusLineHeight / statusBoxHeight\n");
    checkNear(statusLineHeight(13.0f), 13.0f * 1.2f, 0.01f, "lineHeight @13 = 15.6");
    checkNear(statusLineHeight(40.0f), 40.0f * 1.2f, 0.01f, "lineHeight @40 = 48");
    checkNear(statusBoxHeight(40.0f), 48.0f, 0.01f, "boxHeight @40 = 48");
    // 固定高度下 SDK 行数裁剪 floor(48 / 48) = 1，恒为单行（不会被算成 0 行）。
    checkNear(statusBoxHeight(40.0f) / statusLineHeight(40.0f), 1.0f, 0.001f,
              "box fits exactly 1 line @40");

    // ── 用例 3：滚动区高度预算——核心回归 ──
    std::printf("\n[case 3] scrollHeightFor budget\n");
    {
        const float pad = 16.0f, gap = 10.0f;
        const float title13 = 18.0f;            // scaledFont(13,18)
        const float h13 = scrollHeightFor(600.0f, pad, title13, 13.0f, gap);
        // 600 - 2*16 - 21.6(标题) - 15.6(状态行) - 2*10 = 510.8
        checkNear(h13, 600.0f - 2.0f * pad - title13 * 1.2f - 13.0f * 1.2f - 2.0f * gap,
                  0.01f, "fs=13 -> 510.8");
        // 旧实现 600 - 32 - 58 = 510，新值与其几乎一致（默认字号下观感不变）。
        check(std::fabs(h13 - (600.0f - 32.0f - 58.0f)) < 1.5f,
              "fs=13 close to legacy 510 (no visual regression at default)");

        const float h40 = scrollHeightFor(600.0f, pad, 18.0f * (40.0f / 13.0f), 40.0f, gap);
        check(h40 < h13, "fs=40 -> scrollH shrinks (moves up)");
        checkNear(h40, 600.0f - 2.0f * pad - 18.0f * (40.0f / 13.0f) * 1.2f - 48.0f - 2.0f * gap,
                  0.01f, "fs=40 exact budget");
        // 主区总高恰好等于窗口高，状态行不会被挤出。
        const float total40 = 2.0f * pad + 18.0f * (40.0f / 13.0f) * 1.2f + h40 + 48.0f + 2.0f * gap;
        checkNear(total40, 600.0f, 0.01f, "fs=40 total == window height (no overflow)");
    }

    // ── 用例 4：单调性 + 下限保护 ──
    std::printf("\n[case 4] monotonic shrink and floor\n");
    {
        float prev = 1e9f;
        bool monotonic = true;
        for (float fs = 10.0f; fs <= 40.0f; fs += 1.0f) {
            const float h = scrollHeightFor(600.0f, 16.0f, fs * (18.0f / 13.0f), fs, 10.0f);
            if (h > prev + 0.001f) monotonic = false;
            prev = h;
        }
        check(monotonic, "scrollH non-increasing as font grows 10->40");
        // 极端窗口：字号 40 + 窗口很矮 → 触底 120，不为负。
        const float tiny = scrollHeightFor(120.0f, 10.0f, 55.4f, 40.0f, 10.0f);
        check(tiny >= 120.0f, "very short window -> floor 120 (never <= 0)");
    }

    // ── 用例 5：宽度估算（保留自第一版）──
    std::printf("\n[case 5] estimateTextWidth\n");
    checkNear(estimateTextWidth("", 16.0f), 0.0f, 0.01f, "empty -> 0");
    checkNear(estimateTextWidth("AAAAAAAAAA", 16.0f), 88.0f, 0.5f, "10 ASCII @16 -> 88");
    checkNear(estimateTextWidth("\xE4\xBD\xA0\xE5\xA5\xBD", 16.0f), 32.0f, 0.5f, "2 CJK @16 -> 16 each");
    checkNear(estimateTextWidth("A\xE4\xBD\xA0", 16.0f), 24.8f, 0.5f, "mixed A+CJK @16 -> 24.8");
    checkNear(estimateTextWidth("AAAAAAAAAA", 32.0f), 176.0f, 1.0f, "10 ASCII @32 -> 176");

    // ── 用例 6：截断（未超宽 / 超宽 / 边界）──
    std::printf("\n[case 6] truncateToWidth\n");
    {
        const std::string s = "done | onnx";
        check(truncateToWidth(s, 1000.0f, 16.0f) == s, "wide maxWidth -> unchanged");

        std::string cjk;
        for (int i = 0; i < 20; ++i) cjk += "\xE5\xA5\xBD";  // 20 x "好"
        const std::string out = truncateToWidth(cjk, 100.0f, 16.0f);
        check(estimateTextWidth(out, 16.0f) <= 100.0f, "truncated width <= maxWidth");
        check(out.size() >= 3 &&
              (unsigned char)out[out.size()-3] == 0xE2 &&
              (unsigned char)out[out.size()-2] == 0x80 &&
              (unsigned char)out[out.size()-1] == 0xA6,
              "ends with U+2026 ellipsis");

        check(truncateToWidth("abc", 0.0f, 16.0f).empty(), "maxWidth=0 -> empty");
        check(truncateToWidth("abc", -10.0f, 16.0f).empty(), "maxWidth<0 -> empty");
        check(truncateToWidth("abc", 100.0f, 0.0f) == "abc", "fontSize=0 -> unchanged");
        const std::string narrowOut = truncateToWidth("\xE4\xBD\xA0\xE5\xA5\xBD", 5.0f, 16.0f);
        check(!narrowOut.empty(), "very narrow -> non-empty (keeps >=1 codepoint)");
    }

    // ── 用例 7：真实状态文本在 40px 下必须被截断（大字号场景）──
    std::printf("\n[case 7] real status text truncation @40px\n");
    {
        // 典型状态文本（含中文）：「完成 | 引擎:onnx | 后端:mymemory | 源:截图 | 已自动复制（原文）」
        const std::string status =
            "\xE5\xAE\x8C\xE6\x88\x90"  // 完成
            " | "
            "\xE5\xBC\x95\xE6\x93\x8E"  // 引擎
            ":onnx | "
            "\xE5\x90\x8E\xE7\xAB\xAF"  // 后端
            ":mymemory | "
            "\xE6\xBA\x90"              // 源
            ":\xE6\x88\xAA\xE5\x9B\xBE" // 截图
            " | \xE5\xB7\xB2\xE8\x87\xAA\xE5\x8A\xA8\xE5\xA4\x8D\xE5\x88\xB6" // 已自动复制
            "\xEF\xBC\x88\xE5\x8E\x9F\xE6\x96\x87\xEF\xBC\x89"; // （原文）
        // 40px 字号下全文宽度约 1400px，远超 700px 可用宽 → 必须截断。
        const float full40 = estimateTextWidth(status, 40.0f);
        check(full40 > 1200.0f, "full status @40px is very wide (>1200px)");
        const std::string out40 = truncateToWidth(status, 700.0f, 40.0f);
        check(estimateTextWidth(out40, 40.0f) <= 700.0f, "narrow window @40 -> truncated <=700px");
        // 13px 默认字号下同宽窗口不需要截断。
        check(truncateToWidth(status, 700.0f, 13.0f) == status, "default fs -> unchanged @700px");
    }

    std::printf("\n=== %s (%d failures) ===\n", g_fail == 0 ? "ALL PASS" : "FAILED", g_fail);
    return g_fail == 0 ? 0 : 1;
}