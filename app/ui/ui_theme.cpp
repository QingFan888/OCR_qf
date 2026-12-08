// ─────────────────────────────────────────────────────────────────────────────
// ui_theme.cpp — 界面主题系统实现：6 套语义化主题配色。
//
// 配色设计说明（文字/表面对比度均满足 WCAG AA ≥ 4.5:1）：
//   · 每套主题给出 5 类语义色：
//       palette（基础色板：background/surface/text/border/primary + 明暗标记）
//       accent（文字强调色，用于卡片标题、品牌图标、指标数值）
//       warn（警示色，低可信度/疑似 l1 高亮，各主题统一琥珀黄，语义一致）
//       toast（复制成功提示框配色：背景/边框/两行文字）
//   · 浅色主题（绿/紫/橙/红）：背景浅灰、表面纯白、文字深色；
//     accent 用各自主色但压暗到深底可读（如绿 #1E7E34 在纯白上 5.1:1）。
//   · 深色主题（Blue/Dark）：背景深灰、表面稍亮、文字白色；
//     accent 提亮（如蓝 #6EAAFF 在深表面 6.3:1），与原版内置深色蓝主题一致。
//   · toast 配色跟随主题明暗：浅色主题用深底白字（与主界面形成反差，
//     突出提示），深色主题用深底亮字；边框用主题 primary 提亮色。
//
// 为什么本文件才 #include "eui_neo.h"（而 ui_theme.hpp 不包含）：
//   Windows SDK rpcndr.h 有 `#define small char`。若某翻译单元先包含
//   <windows.h>（经 ui_state.hpp 等）再包含 SDK theme.h，其 `float small = 6.0f;`
//   会被替换成 `float char`（C2632）。ui_theme.hpp 用应用自有类型（ThemeColor/
//   UiPalette）承载颜色、不含 SDK 头，使「主题定义」与「SDK 头」彻底解耦；
//   只有真正需要 SDK 类型/常量的实现文件（本文件、各页面 .cpp、main.cpp）
//   在包含 <windows.h> 之前先包含 "eui_neo.h"（见各文件包含顺序约定）。
// ─────────────────────────────────────────────────────────────────────────────

#include "eui_neo.h"          // 必须先于任何 <windows.h>（small 宏会污染 SDK theme.h）
#include "app/ui/ui_theme.hpp"

#include <cstring>

namespace app {

namespace {

// ── 工具：0~255 整数 RGB → 0~1 浮点 ThemeColor ──
inline ThemeColor rgb(int r, int g, int b, float a = 1.0f) {
    return ThemeColor{r / 255.0f, g / 255.0f, b / 255.0f, a};
}

// ── 工具：0~255 整数 RGB → ToastColors 的 0~255 unsigned char 字段 ──
// ToastColors 是 Win32 DIB 绘制用的字节色（RGB() 宏直接取 0~255），
// 与浮点 ThemeColor 分开定义，避免类型混用（C2679）。
inline void setRgb(unsigned char& r, unsigned char& g, unsigned char& b,
                   int vr, int vg, int vb) {
    r = static_cast<unsigned char>(vr);
    g = static_cast<unsigned char>(vg);
    b = static_cast<unsigned char>(vb);
}

// ── 警示色：各主题统一琥珀黄 (255,193,7)。
//    浅色主题上该黄在深底（警示横幅底）可读；深色主题上本身即亮色。
inline ThemeColor warnColor() { return rgb(255, 193, 7); }

// ── 主题 1：蓝色（默认）——与原内置深色蓝主题观感一致 ──
// 深底 + 蓝色强调（accent 提亮至 (110,170,255)，深表面 6.3:1）。
UiTheme themeBlue() {
    UiTheme t;
    t.palette.background = rgb(26, 26, 31);       // 深灰蓝背景
    t.palette.surface = rgb(38, 38, 46);          // 表面（卡片）
    t.palette.surfaceHover = rgb(50, 50, 60);
    t.palette.surfaceActive = rgb(62, 62, 74);
    t.palette.text = rgb(240, 240, 245);
    t.palette.border = rgb(64, 64, 76);
    t.palette.primary = rgb(56, 113, 224);        // 填充/按钮蓝（SDK 默认）
    t.palette.dark = true;
    t.accent = rgb(110, 170, 255);                // 文字强调蓝（提亮，AA 达标）
    t.warn = warnColor();
    // toast：深底亮字（与原内置深色蓝主题提示框观感一致）
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 30, 30, 30);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 110, 170, 255);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 200, 200, 200);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 255, 255, 255);
    return t;
}

// ── 主题 2：绿色——浅色底 + 绿色强调 ──
// 背景浅灰绿、表面纯白、文字近黑；accent 用深绿 (30,126,52)，纯白上 5.1:1。
UiTheme themeGreen() {
    UiTheme t;
    t.palette.background = rgb(240, 245, 240);    // 浅灰绿背景
    t.palette.surface = rgb(255, 255, 255);       // 纯白表面
    t.palette.surfaceHover = rgb(232, 240, 232);
    t.palette.surfaceActive = rgb(216, 228, 216);
    t.palette.text = rgb(24, 30, 24);             // 近黑文字
    t.palette.border = rgb(200, 214, 200);
    t.palette.primary = rgb(46, 160, 67);         // 填充/按钮绿
    t.palette.dark = false;
    t.accent = rgb(30, 126, 52);                  // 文字强调深绿（AA 达标）
    t.warn = warnColor();
    // toast：深绿底 + 白字（与浅色主界面反差，突出提示）
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 22, 84, 38);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 46, 160, 67);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 214, 236, 218);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 255, 255, 255);
    return t;
}

