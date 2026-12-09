// ─────────────────────────────────────────────────────────────────────────────
// instance_control.cpp — 单实例控制实现。声明与设计动机见 instance_control.hpp。
//
// ── 本次修复的根因记录（2026-12-09）──
// 症状：点「重启」后新实例已启动，但**旧实例没关闭**，出现多个程序同时运行。
//
// 根因：旧代码在 restartApp() 末尾调 app::shutdown() 就以为进程会退出。
// 读 SDK 源码（eui/detail/dsl_app_impl.h:382）可见 shutdown() 只做四件事：
//     core::async::shutdown() → shutdownHandler → dslRuntime().shutdown()
//     → network::shutdown()
// 全是「释放服务资源」，**没有任何一步会让主循环结束**。
// eui_app_run()（share/eui-neo/app/app_main.cpp:544）的主循环条件是
//     while (!glfwWindowShouldClose(window))
// 循环末尾是 glfwWaitEvents()。shutdown() 返回后主线程仍阻塞在
// glfwWaitEvents 上等下一个事件——窗口、托盘、进程全都还活着。
// 于是新进程照常起来，旧进程原地不动。
//
// 修复：重启路径改用 ExitProcess(0) 强制结束本进程（见 ui_flow.cpp）。
// 可以直接强杀的前提：restartApp 在 ExitProcess 之前已完成「保存配置 +
// 关闭常驻引擎」，没有需要优雅收尾的状态；GPU/托盘资源交给系统回收。
//
// ── 顺带修掉的第二个坑：重启时的互斥体竞态 ──
// 旧代码「先 CloseHandle 互斥体 → 再 CreateProcess」。命名互斥体在最后一个
// 句柄关闭时销毁，但**销毁与新建之间存在竞态窗口**：新进程若在这个窗口里
// CreateMutexW，可能仍看到 ERROR_ALREADY_EXISTS，于是误判「已有实例」，
// 激活旧窗口后自杀——表现为「点了重启，旧窗口闪一下，新进程没起来」。
// 新设计：互斥体仍用于常规去重，但「互斥体存在」不再直接判死；
// 旧进程启动新进程前用「重启交信号事件」告知，新进程据此接管互斥体。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/instance_control.hpp"
#include "app/diag_log.hpp"

#include <windows.h>

#include <string>

namespace app {

const wchar_t kInstanceWindowTitlePrefix[] = L"OCR QF";
const wchar_t kInstanceMutexName[] = L"Local\\OCR_QF_SingleInstance";
// 交信号事件用 Local\ 而非 Global\：
//   · Global\ 命名对象需要 SeCreateGlobalPrivilege（管理员/服务权限），
//     普通桌面进程 CreateEventW 会失败（ERROR_PATH_NOT_FOUND=3）；
//   · 重启发生在同一会话内，Local\ 的会话作用域恰好够用；
//   · 与互斥体同为 Local\，二者作用域一致，不会出现「互斥体看得见、
//     事件看不见」的割裂。
const wchar_t kRestartHandoffEventName[] = L"Local\\OCR_QF_RestartHandoff";

// 互斥体句柄。静态对象随进程结束自动释放。
static HANDLE g_instanceMutex = nullptr;

// 当前进程映像路径（小写缓存）。用于排除「标题恰好叫 OCR QF 的其它程序」。
static std::wstring g_thisImageLower;

// ── 取当前 exe 的完整路径（小写，缓存）──
// 大小写无关比较：Windows 路径本身不区分大小写，统一转小写即可。
static const std::wstring& currentImageLower() {
    if (!g_thisImageLower.empty()) return g_thisImageLower;
    wchar_t buf[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, buf, MAX_PATH) == 0) return g_thisImageLower;
    g_thisImageLower.assign(buf);
    for (auto& c : g_thisImageLower) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + 32);
    }
    return g_thisImageLower;
}

