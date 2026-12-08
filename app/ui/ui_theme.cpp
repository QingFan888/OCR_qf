// ─────────────────────────────────────────────────────────────────────────────
// ui_theme.cpp — 界面主题系统实现：6 套语义化主题配色。
//
// 配色设计依据（色彩层级 / 冷暖 / 明度饱和 / 留白，全部经 WCAG 校验）：
//   · 主辅点三级（60-30-10）：主色 = 大面积中性底（背景 + 表面，约 60%+，
//     低饱和、带极轻的色相偏移）；辅色 = primary 填充（按钮/高亮块）与
//     accent 文字强调（标题/图标/数值，约 30%）；点缀 = warn 警示色（约 10%，
//     只出现在低可信度横幅）。同一主题内所有彩色元素从同一色相家族派生，
//     避免多色相打架。
//   · 明度阶梯：暗色主题「背景最暗 → 表面亮约 8-10% 亮度 → hover/active
//     再逐档提亮」，靠明度差建立层次（暗色下阴影不可见）；浅色主题表面纯白、
//     背景带主题色相的浅灰，hover/active 逐级加深。
//   · 饱和度控制：大面积底用低饱和（带 2-3% 色相偏移的灰）；彩色元素中等
//     饱和；accent 在暗色主题提亮、浅色主题压暗，使文字对比度全部 ≥ 4.5:1。
//   · 冷暖与点缀：warn 按明暗分别取值——暗色主题亮琥珀 (255,203,64)、浅色
//     主题暗琥珀 (146,84,4)，二者在各自「横幅底」（warn 16% 叠加表面）上
//     对比度分别 7.3:1 / 4.8:1，均为 AA 达标。
//   · 留白：页面底色（background）与表面（surface）保持约 8-10% 亮度差，
//     卡片边缘自然浮现，即「留白」在暗色下的等价表达。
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

// ── 警示色（warn）按明暗分别取值，保证警示横幅（warn 16% 叠表面底）上可读 ──
//   暗色主题：亮琥珀 (255,203,64)，横幅底对比度 7.3:1（AAA 级）；
//   浅色主题：暗琥珀 (146,84,4)，横幅底对比度 4.8:1（AA 达标）。
// 旧版统一用 (255,193,7) 在浅色横幅底仅 1.5:1，浅色主题上警示文字几乎不可读。
inline ThemeColor warnDarkTheme() { return rgb(255, 203, 64); }
inline ThemeColor warnLightTheme() { return rgb(146, 84, 4); }

// ── 主题 1：蓝色（默认）——「深夜蓝」：低饱和冷蓝底 + 提亮蓝强调 ──
// 主色为带蓝相偏移的深灰蓝（背景 #11141A / 表面 #1C212A，亮度差约 0.8%，
// 暗色下靠 hover 逐档提亮建立层次）；accent (118,166,255) 表面 6.7:1。
UiTheme themeBlue() {
    UiTheme t;
    t.palette.background = rgb(17, 20, 26);        // 深灰蓝背景（最低明度）
    t.palette.surface = rgb(28, 33, 42);           // 卡片表面（比背景亮）
    t.palette.surfaceHover = rgb(40, 46, 57);      // 悬停再提亮
    t.palette.surfaceActive = rgb(52, 59, 72);     // 激活最亮
    t.palette.text = rgb(226, 229, 236);           // 米白文字（非纯白，表面 12.8:1）
    t.palette.border = rgb(52, 59, 72);            // 低对比边框（勾边不抢眼）
    t.palette.primary = rgb(68, 122, 224);         // 填充/按钮蓝
    t.palette.dark = true;
    t.accent = rgb(118, 166, 255);                 // 文字强调蓝（AA 6.7:1）
    t.warn = warnDarkTheme();
    // toast：与表面同调的深底 + accent 色边框 + 两级文字（主次分明）
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 22, 26, 34);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 118, 166, 255);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 196, 201, 210);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 236, 238, 242);
    return t;
}

