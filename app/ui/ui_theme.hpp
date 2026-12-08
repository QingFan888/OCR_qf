#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_theme.hpp — 界面主题系统：把散落在 compose / 各页面里的硬编码颜色统一
// 整理为语义化主题配置（UiTheme），并提供多套主流配色主题（蓝/绿/紫/橙/红/深色）。
//
// 设计原则（与 EUI-NEO SDK 的 components::theme 对齐，但不依赖其头文件）：
//   · 自包含：本头文件只依赖 <string>，不 #include "eui_neo.h"。
//     原因：Windows SDK 的 rpcndr.h 有 `#define small char`，若先包含
//     <windows.h> 再包含 SDK 的 theme.h，其 `float small = 6.0f;` 会被宏
//     替换成 `float char`（C2632）。主题色是纯数据，用应用自有类型承载，
//     彻底解除与 SDK 头包含顺序的耦合（详见 ui_theme.cpp 的说明）。
//   · 语义化 token：每套主题只定义 5 个语义色——基础色板（UiPalette：
//     背景/表面/文字/边框/强调填充）、文字强调色（accent）、警示色（warn）、
//     toast 提示框配色（ToastColors）。
//   · 不触碰布局与交互：主题只改颜色，不改变任何尺寸/间距/控件结构。
//   · 文字对比度：accent 在各自表面色上满足 WCAG AA（≥4.5:1），
//     深色主题的 accent 相应提亮（与原版蓝主题 (110,170,255) 同思路）。
//   · toast 配色由主题导出（ToastColors），保证「复制成功」提示框适配所有主题。
// ─────────────────────────────────────────────────────────────────────────────

#include <string>

namespace app {

// 主题名称（与 config.ini 的 ui.theme 值一一对应）
enum class UiThemeName {
    Blue = 0,   // 蓝色（默认，与原内置深色蓝主题观感一致）
    Green,      // 绿色
    Purple,     // 紫色
    Orange,     // 橙色
    Red,        // 红色
    Dark,       // 深色（中性深灰 + 蓝色强调，经典暗色模式）
    Count
};

// RGBA 浮点颜色（0..1），与 SDK core::Color 内存布局一致，可隐式转换。
// 独立定义以免 ui_theme.hpp 依赖 SDK 头（见文件头「自包含」说明）。
struct ThemeColor {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

// 基础色板：一套主题的核心颜色语义（与 SDK ThemeColorTokens 的颜色字段对应，
// 但仅保留应用实际使用的字段；metrics 尺寸 token 仍由 SDK 默认值提供）。
struct UiPalette {
    ThemeColor background;      // 背景填充色
    ThemeColor primary;         // 主操作/主题强调色（填充、按钮）
    ThemeColor surface;         // 主内容表面色（卡片）
    ThemeColor surfaceHover;    // 表面悬停色
    ThemeColor surfaceActive;   // 表面激活色
    ThemeColor text;            // 文字颜色
    ThemeColor border;          // 边框颜色
    bool dark = false;          // 是否深色主题（驱动悬停/阴影等明暗分支）
};

// 「复制成功」提示框（toast）配色：Win32 DIB 绘制用，RGB 0~255。
// 由主题导出，随主题切换自动适配；不依赖 EUI-NEO 渲染管线。
struct ToastColors {
    unsigned char bgR, bgG, bgB;             // 弹窗背景
    unsigned char borderR, borderG, borderB; // 弹窗边框
    unsigned char line1R, line1G, line1B;    // 第一行（"已复制到剪贴板 HH:MM:SS"）
    unsigned char line2R, line2G, line2B;    // 第二行（识别文本）
};

// 一套完整主题：基础色板 + 文字强调色 + 警示色 + toast 配色。
struct UiTheme {
    UiPalette palette;     // 基础色板（背景/表面/文字/边框/primary/明暗标记）
    ThemeColor accent;     // 文字强调色（ⓘ 提示浮层/忙碌状态行等交互态；2026-12-08 视觉收敛后不再用于卡片标题/指标数值）
    ThemeColor warn;       // 警示色（低可信度/疑似 l1 高亮）
    ToastColors toast;     // toast 提示框配色
};

// 按名称取主题（resolveUiTheme）。未知名称回落 Blue。
UiTheme resolveUiTheme(UiThemeName name);

// 名称 ↔ 字符串（config.ini 读写 / UI 分段控件标签共用）。
const char* uiThemeNameToStr(UiThemeName name);
bool uiThemeNameFromStr(const std::string& s, UiThemeName& out);

// 全部主题名称（UI 分段控件按此顺序生成标签）。
// 返回下标即 UiThemeName 枚举值。
const char* const* uiThemeNames(int& count);

// 主题中文显示名（UI 分段控件标签，2026-12-08 P2：与界面其余中文标签一致）。
// 下标同样即 UiThemeName 枚举值，与 uiThemeNames（配置键名）一一对应：
// 配置键用英文（Blue/Green/...），界面显示用中文（蓝色/绿色/...）。
const char* const* uiThemeDisplayNames(int& count);

} // namespace app