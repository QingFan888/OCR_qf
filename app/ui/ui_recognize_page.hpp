#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_recognize_page.hpp — 识别页：识别配置卡、截图选项卡、识别结果卡
//（警示横幅 + 复制按钮 + 原文分段渲染 + 译文）、性能指标卡（2×2 磁贴）。
// 从原 app/main.cpp compose 的 currentTab==0 分支拆出（2026-12-07 重构）。
// ─────────────────────────────────────────────────────────────────────────────

#include "eui_neo.h"
#include "app/ui/ui_state.hpp"
#include "app/ui/ui_widgets.hpp"

namespace app {

// 渲染识别页内容（调用方负责 scroll 容器与卡片可用宽度 inW）。
// rs   为渲染快照（compose 开头 snapshotState 得到），渲染全程只读 rs；
// live 为真实 AppState（onClick/onChange 写回 cfg/status 用，加 g_stateMtx 锁）。
void renderRecognizePage(eui::Ui& ui, const RenderState& rs, AppState& live,
                         const widgets::Style& style, float inW);

} // namespace app