// ── 判断窗口是否属于本映像 ──
// EnumWindows 拿到的是「标题匹配」的窗口，还要确认它真是本程序：
// 用户可能把别的窗口命名成 "OCR QF ..."。做法是取窗口进程 PID，
// 再比对进程映像路径。QueryFullProcessImageNameW 是 Vista+ 的全路径查询。
static bool windowBelongsToUs(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == 0) return false;
    // 自己的窗口显然属于本映像。
    if (pid == GetCurrentProcessId()) return true;

    const HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;   // 权限不足/进程已退出：不当作本程序

    wchar_t path[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    const BOOL ok = QueryFullProcessImageNameW(hProc, 0, path, &size);
    CloseHandle(hProc);
    if (!ok || size == 0) return false;

    std::wstring lower(path, size);
    for (auto& c : lower) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + 32);
    }
    return lower == currentImageLower();
}

// ── 枚举「标题前缀匹配 + 属于本映像 + 可见」的窗口 ──
// 找到返回该 HWND，找不到返回 nullptr。
static HWND findLiveInstanceWindow() {
    HWND found = nullptr;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        HWND* out = reinterpret_cast<HWND*>(lp);
        wchar_t buf[256];
        // 只认「可见」窗口：隐藏/销毁中的窗口即使标题匹配也没意义，
        // 激活它会让用户以为程序起来了却什么都看不到。
        if (!IsWindowVisible(h)) return TRUE;
        if (GetWindowTextW(h, buf, 256) == 0) return TRUE;
        const size_t prefixLen = wcslen(kInstanceWindowTitlePrefix);
        if (wcsncmp(buf, kInstanceWindowTitlePrefix,
                    static_cast<int>(prefixLen)) != 0) {
            return TRUE;
        }
        if (!windowBelongsToUs(h)) return TRUE;
        *out = h;
        return FALSE;   // 停止枚举
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

// ── 激活已有实例的窗口 ──
// 三种形态都要覆盖，否则用户会觉得「双击没反应」：
//   · 正常显示但失焦 → SetForegroundWindow 即可；
//   · 被最小化 → SW_RESTORE 还原（对非最小化窗口无害）；
//   · 缩进托盘（GLFW 已 HideWindow）→ 先 SW_SHOW 取消隐藏。
// 顺序关键：先 Show 再 Restore 再置前；反过来会作用在隐藏窗口上而无效。
static void activateInstanceWindow(HWND h) {
    ShowWindow(h, SW_SHOW);
    ShowWindow(h, SW_RESTORE);
    SetForegroundWindow(h);
    // 闪任务栏按钮兜底：调用方不是前台进程时 SetForegroundWindow 会被系统
    // 的前台锁定策略拦下，FlashWindowEx 是这种情况下唯一还能给的反馈。
    FLASHWINFO fi{};
    fi.cbSize = sizeof(fi);
    fi.hwnd = h;
    fi.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;
    fi.uCount = 3;
    fi.dwTimeout = 0;
    FlashWindowEx(&fi);
}

bool resolveExistingInstance() {
    // ① 先看「重启交信号」：置位说明本进程是被旧进程重启拉起来的，
    //    必须接管互斥体继续启动，绝不能去激活旧窗口后自杀。
    //    用 OpenEvent 而非 CreateEvent：本进程是事件的**消费方**，
    //    创建方是旧进程；OpenEvent 拿到已存在对象的句柄即可。
    //    事件为自动复位：WaitForSingleObject 命中即清零信号，
    //    保证「交接只做一次」，后续手动启动仍会走活实例检查。
    HANDLE handoff = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
                                kRestartHandoffEventName);
    if (handoff) {
        const DWORD signaled = WaitForSingleObject(handoff, 0);
        CloseHandle(handoff);
        if (signaled == WAIT_OBJECT_0) {
            diag::log("instance_control: 检测到重启交信号，本进程接管互斥体");
            return false;   // 可接管：继续启动
        }
    }

    // ② 无交信号：互斥体存在且不是重启交接 → 用户重复启动。
    //    再确认一下是否真有活窗口：进程崩溃后互斥体随句柄关闭销毁，
    //    但系统回收与新建之间存在竞态窗口，此时枚举不到窗口就该接管。
    HWND live = findLiveInstanceWindow();
    if (!live) {
        // ③ 互斥体残影：无活实例，接管继续启动。
        diag::log("instance_control: 互斥体残影（无活实例），本进程接管继续启动");
        return false;
    }

    activateInstanceWindow(live);
    diag::log("instance_control: 确认有活实例，已激活其窗口");
    return true;   // 该退出：调用方执行 ExitProcess
}

