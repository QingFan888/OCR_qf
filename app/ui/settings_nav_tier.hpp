#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// settings_nav_tier.hpp — 设置页分区标签带三档纯函数（2026-12-13 settings2 · commit B）。
// 标签带的宽度 / 内边距 / 图标 / 行数全部由本文件推导，单一来源：
// ui_settings_page.cpp 按档渲染，tests/unit/settings_nav_tier_test.cpp 守护边界。
// 档位边界（内容区可用宽，逻辑 px）：
//   · Wide   ≥1000 ：单行标签带、带图标，标签宽夹 [96,192]（图标+5 字@24px 字号不截断），内容内边距 22
//   · Medium 760-999：单行标签带、**去图标**（文字优先），标签宽夹 [84,112]，内边距 14
//   · Narrow <760  ：去图标 + 标签宽下限 84、内边距 10；内容宽 <460 时标签带
//     拆两行（3+2）保可见性（EUI row 无 wrap API，「换行」以两行实现），
//     自动保存脚注从头行退到内容下方。
// ─────────────────────────────────────────────────────────────────────────────

namespace app {

enum class SettingsNavTier { Wide = 0, Medium = 1, Narrow = 2 };

// 按内容区可用宽取档位。
inline SettingsNavTier settingsNavTier(float contentW) {
    if (contentW >= 1000.0f) return SettingsNavTier::Wide;
    if (contentW >= 760.0f)  return SettingsNavTier::Medium;
    return SettingsNavTier::Narrow;
}

// 标签带是否显示图标（宽档带；中/窄档去图标——文字优先保可读）。
inline bool settingsShowIcons(SettingsNavTier t) { return t == SettingsNavTier::Wide; }

// 标签按钮宽：5 等分夹到档位区间；极窄兜底下限、极宽兜底上限。
inline float settingsTabWidth(SettingsNavTier t, float contentW) {
    const float lo = t == SettingsNavTier::Wide ? 96.0f : 84.0f;
    const float hi = t == SettingsNavTier::Wide ? 192.0f : 112.0f;
    const float even = (contentW - 16.0f) / 5.0f;
    if (even < lo) return lo;
    if (even > hi) return hi;
    return even;
}

// 内容区左右内边距：宽 22 / 中 14 / 窄 10。
inline float settingsContentPad(SettingsNavTier t) {
    return t == SettingsNavTier::Wide ? 22.0f
         : (t == SettingsNavTier::Medium ? 14.0f : 10.0f);
}

// 标签带行数：内容宽 ≥460 单行；否则两行（3+2）保极窄可见性。
inline int settingsTabRows(float contentW) { return contentW >= 460.0f ? 1 : 2; }

// 自动保存脚注是否从头行退到内容下方（窄档：头行已挤）。
inline bool settingsFootnoteBelow(SettingsNavTier t) { return t == SettingsNavTier::Narrow; }

} // namespace app