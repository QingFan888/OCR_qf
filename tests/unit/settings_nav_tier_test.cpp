// tests/unit/settings_nav_tier_test.cpp — settingsNavTier 三档纯函数守护（commit B）。
// 边界值契约：1000/760/460 三处断点 + 各档钳制区间 + 图标/脚注开关。
#include "app/ui/settings_nav_tier.hpp"
#include <cstdio>

static int g_fail = 0;

static void check(bool cond, const char* what) {
    std::printf("%s  %s\n", cond ? "[PASS]" : "[FAIL]", what);
    if (!cond) ++g_fail;
}

using app::SettingsNavTier;

int main() {
    // ── 档位边界 ──
    check(app::settingsNavTier(1000.0f) == SettingsNavTier::Wide,   "1000 → Wide（边界含）");
    check(app::settingsNavTier(999.0f)  == SettingsNavTier::Medium, "999 → Medium");
    check(app::settingsNavTier(760.0f)  == SettingsNavTier::Medium, "760 → Medium（边界含）");
    check(app::settingsNavTier(759.0f)  == SettingsNavTier::Narrow, "759 → Narrow");
    check(app::settingsNavTier(0.0f)    == SettingsNavTier::Narrow, "0 → Narrow（兜底）");

    // ── 图标开关 ──
    check(app::settingsShowIcons(SettingsNavTier::Wide),   "宽档带图标");
    check(!app::settingsShowIcons(SettingsNavTier::Medium), "中档去图标");
    check(!app::settingsShowIcons(SettingsNavTier::Narrow), "窄档去图标");

    // ── 标签宽钳制 ──
    const float even800 = (800.0f - 16.0f) / 5.0f;
    check(app::settingsTabWidth(SettingsNavTier::Wide, 800.0f) == even800, "宽@800：等分 156.8 落区间 [96,160] 不钳");
    check(app::settingsTabWidth(SettingsNavTier::Wide, 2000.0f)  == 192.0f, "宽@2000：等分 396.8 夹上限 192");
    check(app::settingsTabWidth(SettingsNavTier::Medium, 900.0f) == 112.0f, "中@900：等分 176.8 夹上限 112");
    check(app::settingsTabWidth(SettingsNavTier::Narrow, 400.0f) == 84.0f,  "窄@400：等分 76.8 托下限 84");
    check(app::settingsTabWidth(SettingsNavTier::Narrow, 460.0f) > 84.0f
       && app::settingsTabWidth(SettingsNavTier::Narrow, 460.0f) < 112.0f,  "窄@460：等分 88.8 落区间内不钳");

    // ── 内容内边距 ──
    check(app::settingsContentPad(SettingsNavTier::Wide)   == 22.0f, "宽档内边距 22");
    check(app::settingsContentPad(SettingsNavTier::Medium) == 14.0f, "中档内边距 14");
    check(app::settingsContentPad(SettingsNavTier::Narrow) == 10.0f, "窄档内边距 10");

    // ── 标签带行数 ──
    check(app::settingsTabRows(460.0f) == 1, "460 → 单行（边界含）");
    check(app::settingsTabRows(459.0f) == 2, "459 → 两行");
    check(app::settingsTabRows(300.0f) == 2, "300 → 两行");

    // ── 脚注位置 ──
    check(app::settingsFootnoteBelow(SettingsNavTier::Narrow), "窄档脚注退内容下");
    check(!app::settingsFootnoteBelow(SettingsNavTier::Medium), "中档脚注留头行");
    check(!app::settingsFootnoteBelow(SettingsNavTier::Wide),   "宽档脚注留头行");

    std::printf("==== %d failure(s) ====\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}