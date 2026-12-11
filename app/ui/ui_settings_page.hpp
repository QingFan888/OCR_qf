#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_settings_page.hpp — 设置页（2026-12-11 桌面端改版）：
// 左侧分类导航（5 类）+ 顶部搜索 + 右侧分组行式列表。
// 旧版为「4 张大卡片流」（界面/识别后行为/AI 识别/引擎路径/翻译参数/应用），
// 现重组为 5 个导航分类，每类内部按意图细分组（groupLabel + 行式列表）。
// 从原 app/main.cpp compose 的 currentTab==1 分支拆出（2026-12-07 重构）。
// ─────────────────────────────────────────────────────────────────────────────

#include "eui_neo.h"
#include "app/ui/ui_state.hpp"
#include "app/ui/ui_widgets.hpp"

namespace app {

// 设置分类枚举（与 ui_settings_page.cpp 的 kSettingsCats 一一对应）。
// 存于 AppState::settingsCat（跨窗口实例存活，设置窗口重开保留选择）。
enum class SettingsCat {
    Appearance = 0,  // 外观与界面：主题、字号、托盘
    Engine     = 1,  // 识别引擎：模型路径、分块检测、二次识别、增强
    Ai         = 2,  // AI 识别：URL/Key/模型、低置信复核
    Behavior   = 3,  // 识别后行为：自动复制、提示弹窗
    Advanced   = 4,  // 高级与数据：配置目录、重启、退出、恢复默认、关于
    Count      = 5
};

// 设置分类的导航元数据（图标码点 + 显示名 + 页标题 + 页副标题）。
// icon 用 Font Awesome 7 Free-Solid 码点（项目图标字体，见 main.cpp cfg.fonts）。
struct SettingsCatMeta {
    unsigned int icon;
    const char* navText;   // 侧栏导航文字
    const char* pageTitle; // 右侧页标题（15px/500）
    const char* pageDesc;  // 右侧页副标题（11px 次级色）
};

// 取分类元数据（idx 越界回落 Appearance）。
const SettingsCatMeta& settingsCatMeta(int idx);

// 渲染设置页完整内容（侧栏 + 内容区）。调用方（main.cpp settingsWindowCompose）
// 负责提供：
//   · totalW/totalH —— 整块可用区域宽高（标题栏以下）；
//   · contentW —— 右侧内容滚动区的**实际可用宽度**（调用方按响应式断点
//     算好传入；scrollView 的 size 只收 float，故由调用方计算）。
// 本函数内部自绘：
//   · 左侧导航栏（宽 kSettingsNavW，窄屏收窄为图标栏）；
//   · 顶部搜索框（过滤当前分类的行，关键字匹配）；
//   · 右侧内容滚动区（页标题 + 分组行式列表）。
// rs 为渲染快照（渲染只读）；live 为真实 AppState（onChange 写回 cfg 用）。
void renderSettingsPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style,
                        float totalW, float totalH, float contentW);

// 导航栏宽度（逻辑单位）。窄屏（totalW < kSettingsNarrowW）时收窄为图标栏。
constexpr float kSettingsNavW    = 190.0f;
constexpr float kSettingsNavIconW = 56.0f;   // 窄屏图标栏宽
constexpr float kSettingsNarrowW = 720.0f;   // 窄屏断点（与原型响应式断点一致）

// 按窗口宽算导航栏宽（窄屏图标栏）。调用方与 renderSettingsPage 共用，
// 保证两侧对「导航占多宽」的推导一致（旧版 UI 问题：多处各自写死导致脱节）。
inline float settingsNavWidth(float totalW) {
    return totalW < kSettingsNarrowW ? kSettingsNavIconW : kSettingsNavW;
}

} // namespace app