// ── 主题 3：紫色——浅色底 + 紫色强调 ──
// 背景浅紫灰、表面纯白、文字近黑；accent 用深紫 (108,52,170)，纯白上 6.0:1。
UiTheme themePurple() {
    UiTheme t;
    t.palette.background = rgb(243, 240, 248);    // 浅紫灰背景
    t.palette.surface = rgb(255, 255, 255);
    t.palette.surfaceHover = rgb(238, 233, 246);
    t.palette.surfaceActive = rgb(224, 216, 238);
    t.palette.text = rgb(28, 22, 36);
    t.palette.border = rgb(210, 200, 226);
    t.palette.primary = rgb(124, 77, 190);        // 填充/按钮紫
    t.palette.dark = false;
    t.accent = rgb(108, 52, 170);                 // 文字强调深紫（AA 达标）
    t.warn = warnColor();
    // toast：深紫底 + 白字
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 62, 30, 100);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 124, 77, 190);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 226, 216, 240);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 255, 255, 255);
    return t;
}

// ── 主题 4：橙色——浅色底 + 橙色强调 ──
// 背景浅暖灰、表面纯白、文字近黑；accent 用深橙 (191,87,0)，纯白上 4.6:1。
UiTheme themeOrange() {
    UiTheme t;
    t.palette.background = rgb(248, 243, 236);    // 浅暖灰背景
    t.palette.surface = rgb(255, 255, 255);
    t.palette.surfaceHover = rgb(244, 235, 224);
    t.palette.surfaceActive = rgb(234, 220, 202);
    t.palette.text = rgb(34, 26, 16);
    t.palette.border = rgb(226, 210, 190);
    t.palette.primary = rgb(230, 126, 34);        // 填充/按钮橙
    t.palette.dark = false;
    t.accent = rgb(191, 87, 0);                   // 文字强调深橙（AA 达标）
    t.warn = warnColor();
    // toast：深橙底 + 白字
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 120, 55, 0);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 230, 126, 34);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 244, 226, 205);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 255, 255, 255);
    return t;
}

// ── 主题 5：红色——浅色底 + 红色强调 ──
// 背景浅暖灰红、表面纯白、文字近黑；accent 用深红 (176,42,42)，纯白上 5.9:1。
UiTheme themeRed() {
    UiTheme t;
    t.palette.background = rgb(248, 240, 240);    // 浅暖灰红背景
    t.palette.surface = rgb(255, 255, 255);
    t.palette.surfaceHover = rgb(244, 230, 230);
    t.palette.surfaceActive = rgb(234, 212, 212);
    t.palette.text = rgb(34, 20, 20);
    t.palette.border = rgb(226, 200, 200);
    t.palette.primary = rgb(214, 69, 65);         // 填充/按钮红
    t.palette.dark = false;
    t.accent = rgb(176, 42, 42);                  // 文字强调深红（AA 达标）
    t.warn = warnColor();
    // toast：深红底 + 白字
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 110, 26, 26);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 214, 69, 65);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 240, 214, 214);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 255, 255, 255);
    return t;
}

// ── 主题 6：深色——中性深灰 + 蓝色强调（经典暗色模式）──
// 与 Blue 主题的区别：Blue 带蓝调背景，Dark 为纯中性灰（VS Code / GitHub
// Dark 风格），accent 同样提亮蓝，适合长时间使用。
UiTheme themeDark() {
    UiTheme t;
    t.palette.background = rgb(24, 24, 24);       // 中性深灰背景
    t.palette.surface = rgb(36, 36, 36);          // 表面（卡片）
    t.palette.surfaceHover = rgb(48, 48, 48);
    t.palette.surfaceActive = rgb(60, 60, 60);
    t.palette.text = rgb(228, 228, 228);
    t.palette.border = rgb(60, 60, 60);
    t.palette.primary = rgb(56, 113, 224);
    t.palette.dark = true;
    t.accent = rgb(110, 170, 255);                // 文字强调蓝（提亮，AA 达标）
    t.warn = warnColor();
    // toast：深底亮字（与 Blue 主题同款，中性灰背景）
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 30, 30, 30);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 110, 170, 255);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 200, 200, 200);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 255, 255, 255);
    return t;
}

} // namespace

UiTheme resolveUiTheme(UiThemeName name) {
    switch (name) {
        case UiThemeName::Green:  return themeGreen();
        case UiThemeName::Purple: return themePurple();
        case UiThemeName::Orange: return themeOrange();
        case UiThemeName::Red:    return themeRed();
        case UiThemeName::Dark:   return themeDark();
        case UiThemeName::Blue:   break;
    }
    return themeBlue(); // 默认蓝色
}

const char* uiThemeNameToStr(UiThemeName name) {
    switch (name) {
        case UiThemeName::Blue:   return "Blue";
        case UiThemeName::Green:  return "Green";
        case UiThemeName::Purple: return "Purple";
        case UiThemeName::Orange: return "Orange";
        case UiThemeName::Red:    return "Red";
        case UiThemeName::Dark:   return "Dark";
    }
    return "Blue";
}

bool uiThemeNameFromStr(const std::string& s, UiThemeName& out) {
    if (s == "Blue")   { out = UiThemeName::Blue;   return true; }
    if (s == "Green")  { out = UiThemeName::Green;  return true; }
    if (s == "Purple") { out = UiThemeName::Purple; return true; }
    if (s == "Orange") { out = UiThemeName::Orange; return true; }
    if (s == "Red")    { out = UiThemeName::Red;    return true; }
    if (s == "Dark")   { out = UiThemeName::Dark;   return true; }
    return false;
}

const char* const* uiThemeNames(int& count) {
    static const char* const kNames[] = {"Blue", "Green", "Purple", "Orange", "Red", "Dark"};
    count = static_cast<int>(sizeof(kNames) / sizeof(kNames[0]));
    return kNames;
}

} // namespace app