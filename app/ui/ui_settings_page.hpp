#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_settings_page.hpp — 设置页：界面（字号/提示弹窗/托盘）、AI 识别、
// 引擎路径（含 onnx 分块检测）、翻译参数四张卡片。
// 从原 app/main.cpp compose 的 currentTab==1 分支拆出（2026-12-07 重构）。
// ─────────────────────────────────────────────────────────────────────────────

#include "eui_neo.h"
#include "app/ui/ui_state.hpp"
#include "app/ui/ui_widgets.hpp"

namespace app {

// 渲染设置页内容（调用方负责 scroll 容器与卡片可用宽度 inW）。
// rs 为渲染快照（渲染只读）；live 为真实 AppState（onChange 写回 cfg 用）。
void renderSettingsPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style, float inW);

} // namespace app