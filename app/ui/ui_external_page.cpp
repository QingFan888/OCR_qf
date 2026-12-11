// ─────────────────────────────────────────────────────────────────────────────
// ui_external_page.cpp — 外部入口页渲染实现。声明见 ui_external_page.hpp。
// 从原 app/main.cpp compose 的 currentTab==2 分支拆出（2026-12-07 重构），
// 渲染行为与原内联版本逐行一致。
// ─────────────────────────────────────────────────────────────────────────────

// winsock2 必须先于 windows.h（本文件经 ui_external_page.hpp → ui_state.hpp
// 间接引入 windows.h）。WIN32_LEAN_AND_MEAN 让 windows.h 跳过旧版 winsock.h，
// 否则 ws2tcpip.h 会与 winsock.h 的结构体定义冲突（C2065/C2146 连锁报错）。
// 与 http/main.cpp:36-41 同一约定。
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>   // 端口预检：socket/bind（仅探测占用，不 listen）
#include <ws2tcpip.h>   // inet_pton
#undef WIN32_LEAN_AND_MEAN

#include "app/ui/ui_external_page.hpp"
#include "config/app_config.hpp"

#include <algorithm>
#include <functional>
#include <string>
#include <thread>
#include <chrono>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace app {

// UTF-16 → UTF-8（Win32 API 返回的宽字符消息转成 GUI 渲染用的窄字符）。
// 不能写成 std::string(w.begin(), w.end())——那是逐 wchar_t 截断成 char，
// 中文消息会变成乱码（/W4 下报 C4244）。与 ui_clipboard.cpp 同一套做法。
std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string utf8(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                        &utf8[0], n, nullptr, nullptr);
    return utf8;
}

