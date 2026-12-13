#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_settings_page.hpp — 设置页（2026-12-13 settings2 窗内化）：
// 头行（品牌 + 搜索 + 自动保存脚注）+ 分区标签带（5 类横排）+ 内容滚动区。
// 旧版为独立设置子窗口（左分类导航列 + 右内容）；现由 main.cpp 的
// rs.currentTab==1 分派挂进主窗口内容区（窗内切页，不再开子窗口）。
// 5 分类分组与行式列表不变；从原 app/main.cpp compose 拆出（2026-12-07 重构）。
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

// 渲染设置页完整内容（头行 + 分区标签带 + 内容滚动区）。
// 调用方（main.cpp 窗内分派）提供：
//   · totalW/totalH —— 整块可用区域宽高（scrollW/scrollH）；
//   · contentW —— 内容滚动区的**实际可用宽度**（scrollView 的 size
//     只收 float，故由调用方计算传入）。
// 本函数内部自绘：
//   · 头行：品牌 + 搜索框（过滤当前分类的行，关键字匹配）+ 自动保存脚注；
//   · 分区标签带：5 分类按钮横排一行（窄屏换行分档见 settingsNavTier，commit B）；
//   · 内容滚动区：页标题 + 分组行式列表。
// rs 为渲染快照（渲染只读）；live 为真实 AppState（onChange 写回 cfg 用）。
void renderSettingsPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style,
                        float totalW, float totalH, float contentW);

} // namespace app
