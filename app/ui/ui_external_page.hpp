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

// UTF-16 → UTF-8（Win32 API 返回的宽字符消息转成窄字符）。定义在
// ui_external_page.cpp；main.cpp 的 follow_ui 诊断日志也复用此函数
//（避免重复定义 app::wideToUtf8 导致 LNK2005）。
std::string wideToUtf8(const std::wstring& w);

// 按进程名查找 PID（用于 TerminateProcess）。找到返回 PID，未找到返回 0。
// 与 processRunning 同源（CreateToolhelp32Snapshot 枚举），但返回 PID 而非 bool。
DWORD findProcessIdByName(const wchar_t* exeName);

// ── HTTP 服务进程控制（2026-12-09，外部入口页「启动/停止服务」按钮）──
// 与 external.http.enabled（授权开关）语义独立：这里管的是实际拉起/关闭
// ocr_qf_http.exe 进程。服务以「独立进程」方式启动——不传 CREATE_NEW_PROCESS_GROUP，
// 也不设 JOB 关联，故 GUI 退出后服务继续运行（用户需手动「停止服务」或任务管理器关闭）。

// 端口预检：尝试 bind(bindIp:port)，成功则立即释放并返回 true（端口可用）。
// 与 http/main.cpp 的绑定逻辑同构（AF_INET + SO_REUSEADDR），但**不 listen**——
// 只做占用探测，避免与真实服务抢端口。bindIp 为空或非法时返回 false。
bool isPortAvailable(const std::string& bindIp, int port);

// 启动 HTTP 服务进程（CreateProcessW，独立进程，不等待）。
// 成功返回 true 并填充 outPid；失败返回 false，outErr 给出原因（exe 缺失 / 创建失败）。
// noWindow=true 时不显示黑色控制台窗口（CREATE_NO_WINDOW）；false 保持现状显示窗口。
// 调用方负责先做端口预检与 processRunning 去重。
bool startHttpService(const std::string& exeDirPath, bool noWindow,
                      std::wstring& outErr, DWORD& outPid);

// 停止指定 PID 的进程（TerminateProcess + 等待句柄回收）。
// 成功返回 true；进程已不存在或权限不足返回 false。
bool stopHttpService(DWORD pid);

// 渲染外部入口页（调用方负责 scroll 容器与卡片可用宽度 inW）。
// rs 为渲染快照（渲染只读）；live 为真实 AppState（onChange 写回 cfg 用）。
void renderExternalPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style, float inW);

} // namespace app