namespace {
// ── 进程枚举节流缓存（2026-12-10 内存/性能修复）──
// 问题：renderExternalPage 每次 compose 都调 detectExternal → processRunning，
// busy 期间刷新线程以 10Hz 驱动 compose（降频后仍 2Hz），每次都做全系统
// 进程枚举（CreateToolhelp32Snapshot 快照可达数百 KB 内核内存 + 用户态
// 遍历），长时间运行下快照分配 churn 与 GC 压力可观。
// 修法：进程列表缓存 kProcessProbeTtlMs 毫秒，TTL 内直接复用上次结果。
// HTTP 服务启停状态的用户感知延迟 ≤1s，完全可接受（按钮点击后仍有
// 1.5s 复查线程兜底，见下方 btnStart 回调）。
// 仅本文件使用（GUI 单 UI 线程渲染，无并发访问；worker 线程不读缓存）。
constexpr long long kProcessProbeTtlMs = 1000;
std::vector<std::wstring> g_procCache;          // 缓存的进程名列表（小写）
long long g_procCacheTick = 0;                  // 缓存生成时刻（GetTickCount64）

// 取进程名快照：TTL 内复用缓存，过期则重新枚举。
const std::vector<std::wstring>& processSnapshot() {
    const long long now = static_cast<long long>(GetTickCount64());
    if (g_procCacheTick != 0 && now - g_procCacheTick < kProcessProbeTtlMs) {
        return g_procCache;
    }
    g_procCache.clear();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                // 统一转小写存储，比较时无需再关心大小写
                std::wstring name(pe.szExeFile);
                std::transform(name.begin(), name.end(), name.begin(),
                               [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
                g_procCache.push_back(std::move(name));
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    g_procCacheTick = now;
    return g_procCache;
}

bool snapshotContains(const wchar_t* exeName) {
    // exeName 调用方传的字面量都是小写（L"ocr_qf_http.exe"），
    // 这里仍做一次小写化兜底，防将来调用方传大写。
    std::wstring target(exeName);
    std::transform(target.begin(), target.end(), target.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
    const auto& snap = processSnapshot();
    for (const auto& n : snap) {
        if (n == target) return true;
    }
    return false;
}

DWORD snapshotFindPid(const wchar_t* exeName) {
    std::wstring target(exeName);
    std::transform(target.begin(), target.end(), target.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
    // findProcessIdByName 需要真实 PID，缓存里只有名字——
    // 命中缓存时再枚举一次拿 PID（调用频率极低：仅停止服务/退出收尾）。
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring name(pe.szExeFile);
            std::transform(name.begin(), name.end(), name.begin(),
                           [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
            if (name == target) { pid = pe.th32ProcessID; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}
} // namespace

bool processRunning(const wchar_t* exeName) {
    // 走节流缓存（2026-12-10）：busy 期间高频渲染不再每次全量枚举进程。
    return snapshotContains(exeName);
}

// 按进程名查 PID（TerminateProcess 需要 PID，processRunning 只给 bool）。
// 与 processRunning 同一枚举机制，命中即返回，未找到返回 0。
// 注：此函数调用频率极低（停止服务/退出收尾），不走缓存，直接枚举拿真实 PID。
DWORD findProcessIdByName(const wchar_t* exeName) {
    return snapshotFindPid(exeName);
}

ExternalStatus detectExternal() {
    ExternalStatus s;
    const std::string base = exeDir();
    s.cliFile = exists(base + "ocr_qf_cli.exe");
    s.httpFile = exists(base + "ocr_qf_http.exe");
    s.dllFile = exists(base + "ocr_qf_api.dll");
    s.httpRunning = processRunning(L"ocr_qf_http.exe");
    return s;
}

// ── 端口预检（2026-12-09）──
// 与 http/main.cpp:613-629 的绑定逻辑同构，但**只 bind 不 listen**：
// 目的仅是探测「这个端口此刻能不能被绑定」，避免与真实服务抢 listen 队列。
// 探测完立即 closesocket 释放，真实服务启动时再自行 bind。
//
// 关键：**不能设 SO_REUSEADDR**。Windows 上它会让 bind 到一个已被其他进程
// listen 的端口时也成功（与 POSIX 语义相反），导致「端口被占用」探测失效
//（实测：8090 被 ocr_qf_http.exe 占用时，带 SO_REUSEADDR 的预检误报可用）。
// 真实服务设 SO_REUSEADDR 是为了 TIME_WAIT 复用，探测阶段不需要。
bool isPortAvailable(const std::string& bindIp, int port) {
    if (port <= 0 || port > 65535 || bindIp.empty()) return false;

    // ── Winsock 初始化：进程级一次 + 配对 WSACleanup（2026-12-10 内存修复）──
    // WSAStartup 是可重入引用计数，但旧实现只增不减——GUI 生命周期内每次
    // 端口预检都 +1，Winsock 内部状态随调用次数累积（引用计数泄漏）。
    // 现在用 static 标志保证 WSAStartup 全进程只调一次；退出路径的
    // WSACleanup 由 WinsockCleanupGuard 在进程退出时（atexit）执行，
    // 与「进程退出时系统自动回收」语义一致，但不再累积中间状态。
    static const bool wsaOk = [] {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    if (!wsaOk) return false;
    struct WinsockCleanupGuard {
        ~WinsockCleanupGuard() { WSACleanup(); }
    };
    static WinsockCleanupGuard cleanupGuard;
    (void)cleanupGuard;   // static 对象，进程退出时析构 → WSACleanup 配对

    SOCKET srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    if (inet_pton(AF_INET, bindIp.c_str(), &addr.sin_addr) != 1) {
        closesocket(srv);
        return false;   // bindIp 不是合法 IPv4 字面量
    }
    // bind 失败 = 端口被占用（或地址不可用）→ 预检不通过
    const int rc = bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    closesocket(srv);
    return rc == 0;
}

// ── 启动 HTTP 服务进程（2026-12-09）──
// 独立进程语义：不传 CREATE_NEW_PROCESS_GROUP、不设 JOB 对象、不继承句柄，
// 故 GUI 退出后服务进程继续存活（Windows 默认不杀子进程）。
// 标准句柄全部置空：GUI 是 GUI 子系统无控制台，服务进程自带控制台窗口，
// 用户需要看它的启动日志/错误输出时直接看那个窗口即可。
// noWindow=true 时传 CREATE_NO_WINDOW 隐藏黑色控制台窗口（服务仍正常运行，
// 只是无窗口可看）——由配置 external.http.no_window 控制，默认 false=显示。
bool startHttpService(const std::string& exeDirPath, bool noWindow,
                      std::wstring& outErr, DWORD& outPid) {
    outPid = 0;
    const std::string exePath = exeDirPath + "ocr_qf_http.exe";
    if (!exists(exePath)) {
        outErr = L"未找到 ocr_qf_http.exe，请先编译 HTTP 目标";
        return false;
    }

    std::wstring wExe = L"";
    {   // UTF-8 → UTF-16（exeDir 含中文路径时必需）
        int n = MultiByteToWideChar(CP_UTF8, 0, exePath.c_str(), -1, nullptr, 0);
        if (n > 0) { wExe.resize(static_cast<size_t>(n)); MultiByteToWideChar(CP_UTF8, 0, exePath.c_str(), -1, wExe.data(), n); }
    }
    if (wExe.empty()) { outErr = L"可执行文件路径转换失败"; return false; }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // 命令行只需 exe 路径本身（端口/地址由服务自己读 config.ini）
    std::wstring cmd = L"\"" + wExe + L"\"";
    // noWindow：隐藏黑色控制台窗口。CREATE_NO_WINDOW 让 console 子进程不创建
    // 控制台窗口（其 stdout/stderr 句柄仍有效，只是无处显示）。
    const DWORD createFlags = noWindow ? CREATE_NO_WINDOW : 0;
    const BOOL ok = CreateProcessW(wExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                   createFlags, nullptr, nullptr, &si, &pi);
    if (!ok) {
        outErr = L"进程创建失败，Windows 错误码 " + std::to_wstring(GetLastError());
        return false;
    }
    outPid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);   // 独立进程：不留句柄，避免 GUI 退出时句柄泄漏告警
    return true;
}

// ── 停止 HTTP 服务进程（2026-12-09）──
// 用 TerminateProcess 而非 WM_CLOSE：HTTP 服务是控制台程序，没有窗口可发
// 关闭消息；TerminateProcess 可靠且无需服务配合。强杀后服务无清理机会，
// 但它本身无持久状态（config.ini 只读），强杀安全。
bool stopHttpService(DWORD pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    const BOOL ok = TerminateProcess(h, 0);
    if (ok) WaitForSingleObject(h, 3000);   // 最多等 3s 回收，避免悬挂
    CloseHandle(h);
    return ok != FALSE;
}

void renderExternalPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style, float inW) {
    widgets::hint(ui, "hint_external",
        "三种外部集成的开启/关闭。开关写入 config.ini，统一入口 OCR_qf.exe 与 DLL 会读取并遵守；"
        "状态为自动检测结果（产物是否存在、HTTP 服务是否在运行）。"
        "HTTP 服务的端口、绑定地址与抓屏开关可在此修改，避免端口冲突；修改后需重启 HTTP 服务生效。"
        "「启动/停止服务」按钮直接拉起或关闭 ocr_qf_http.exe 进程（独立进程，GUI 关闭后服务继续运行）。",
        style);

    // 渲染时实时检测一次外部入口状态（进程枚举 + 文件存在性）
    const ExternalStatus ext = detectExternal();

    // ⓘ 浮层 zIndex 递减计数器（本页无卡片间共享，局部维护即可）
    int tipZ = 2000;

    // 外部入口输入框：与设置页 addInput 相同，但额外 requestUpdate
    // 让「当前地址」状态行立即刷新；落盘走防抖（2026-12-08，P1-I4）——
    // 逐键 input 只更新内存 + requestUpdate，300ms 静默后由 config 层
    // worker 一次性写盘，避免连续输入时密集磁盘 IO。
    auto extInput = [&](const char* id, const char* label, std::string& field, const char* tip) {
        const auto& th = style.th;
        ui.text(std::string(id) + ".label").text(label)
           .fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto in = components::input(ui, id);
        in.size(inW, 34.0f).fontSize(widgets::scaledFont(style.fs, 13.0f))
          .value(field).placeholder(label).theme(th);
        // 2026-12-11 重构：防抖落盘收口到 mutateConfigDefer（内部先 flush 旧
        // 快照）。field 是 g_appState.cfg 成员的 std::string&，引用跨帧稳定。
        // 刷新与落盘解耦：requestUpdate 只驱动重绘（刷新「当前地址」状态行），
        // 无落盘竞态，故放在 mutateConfigDefer 之外。
        in.onChange([&field](const std::string& v) {
            app::mutateConfigDefer([&field, v](AppState&) {
                field = v;
            });
            app::requestUpdate();
        });
        in.build();
        if (tip && tip[0]) widgets::addInfo(ui, id, tip, 16.0f, 16.0f, style, inW, tipZ);
    };

    // 整数输入框（外部入口页专用）：解析失败不改动字段，成功后经 clampFn 钳制
    // 再写回并 requestConfigSave 防抖落盘（与 extInput 同一落盘策略）。
    // 与设置页的 widgets::addClampedInput 区别：本页无 SetCtx（tipZ 是本页局部
    // 变量），故独立实现；钳制规则与 loadConfig/saveConfig 的 validateConfig
    // 共用同一批 clamp 函数，改范围只改一处。
    auto extIntInput = [&](const char* id, const char* label, int& field,
                           std::function<int(int)> clampFn, const char* tip) {
        const auto& th = style.th;
        ui.text(std::string(id) + ".label").text(label)
           .fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto in = components::input(ui, id);
        in.size(inW, 34.0f).fontSize(widgets::scaledFont(style.fs, 13.0f))
          .value(std::to_string(field)).placeholder(label).theme(th);
        // 2026-12-11 重构：防抖落盘收口到 mutateConfigDefer。解析失败
        //（非数字/空串）时直接返回、不触碰配置也不落盘（与设置页
        // addClampedInput 语义一致）。field 是 g_appState.cfg 成员的 int&，
        // 引用跨帧稳定，经捕获链传入最内层 lambda 赋值。
        in.onChange([&field, clampFn](const std::string& v) {
            int parsed;
            try {
                parsed = clampFn(std::stoi(v));
            } catch (...) {
                return;   // 保持原值，不落盘
            }
            app::mutateConfigDefer([&field, parsed](AppState&) {
                field = parsed;
            });
        });
        in.build();
        if (tip && tip[0]) widgets::addInfo(ui, id, tip, 16.0f, 16.0f, style, inW, tipZ);
    };

    auto extCard = [&](const char* id, const char* title,
                       bool enabled, const std::string& statusText,
                       std::function<void(bool)> onToggle,
                       std::function<void()> extra) {
        widgets::addCard(ui, id, title, style, inW, [&]() {
            ui.text(std::string(id) + ".status")
               .text(statusText).fontSize(widgets::scaledFont(style.fs, 12.0f))
               .width(core::SizeValue::fill()).wrap(true)
               .color(components::theme::withOpacity(style.th.text, 0.78f)).build();
            auto chk = components::checkbox(ui, std::string(id) + ".chk");
            // 文案明确「授权」语义，避免与下方「启动服务」按钮（管实际进程）混淆：
            // 开关 = 允许统一入口 OCR_qf.exe --cli/--http 转发；按钮 = 真正拉起进程。
            chk.text(enabled ? "已允许外部调用（点击撤销）" : "已禁止外部调用（点击允许）")
               .checked(enabled)
               .size(inW, 32.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(style.th);
            // 2026-12-11 重构：统一写入口。onToggle 是调用方传入的回调
            //（std::function<void(bool)>，内部写 live.cfg，live==g_appState），
            // 整体放进 mutate 回调；落盘与刷新由 mutateConfigNow 收口。
            chk.onChange([onToggle](bool on) {
                app::mutateConfigNow([onToggle, on](AppState&) {
                    onToggle(on);
                });
            });
            chk.build();
            extra();
        });
    };

    extCard("ext_cli", "CLI 命令行工具",
            live.cfg.external_cli,
            std::string("产物 ocr_qf_cli.exe：")
                + (ext.cliFile ? "已就绪" : "缺失（先编译 ocr_qf_cli）")
                + "  |  开关：" + (live.cfg.external_cli ? "开启" : "关闭"),
            [&live](bool on) { live.cfg.external_cli = on; },
            []() {});

    extCard("ext_http", "HTTP API 服务",
            live.cfg.external_http,
            std::string("产物 ocr_qf_http.exe：")
                + (ext.httpFile ? "已就绪" : "缺失（先编译 ocr_qf_http）")
                + "  |  服务：" + (ext.httpRunning ? "运行中" : "未运行")
                + "  |  当前地址：http://" + live.cfg.external_http_bind
                + ":" + live.cfg.external_http_port
                + "  |  开关：" + (live.cfg.external_http ? "开启" : "关闭"),
            [&live](bool on) { live.cfg.external_http = on; },
            [&]() {
                extInput("ext_http_port", "监听端口",
                          live.cfg.external_http_port,
                          "范围 1-65535，默认 8080；修改后需重启 HTTP 服务生效");
                extInput("ext_http_bind", "绑定地址",
                          live.cfg.external_http_bind,
                          "默认 127.0.0.1（仅本机）；修改后需重启 HTTP 服务生效");

                // ── 服务跟随 UI 同开同关（2026-12-10）──
                // 开启后：GUI 启动时自动拉起 ocr_qf_http.exe（走端口预检 + 去重，
                // 失败静默），GUI 关闭时自动停止该服务。受上方「允许外部调用」
                // 授权开关约束——授权关闭时不自动起服务。不跟随时服务需手动点
                // 「启动服务」，GUI 退出后存活。修改后对**下一次** GUI 启动生效。
                widgets::addCheckboxWithTip(
                    ui, "ext_http_follow_ui", "服务跟随 UI 同开同关",
                    live.cfg.external_http_follow_ui,
                    [](bool v) {
                        app::mutateConfigNow([v](AppState& st) {
                            st.cfg.external_http_follow_ui = v;
                        });
                    },
                    "开启后，HTTP 服务随本窗口启动而自动启动、随本窗口关闭而停止"
                    "（自动启动走端口预检与去重，失败不会打扰你）。受上方「允许外部"
                    "调用」授权开关约束。不跟随时服务需手动点「启动服务」，且 GUI "
                    "退出后服务继续运行。修改后对下一次 GUI 启动生效。",
                    style, inW, tipZ);

                // ── 控制台窗口隐藏（2026-12-09）──
                // 默认隐藏黑色控制台窗口（2026-12-10 起 no_window 默认 true）；
                // 关闭后启动服务显示窗口（便于看启动日志/错误输出）。仅影响下一次
                // 启动的进程。
                widgets::addCheckboxWithTip(
                    ui, "ext_http_no_window", "显示 HTTP 服务控制台窗口",
                    !live.cfg.external_http_no_window,
                    [](bool v) {
                        app::mutateConfigNow([v](AppState& st) {
                            st.cfg.external_http_no_window = !v;
                        });
                    },
                    "勾选后，启动 HTTP 服务时显示黑色控制台窗口（便于看启动日志/"
                    "错误输出）；不勾选则窗口隐藏（服务仍在后台正常运行）。默认隐藏。"
                    "仅影响下一次启动的服务进程，已运行的服务不受影响。排查问题时"
                    "如需看窗口日志，请勾选本开关；也可开 diag.enabled=1 写日志文件。",
                    style, inW, tipZ);

                // ── HTTP 抓屏设置（2026-12-09，无头抓屏第一步的配套开关）──
                // interactive_capture 是第二步「覆盖层框选」的总开关：开启后
                // HTTP 客户端可触发服务器屏幕框选截图（需用户在覆盖层上操作）。
                // 第一版无头抓屏（/capture、/ocr_capture）不受此开关限制，任何
                // 情况下可用——此开关只管「交互式」那一路。
                widgets::addCheckboxWithTip(
                    ui, "ext_http_interactive_capture", "允许 HTTP 交互式截图",
                    live.cfg.external_http_interactive_capture,
                    [](bool v) {
                        app::mutateConfigNow([v](AppState& st) {
                            st.cfg.external_http_interactive_capture = v;
                        });
                    },
                    "开启后，HTTP 客户端可触发服务器屏幕框选截图（用户在覆盖层上"
                    "拖拽选区）。默认关闭。第一版无头抓屏（/capture、/ocr_capture）"
                    "不受此开关限制。修改后需重启 HTTP 服务生效。",
                    style, inW, tipZ);

                // 交互式截图超时秒数：合法域 10~300，clampCaptureTimeout 钳制
                //（与 loadConfig/saveConfig 共用同一实现），超时返回 HTTP 408。
                extIntInput("ext_http_capture_timeout", "交互式截图超时（秒）",
                            live.cfg.external_http_capture_timeout_sec,
                            [](int v) { return ocr_qf::clampCaptureTimeout(v); },
                            "范围 10~300，默认 60；超范围自动钳制。仅交互式截图"
                            "开启时有意义，超时返回 408。修改后需重启 HTTP 服务生效。");

                // ── HTTP 服务进程启停按钮（2026-12-09）──
                // 语义区分：上方 checkbox 是「授权开关」（管 OCR_qf.exe --http 转发），
                // 这里两个按钮管「实际进程」（拉起/关闭 ocr_qf_http.exe）。
                // 服务以独立进程运行：GUI 退出后继续存活，需手动「停止服务」。
                //
                // 启动流程（对应四个坑的解法）：
                //   坑3 端口预检 → isPortAvailable 失败直接提示，不盲启；
                //   坑2 异步复查 → CreateProcess 后置 starting 标志，1.5s 后线程
                //        复查 processRunning 再刷新，失败写 httpSvcMsg 而非弹框；
                //   坑4 独立进程 → startHttpService 不传 CREATE_NEW_PROCESS_GROUP、
                //        不留进程句柄，GUI 退出不影响服务；
                //   坑1 文案消歧 → checkbox 已改「允许外部调用」，按钮叫「启动服务」。
                const int portNum = atoi(live.cfg.external_http_port.c_str());
                const bool portOk = ocr_qf::validHttpPort(live.cfg.external_http_port);

                ui.row("ext_http_svc_row").width(inW).gap(8.0f).content([&] {
                    // 启动按钮：服务未运行 且 非启动中 时可点
                    auto btnStart = components::button(ui, "ext_http_svc_start");
                    btnStart.icon(0xF061).text("启动服务")   // 0xF061 = 播放/启动图标
                           .size((inW - 8.0f) / 2.0f, 38.0f)
                           .fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(style.th, true)
                           .disabled(ext.httpRunning || rs.httpSvcStarting || !portOk);
                    // 捕获说明：ext 是本页栈上局部值（detectExternal() 返回值），
                    // 不可被跨帧回调引用捕获；此回调体只用 live/portOk/portNum，
                    // 故不捕获 ext（2026-12-10 清理无用捕获，消除隐患）。
                    btnStart.onClick([&live, portOk, portNum]() {
                        // 坑3：端口预检——冲突直接提示，不盲启
                        if (!portOk) {
                            std::lock_guard<std::mutex> lock(g_stateMtx);
                            live.httpSvcMsg = "端口配置非法（" + live.cfg.external_http_port + "），请检查「监听端口」";
                            live.httpSvcMsgError = true;
                            app::requestUpdate();
                            return;
                        }
                        if (!isPortAvailable(live.cfg.external_http_bind, portNum)) {
                            std::lock_guard<std::mutex> lock(g_stateMtx);
                            live.httpSvcMsg = "端口 " + live.cfg.external_http_port + " 已被占用，请更换端口或关闭占用程序";
                            live.httpSvcMsgError = true;
                            app::requestUpdate();
                            return;
                        }
                        // 坑2：先标记「启动中」禁用按钮，防连点重复创建进程
                        {
                            std::lock_guard<std::mutex> lock(g_stateMtx);
                            live.httpSvcStarting = true;
                            live.httpSvcMsg.clear();
                            live.httpSvcMsgError = false;
                        }
                        app::requestUpdate();

                        std::wstring startErr;
                        DWORD pid = 0;
                        bool started = startHttpService(exeDir(), live.cfg.external_http_no_window, startErr, pid);

                        // 坑2：异步复查——1.5s 后确认进程真的活着，再刷新状态。
                        // 不在此处同步等待（会卡 UI 线程），也不弹 MessageBox
                        //（GUI 无控制台，弹框体验差），失败写 httpSvcMsg 状态行提示。
                        // live 是 SDK 托管的 ui.state<AppState> 引用，生命周期与 app
                        // 一致，detach 线程捕获安全（与 ui_clipboard.cpp 同模式）。
                        std::thread([&live, started, startErr]() {
                            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                            std::lock_guard<std::mutex> lock(g_stateMtx);
                            live.httpSvcStarting = false;
                            if (!started) {
                                live.httpSvcMsg = "启动失败：" + wideToUtf8(startErr);
                                live.httpSvcMsgError = true;
                            } else if (!processRunning(L"ocr_qf_http.exe")) {
                                // 进程创建成功但很快退出（端口冲突/配置错误/令牌缺失等）
                                live.httpSvcMsg = "服务启动后立即退出，请检查端口占用或 config.ini 配置";
                                live.httpSvcMsgError = true;
                            } else {
                                live.httpSvcMsg = "HTTP 服务已启动（独立进程，GUI 关闭后继续运行）";
                                live.httpSvcMsgError = false;
                            }
                            app::requestUpdate();
                        }).detach();
                    });
                    btnStart.build();

                    // 停止按钮：仅服务运行中时显示（避免灰按钮误导）
                    if (ext.httpRunning) {
                        auto btnStop = components::button(ui, "ext_http_svc_stop");
                        btnStop.icon(0xF1F8).text("停止服务")   // 0xF1F8 = 停止/关闭图标
                               .size((inW - 8.0f) / 2.0f, 38.0f)
                               .fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(style.th, false);
                        btnStop.onClick([&live]() {
                            // TerminateProcess 需要 PID，按进程名枚举查找
                            DWORD pid = findProcessIdByName(L"ocr_qf_http.exe");
                            if (pid == 0) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                live.httpSvcMsg = "未找到运行中的 HTTP 服务进程";
                                live.httpSvcMsgError = true;
                                app::requestUpdate();
                                return;
                            }
                            const bool ok = stopHttpService(pid);
                            std::lock_guard<std::mutex> lock(g_stateMtx);
                            live.httpSvcMsg = ok ? "HTTP 服务已停止" : "停止失败（权限不足？）";
                            live.httpSvcMsgError = !ok;
                            app::requestUpdate();
                        });
                        btnStop.build();
                    }
                }).build();

                // 启停结果提示行（错误用主题警示色 / 成功用普通文字色）
                if (!rs.httpSvcMsg.empty()) {
                    ui.text("ext_http_svc_msg")
                       .text(rs.httpSvcMsg)
                       .fontSize(widgets::scaledFont(style.fs, 12.0f))
                       .width(core::SizeValue::fill()).wrap(true)
                       .color(rs.httpSvcMsgError ? style.warn
                                                 : components::theme::withOpacity(style.th.text, 0.78f))
                       .build();
                }
            });

    extCard("ext_dll", "DLL 动态链接库",
            live.cfg.external_dll,
            std::string("产物 ocr_qf_api.dll：")
                + (ext.dllFile ? "已就绪" : "缺失（先编译 ocr_qf_api）")
                + "  |  开关：" + (live.cfg.external_dll ? "开启" : "关闭"),
            [&live](bool on) { live.cfg.external_dll = on; },
            []() {});
}

} // namespace app