bool ensureSingleInstance() {
    // 幂等：只在首次调用时真正建互斥体。后续调用一律放行（false），
    // 避免「已检测过」被误读成「已有实例」。
    static bool checked = false;
    if (checked) return false;
    checked = true;

    g_instanceMutex = CreateMutexW(nullptr, TRUE, kInstanceMutexName);
    if (!g_instanceMutex) {
        // 连互斥体都创建不了（句柄耗尽等极端情况）：不能因此阻止用户启动，
        // 记日志后按「新实例」放行。
        diag::log("instance_control: CreateMutexW 失败，按新实例放行 err=" +
                  std::to_string((int)GetLastError()));
        return false;
    }

    // 必须紧跟 CreateMutexW 取错误码：任何 intervening 的 Win32 调用都可能
    // 覆盖它（这正是原实现把 EnumWindows 放在检查之后才安全的原因）。
    if (GetLastError() != ERROR_ALREADY_EXISTS) {
        return false;   // 新实例：保留互斥体句柄，正常继续启动
    }

    // 互斥体已存在。但这**不等于**该退出——可能是重启交接的新进程，
    // 也可能是崩溃残影。用 resolveExistingInstance 区分。
    if (resolveExistingInstance()) {
        diag::log("instance_control: 已有实例在运行，退出本进程");
        return true;
    }
    return false;
}

void releaseInstanceMutex() {
    if (g_instanceMutex) {
        CloseHandle(g_instanceMutex);
        g_instanceMutex = nullptr;
        diag::log("instance_control: 已释放单实例互斥体");
    }
}

bool launchRestartSuccessor() {
    // 1. 置位「重启交信号」事件。新进程启动后据此知道自己是交接者，
    //    会接管互斥体继续启动，而不是激活旧窗口后自杀。
    //    用 CreateEventW（**自动复位**、初始未触发）：旧进程是创建方。
    //    重名时返回已存在对象的句柄，天然去重。
    //
    //    第二个参数 bManualReset 传 FALSE = 自动复位（命名有歧义，注意）：
    //    WaitForSingleObject 命中后系统自动把信号清零，保证「交接只做一次」。
    //    若传 TRUE（手动复位），信号会一直挂着——新进程消费后没人复位，
    //    下一次用户手动启动会被误判成「重启交接」而绕过活实例检查，
    //    重新引入多实例。
    HANDLE handoff = CreateEventW(nullptr, FALSE, FALSE, kRestartHandoffEventName);
    if (handoff) {
        SetEvent(handoff);
        // 不立即 CloseHandle：事件对象在最后一个句柄关闭时销毁，
        // 若旧进程先关而新进程还没 OpenEvent，交接信号就丢了。
        // 交给进程退出时系统回收（旧进程即将 ExitProcess）。
        diag::log("instance_control: 已置位重启交信号");
    } else {
        diag::log("instance_control: 创建交信号事件失败 err=" +
                  std::to_string((int)GetLastError()));
        // 事件创建失败不致命：新进程会走「枚举活窗口」路径，
        // 只要旧窗口已销毁就能正常接管。
    }

    // 2. 释放本进程互斥体（让位给新进程）。
    releaseInstanceMutex();

    // 3. 启动新进程。--gui 显式声明图形界面模式（launcher.cpp 默认即 GUI，
    //    写出来是为了让「这是重启拉起的 GUI」在进程命令行里可读）。
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) {
        diag::log("instance_control: GetModuleFileNameW 失败，无法重启");
        return false;
    }
    std::wstring cmd = std::wstring(L"\"") + exePath + L"\" --gui";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::wstring mutableCmd = cmd;   // CreateProcessW 可能改写缓冲区，需可写副本
    const BOOL ok = CreateProcessW(
        exePath, mutableCmd.data(), nullptr, nullptr, FALSE,
        0, nullptr, nullptr, &si, &pi);
    if (!ok) {
        diag::log("instance_control: CreateProcessW 失败 err=" +
                  std::to_string((int)GetLastError()));
        return false;
    }

    // 线程句柄用不到，直接关；进程句柄交给系统（旧进程即将退出）。
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    diag::log("instance_control: 新进程已启动");
    return true;
}

} // namespace app