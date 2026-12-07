#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_external_page.hpp — 外部入口页：CLI / HTTP / DLL 开关卡片 + 服务地址
// 输入 + 产物/服务自动检测。从原 app/main.cpp compose 的 currentTab==2
// 分支拆出（2026-12-07 重构）。
// ─────────────────────────────────────────────────────────────────────────────

#include "eui_neo.h"
#include "app/ui/ui_state.hpp"
#include "app/ui/ui_widgets.hpp"

#include <tlhelp32.h>   // CreateToolhelp32Snapshot：检测外部服务进程是否运行

namespace app {

// 外部入口检测结果：产物是否存在 + 服务是否在运行
struct ExternalStatus {
    bool cliFile = false;      // ocr_qf_cli.exe 存在
    bool httpFile = false;     // ocr_qf_http.exe 存在
    bool dllFile = false;      // ocr_qf_api.dll 存在
    bool httpRunning = false;  // HTTP 服务进程正在运行
};

// 检测指定进程是否在运行（用于判断 HTTP 服务是否已开启）。
bool processRunning(const wchar_t* exeName);

// 渲染外部入口页（调用方负责 scroll 容器与卡片可用宽度 inW）。
// rs 为渲染快照（渲染只读）；live 为真实 AppState（onChange 写回 cfg 用）。
void renderExternalPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style, float inW);

} // namespace app