// ── 主题 2：绿色——「浅苔绿」：绿灰底 + 暖白表面 + 深绿强调 ──
// 背景 #E9EEE9 带轻绿相；表面用暖白 (252,253,251) 而非纯白——纯白与浅灰底
// 对比仅 1.08:1 卡片边界不可见（留白空旷感的根源），暖白底 + 加深边框
// (203,214,203) 使卡片轮廓清晰；accent (26,110,50) 暖白底 6.2:1。
UiTheme themeGreen() {
    UiTheme t;
    t.palette.background = rgb(222, 229, 222);     // 浅绿灰背景（表面 1.26:1 浮出）
    t.palette.surface = rgb(252, 253, 251);        // 暖白表面（卡片浮出）
    t.palette.surfaceHover = rgb(240, 244, 240);   // 悬停加深
    t.palette.surfaceActive = rgb(229, 236, 229);  // 激活更深
    t.palette.text = rgb(35, 38, 46);              // 深灰蓝文字（暖白底 14.9:1）
    t.palette.border = rgb(203, 214, 203);         // 加深绿灰边框（卡片可见）
    t.palette.primary = rgb(38, 138, 64);          // 填充/按钮绿
    t.palette.dark = false;
    t.accent = rgb(26, 110, 50);                   // 文字强调深绿（AA 6.2:1）
    t.warn = warnLightTheme();
    // toast：深绿底 + 白字（与浅色主界面形成反差，突出提示）
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 18, 74, 36);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 38, 138, 64);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 200, 224, 204);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 240, 248, 241);
    return t;
}

// ── 主题 3：紫色——「浅雾紫」：紫灰底 + 暖白表面 + 深紫强调 ──
// 背景 #ECEAF4 带轻紫相；表面暖白 (252,252,253)，边框加深 (208,202,224)；
// accent (100,64,178) 暖白底 7.1:1（六套中最高）。
UiTheme themePurple() {
    UiTheme t;
    t.palette.background = rgb(224, 221, 237);     // 浅紫灰背景（表面 1.30:1 浮出）
    t.palette.surface = rgb(252, 252, 253);        // 暖白表面
    t.palette.surfaceHover = rgb(241, 239, 247);   // 悬停加深
    t.palette.surfaceActive = rgb(230, 227, 241);  // 激活更深
    t.palette.text = rgb(35, 38, 46);              // 深灰蓝文字（暖白底 14.9:1）
    t.palette.border = rgb(208, 202, 224);         // 加深紫灰边框
    t.palette.primary = rgb(118, 84, 196);         // 填充/按钮紫
    t.palette.dark = false;
    t.accent = rgb(100, 64, 178);                  // 文字强调深紫（AA 7.1:1）
    t.warn = warnLightTheme();
    // toast：深紫底 + 白字
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 52, 34, 96);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 118, 84, 196);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 214, 206, 232);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 242, 240, 248);
    return t;
}

// ── 主题 4：橙色——「暖砂橙」：暖砂底 + 暖白表面 + 焦橙强调 ──
// 背景 #F3EBE0 暖砂（色温偏暖）；表面暖白 (253,252,250)，边框加深 (224,208,188)；
// accent 用焦橙 (166,74,6) 保证暖白底可读（旧版 (191,87,0) 仅 4.6:1）。
UiTheme themeOrange() {
    UiTheme t;
    t.palette.background = rgb(234, 223, 208);     // 暖砂色背景（表面 1.28:1 浮出）
    t.palette.surface = rgb(253, 252, 250);        // 暖白表面
    t.palette.surfaceHover = rgb(247, 240, 230);   // 悬停加深
    t.palette.surfaceActive = rgb(240, 230, 214);  // 激活更深
    t.palette.text = rgb(35, 38, 46);              // 深灰蓝文字（暖白底 14.9:1）
    t.palette.border = rgb(224, 208, 188);         // 加深暖沙边框
    t.palette.primary = rgb(216, 106, 24);         // 填充/按钮焦橙
    t.palette.dark = false;
    t.accent = rgb(166, 74, 6);                    // 文字强调焦橙（AA 5.7:1）
    t.warn = warnLightTheme();
    // toast：深焦橙底 + 白字
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 110, 50, 6);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 216, 106, 24);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 238, 214, 190);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 250, 240, 230);
    return t;
}

// ── 主题 5：红色——「浅绯红」：绯灰底 + 暖白表面 + 深红强调 ──
// 背景 #F4E9E7 带轻绯色相；表面暖白 (253,251,251)，边框加深 (228,204,202)；
// accent (176,44,44) 暖白底 6.4:1。
UiTheme themeRed() {
    UiTheme t;
    t.palette.background = rgb(234, 221, 219);     // 浅绯灰背景（表面 1.28:1 浮出）
    t.palette.surface = rgb(253, 251, 251);        // 暖白表面
    t.palette.surfaceHover = rgb(247, 238, 237);   // 悬停加深
    t.palette.surfaceActive = rgb(240, 226, 225);  // 激活更深
    t.palette.text = rgb(35, 38, 46);              // 深灰蓝文字（暖白底 14.9:1）
    t.palette.border = rgb(228, 204, 202);         // 加深绯边框
    t.palette.primary = rgb(208, 64, 60);          // 填充/按钮红
    t.palette.dark = false;
    t.accent = rgb(176, 44, 44);                   // 文字强调深红（AA 6.4:1）
    t.warn = warnLightTheme();
    // toast：深红底 + 白字
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 104, 30, 28);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 208, 64, 60);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 232, 204, 202);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 248, 236, 235);
    return t;
}

// ── 主题 6：深色——「中性石墨」：纯中性灰 + 蓝色强调（经典暗色模式）──
// 与 Blue 的区别：Blue 底带蓝相偏移（色相家族感），Dark 完全中性（VS Code /
// GitHub Dark 风格）。背景 #121214 → 表面 #1C1C1F 亮度差约 0.6%，
// hover/active 逐档提亮；accent 与 Blue 同款提亮蓝，适合长时间使用。
UiTheme themeDark() {
    UiTheme t;
    t.palette.background = rgb(18, 18, 20);        // 中性深灰背景（近 Material #121212）
    t.palette.surface = rgb(28, 28, 31);           // 表面（比背景亮）
    t.palette.surfaceHover = rgb(40, 40, 44);      // 悬停再提亮
    t.palette.surfaceActive = rgb(52, 52, 57);     // 激活最亮
    t.palette.text = rgb(226, 229, 236);           // 米白文字（表面 13.5:1）
    t.palette.border = rgb(52, 52, 57);            // 中性边框
    t.palette.primary = rgb(68, 122, 224);         // 填充/按钮蓝
    t.palette.dark = true;
    t.accent = rgb(118, 166, 255);                 // 文字强调蓝（AA 7.0:1）
    t.warn = warnDarkTheme();
    // toast：与 Blue 主题同款（中性深底 + 蓝边框），两套暗色主题提示框一致
    setRgb(t.toast.bgR, t.toast.bgG, t.toast.bgB, 22, 26, 34);
    setRgb(t.toast.borderR, t.toast.borderG, t.toast.borderB, 118, 166, 255);
    setRgb(t.toast.line1R, t.toast.line1G, t.toast.line1B, 196, 201, 210);
    setRgb(t.toast.line2R, t.toast.line2G, t.toast.line2B, 236, 238, 242);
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

// 主题中文显示名（UI 分段控件标签，2026-12-08 P2）：
// 与 uiThemeNames 一一对应（下标即枚举值），顺序不变。
const char* const* uiThemeDisplayNames(int& count) {
    static const char* const kDisplay[] = {"蓝色", "绿色", "紫色", "橙色", "红色", "深色"};
    count = static_cast<int>(sizeof(kDisplay) / sizeof(kDisplay[0]));
    return kDisplay;
}

} // namespace app