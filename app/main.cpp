// ─────────────────────────────────────────────────────────────────────────────
// main.cpp — EUI-NEO GUI 入口：dslAppConfig / compose 骨架 / 侧边栏 /
//            单实例 / 自测钩子。
//
// 2026-12-07 重构：原文件 1900+ 行混杂状态、流程、结果卡片、设置页、外部入口页，
// 现按职责拆分到 app/ui/：
//   · app/ui/ui_state.hpp/.cpp     —— 状态/锁/引擎缓存/配置加载
//   · app/ui/ui_flow.cpp           —— runFlow/doWork/剪贴板/提示弹窗/刷新线程
//   · app/ui/ui_widgets.cpp        —— 卡片/输入框/ⓘ 提示等通用构件
//   · app/ui/ui_recognize_page.cpp —— 识别页
//   · app/ui/ui_settings_page.cpp  —— 设置页
//   · app/ui/ui_external_page.cpp  —— 外部入口页
// 本文件只保留「应用入口 + 页面骨架 + 侧边栏」，compose 通过三个
// renderXxxPage() 分派到对应页面。行为与重构前一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "eui_neo.h"
#include "eui/app.h"          // app::requestUpdate / app::shutdown
#include "app/ui/ui_state.hpp"
#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_theme.hpp"
#include "app/ui/ui_names.hpp"
#include "app/ui/ui_recognize_page.hpp"
#include "app/ui/ui_settings_page.hpp"
#include "app/ui/ui_external_page.hpp"
#include "app/ui/status_layout.hpp"   // 状态行字号钳制 + 按宽截断（2026-12-09）
#include "config/app_config.hpp"
#include "app/screen_capture.hpp"
#include "app/diag_log.hpp"
#include "app/instance_control.hpp"   // 单实例控制（2026-12-09 从本文件拆出）

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <thread>
#include <vector>

#include <windows.h>
#include <windowsx.h>   // GET_X_LPARAM / GET_Y_LPARAM（WM_NCHITTEST 鼠标坐标解析）
#include <tlhelp32.h>   // CreateToolhelp32Snapshot：检测外部服务进程是否运行

namespace app {

// ═══════════════════════════════════════════════════════════════════════════
// 无边框窗口支持（2026-12-10 路 1：主窗口 + 设置窗口自绘标题栏）
//
// 背景：EUI-NEO v0.6.7 的 `decorated` 是 **app 级全局**配置（DslAppConfig），
// 子窗口 DslWindowConfig 没有 per-window 开关；且 SDK 的 app_main.cpp 在
// createManagedWindow 里构造 WindowCreateRequest 时根本不设 decorated（取默认
// true），所以子窗口创建出来始终带原生标题栏。
//
// 本方案**零 SDK 改动**：
//   · 主窗口：cfg.decorated(false) —— SDK 原生支持；
//   · 设置子窗口：照常 openWindow 创建（带原生标题栏），compose 首帧用
//     FindWindowW 拿到 HWND 后 SetWindowLongPtr 剥掉 WS_CAPTION/WS_THICKFRAME
//     —— 标准 Win32 操作，GLFW 只管消息泵、不锁样式；
//   · 拖拽：SDK 的 beginWindowMove 在 Windows 无实现（只 X11/Wayland），
//     改用经典 Win32 hack：ReleaseCapture + SendMessage(WM_NCLBUTTONDOWN,
//     HTCAPTION)，让系统接管标题栏拖拽；
//   · 关窗：SDK 无「关闭子窗口」API，用 PostMessage(WM_CLOSE) 走 GLFW 的
//     close 回调 → shouldClose → runner 的 pruneClosedWindows 自动销毁。
//
// 已知局限（如实记录）：设置窗口从「创建」到「剥样式」之间可能有一帧带原生
// 标题栏的闪烁。compose 首帧即剥样式，实测窗口创建与首帧间隔极短，可接受。
// ═══════════════════════════════════════════════════════════════════════════

// 按窗口标题找「本进程拥有的」HWND。找不到返回 nullptr。
//
// 2026-12-11 关键修复：原实现用裸 ::FindWindowW(nullptr, title) 全局匹配，
// 会命中**其它进程**的同名窗口——实测 Windows「设置」应用的宿主进程
// ApplicationFrameHost.exe 主窗口标题恰为「设置」，导致设置窗口单例探测
// 永久误判「已打开」，点侧边栏「设置」再也弹不出窗口（用户报告的根因）。
// 修法：改用 EnumWindows 回调，逐窗口取所属进程 ID，只保留与当前进程相同
// 且标题完全相等的窗口。主窗口 "OCR QF" 与设置窗口「设置」都在本进程内，
// 进程过滤后标题唯一性恢复成立。
struct FindTitleCtx {
    const wchar_t* title;
    DWORD          pid;
    HWND           found;
};
static BOOL CALLBACK findTitleProc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<FindTitleCtx*>(lp);
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;            // 跳过非本进程窗口
    wchar_t t[256] = {};
    const int len = ::GetWindowTextW(hwnd, t, 256);
    if (len <= 0) return TRUE;
    if (::lstrcmpW(t, ctx->title) == 0) {        // 精确匹配（含进程过滤）
        ctx->found = hwnd;
        return FALSE;                            // 停止枚举
    }
    return TRUE;
}
static HWND findWindowByTitle(const wchar_t* title) {
    FindTitleCtx ctx{title, ::GetCurrentProcessId(), nullptr};
    ::EnumWindows(findTitleProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

// 剥掉窗口的原生标题栏与可调边框样式（无边框化）。
// 只动 GWL_STYLE，不动 GWL_EXSTYLE；WS_POPUP 不需要——保留 WS_OVERLAPPED 的
// 父窗口关系，GLFW 的输入桥接与消息泵不受影响。
// 返回是否成功改动样式。
static bool stripWindowFrame(HWND hwnd) {
    if (!hwnd) return false;
    const LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR want = style & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX |
                                     WS_MAXIMIZEBOX | WS_SYSMENU);
    if (want == style) return false;   // 已是无边框
    return ::SetWindowLongPtrW(hwnd, GWL_STYLE, want) != 0;
}

// 让窗口进入「可拖拽」状态：释放鼠标捕获 + 注入 WM_NCLBUTTONDOWN/HTCAPTION，
// 由 Windows 的 MoveLoop 接管后续拖拽直到鼠标松开。这是无边框窗口拖拽的标准
// Win32 手法（SDK 的 beginWindowMove 在 Windows 无实现）。
static void beginTitleBarDrag(HWND hwnd) {
    if (!hwnd) return;
    ::ReleaseCapture();
    ::SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
}

// 最小化窗口（自绘标题栏的「—」按钮）。
// 注意：最小化态下 SDK 主循环走 glfwWaitEventsTimeout(0.25) 分支（app_main.cpp:576），
// 事件泵仍在，但为保持与托盘恢复一致的唤醒语义，这里不额外投空事件——
// 最小化由用户主动触发，任务栏/Alt+Tab 的还原本身就会产生窗口事件。
static void minimizeWindow(HWND hwnd) {
    if (hwnd) ::ShowWindow(hwnd, SW_MINIMIZE);
}

// 关闭子窗口：PostMessage WM_CLOSE → GLFW close 回调置 shouldClose →
// SDK runner 的 pruneClosedWindows 检测到后销毁窗口与 Runtime。
static void closeWindowByPostMessage(HWND hwnd) {
    if (hwnd) ::PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

// ═══════════════════════════════════════════════════════════════════════════
// 无边框窗口缩放支持（2026-12-11 方案 B：样式恢复 + WM_NCHITTEST 命中测试）
//
// 背景（实测根因）：主窗口 cfg.decorated(false) 后，GLFW 创建出的窗口样式为
// WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU——**没有 WS_THICKFRAME**（可缩放边框），
// 也没有任何补回机制，故窗口完全无法调整大小。设置窗口同理（stripWindowFrame
// 主动剥掉了 WS_THICKFRAME）。SDK 的 GLFW 后端未暴露缩放相关 API。
//
// 方案 B 两步（零 SDK 改动，业界无边框窗口通用做法，Electron/Tauri 底层同此）：
//   ① SetWindowLongPtr 补回 WS_THICKFRAME（样式恢复）；
//   ② 子类化 WndProc，拦截 WM_NCHITTEST：鼠标落在窗口边缘时返回对应 HT* 码，
//      Windows 即接管缩放（光标自动变化、支持 Win+方向键贴靠）。
//
// 关键设计决策：
//   · **只恢复 WS_THICKFRAME，不加 WS_CAPTION**：GLFW 创建窗口时按「有标题栏」
//     预留了边框空间，若此时再加 WS_CAPTION 会改变窗口 rect 布局（标题栏高度
//     被计入），破坏自绘标题栏与内容的贴合。只补 WS_THICKFRAME 即可让系统
//     具备缩放能力，视觉仍是无边框。
//   · **命中测试避开顶部 36px**：该区域留给自绘标题栏（走 EUI onPress →
//     beginTitleBarDrag → HTCAPTION，与现有拖拽逻辑无缝衔接），避免 WndProc
//     与 EUI 指针事件两套系统抢同一片区域。四边 8px 物理像素为缩放手柄。
//   · **最小化态禁用边缘缩放**：IsIconic 时直接 HTCLIENT，防止图标化窗口
//     边缘误触发缩放；IsZoomed（最大化）时四边仍为 HTCLIENT——系统对最大化
//     窗口的边缘缩放本身有约束，交给系统处理即可。
//   · **幂等挂载**：按 HWND 记录已子类化窗口，同一窗口只挂一次；窗口销毁后
//     句柄不再被 findWindowByTitle 命中，重开的新句柄会重新挂载。
//   · **GWL_ID 传 0 给原 WndProc**：GLFW 的窗口过程按句柄索引内部分配器，
//     GWLP_ID 实际不被使用，传 0 安全（与 DefWindowProc 约定一致）。
// ═══════════════════════════════════════════════════════════════════════════

// 自绘标题栏高度（px，逻辑单位）。compose 布局与 WM_NCHITTEST 命中测试共用，
// 单一来源避免两处漂移（主窗口/设置窗口标题栏均为此值）。
constexpr float kTitleBarH = 36.0f;

// 窗口边缘缩放命中宽度（物理像素）。8px 与系统默认拖拽边宽度手感一致。
constexpr int kResizeBorderPx = 8;

// 每个窗口一份的原生 WndProc 备份（子类化时保存）。
struct SubclassEntry {
    HWND          hwnd = nullptr;
    WNDPROC       origProc = nullptr;
};
static std::vector<SubclassEntry> g_subclassList;

static LRESULT CALLBACK resizeWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC orig = nullptr;
    for (const auto& e : g_subclassList) {
        if (e.hwnd == hwnd) { orig = e.origProc; break; }
    }
    if (msg == WM_NCHITTEST) {
        // 最大化/最小化态不做边缘缩放（最大化交给系统，最小化防误触）。
        if (!::IsIconic(hwnd) && !::IsZoomed(hwnd)) {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ::ScreenToClient(hwnd, &pt);
            RECT rc{};
            ::GetClientRect(hwnd, &rc);
            const bool inL = pt.x < kResizeBorderPx;
            const bool inR = pt.x >= rc.right - kResizeBorderPx;
            const bool inT = pt.y < kResizeBorderPx;   // 顶部由自绘标题栏接管，不拦
            const bool inB = pt.y >= rc.bottom - kResizeBorderPx;
            if (inT || inB) {
                if (inL) return HTBOTTOMLEFT;
                if (inR) return HTBOTTOMRIGHT;
                return HTBOTTOM;
            }
            if (inL) return HTLEFT;
            if (inR) return HTRIGHT;
        }
        return HTCLIENT;   // 其余区域交还 EUI 处理（含自绘标题栏拖拽）
    }
    return ::CallWindowProcW(orig ? orig : ::DefWindowProcW, hwnd, msg, wp, lp);
}

// 补回 WS_THICKFRAME 并子类化 WndProc，使无边框窗口获得边缘缩放能力。
// 幂等：同一 HWND 只处理一次。返回本帧是否做了样式改动（供调用方落日志）。
static bool enableBorderlessResize(HWND hwnd) {
    if (!hwnd) return false;
    bool styleChanged = false;
    const LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & WS_THICKFRAME) == 0) {
        ::SetWindowLongPtrW(hwnd, GWL_STYLE, style | WS_THICKFRAME);
        styleChanged = true;
    }
    for (const auto& e : g_subclassList) {
        if (e.hwnd == hwnd) return styleChanged;   // 已挂载，不重复
    }
    WNDPROC orig = reinterpret_cast<WNDPROC>(
        ::SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(resizeWndProc)));
    if (orig) {
        g_subclassList.push_back(SubclassEntry{hwnd, orig});
    }
    return styleChanged;
}

// 判断按标题找到的窗口句柄是否「真实存活」。
// 背景：PostMessage(WM_CLOSE) 是异步的——消息入队后要等下一帧事件泵才由 GLFW
// 置 shouldClose，SDK 的 pruneClosedWindows 再销毁窗口（DestroyWindow）。这期间
// FindWindowW 仍能找到句柄，但窗口逻辑上已死。
// 注意：GLFW 公共 API 只有 glfwGetWin32Window（GLFWwindow*→HWND），**没有**
// HWND→GLFWwindow* 反向查询，应用层无法经 GLFW 读 shouldClose（2026-12-10 托盘
// 修复时已实锤）。故这里改用纯 Win32 判定，不依赖 GLFW：
//   · IsWindow(hwnd)         → 句柄是否仍有效（DestroyWindow 后即失效）；
//   · 两者皆真               → 窗口存活，不重复打开；
//   · 任一为假               → 窗口已销毁/关闭途中，放行重开。
static bool isWindowAlive(HWND hwnd) {
    if (!hwnd) return false;
    return ::IsWindow(hwnd) != FALSE;
}

// ── 设置窗口「逻辑关闭」标记（2026-12-11 加固）──
// 背景：单例判据此前完全依赖「物理句柄实时探测」（FindWindowW + IsWindow）。
// 但窗口从「用户点关闭」到「SDK pruneClosedWindows 真正销毁」之间存在异步
// 窗口期（PostMessage 入队 → 下一帧事件泵 → DestroyWindow）。若程序此时
// 出错（主循环停止推进/异常），销毁永远不会发生，残留句柄让单例探测永久
// 判定「已存活」→ 此后每次点「设置」都静默跳过，窗口再也弹不出来
//（用户报告的「程序出现错误后点设置不再弹出」的根因）。
// 修法：点击自绘关闭按钮的那一刻即置位本标记，单例探测升级为
// 「物理存活 且 未标记逻辑关闭」——逻辑关闭立即生效，不再等待物理销毁。
// 标记只在窗口确认创建（compose 首帧）后复位，避免误伤重开。
static std::atomic<bool> g_settingsCloseRequested{false};

// ═══════════════════════════════════════════════════════════════════════════
// 窗口首开定位（2026-12-11）：主窗口 + 设置子窗口的默认位置。
//
// 背景（SDK 实测结论）：
//   · SDK 的 GLFW 版 createWindow（window_backend.cpp:540）只调
//     glfwCreateWindow(w,h,title,nullptr,share)，**完全忽略** x/y/positionSet
//     —— 与 SDL 版（window_backend.cpp:336，用 SDL_WINDOWPOS_CENTERED）行为
//     不同。因此主窗口的 cfg.centerWindow() 实际不生效，窗口落 (0,0)。
//   · 子窗口（设置）连 DslWindowRequest 都没有位置字段，createManagedWindow
//     同样不设位置 → 也是 (0,0)。
//   · SDK 无暴露任何「设置窗口位置」的公开 API（app.h 只有 initialWindowX/Y/
//     PositionSet 读取接口）。
// 结论：默认位置只能由应用层在拿到 HWND 后用 Win32 自行设置。
//
// 定位策略（对齐常规桌面软件惯例 + OS 原生行为）：
//   · 主窗口：工作区（排除任务栏）内水平居中、垂直偏上 1/3 处——与 Windows
//     「让窗口落在可用区域」的直觉一致；内容重心偏上（本窗口内容本就上密下疏）。
//   · 设置窗口：同样「工作区水平居中、垂直偏上」——标准次级窗口行为。
//     注意**不用主窗口尺寸做基准**：设置窗口经 DPI 缩放后可能比主窗口还大
//     （776×599 > 900×560 的垂直方向），用主窗口尺寸会算出负偏移被钳到 0，
//     且主窗口被用户拖动后每帧位置都会变。工作区是稳定基准，定位一次即收敛。
//     主窗口仅用于多显示器时确定「取哪块屏的工作区」（MonitorFromWindow）。
//   · 多显示器：用 GetMonitorInfo(rcWork) 拿主窗口所在屏的工作区；主窗口
//     不可用则用主显示器。任务栏自动排除（rcWork 不含任务栏区域）。
//   · 尺寸变化/分辨率变化：只定位**一次**（首帧），用户拖动/系统重排后不覆盖。
//     设置窗口因 compose 首帧尺寸可能还是逻辑值（SDK 随后缩放为物理尺寸），
//     改为「连续两帧尺寸一致才定位」——避免按旧尺寸算偏移，又不会每帧重复移动。
//   · 兜底：窗口比目标工作区还大时钳制在 (工作区左上角)，避免跑出屏幕。
// ═══════════════════════════════════════════════════════════════════════════

// 取指定显示器的工作区（排除任务栏/Dock）。hwnd 为 nullptr 时取主显示器。
// 返回值：RECT 为工作区坐标；失败返回 false（调用方跳过定位）。
static bool getMonitorWorkArea(HWND hwnd, RECT& wa) {
    HMONITOR mon = hwnd ? ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
                        : ::MonitorFromPoint({0, 0}, MONITOR_DEFAULTTONEAREST);
    if (!mon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(mon, &mi)) return false;
    wa = mi.rcWork;
    return true;
}

// 把窗口定位到「工作区水平居中、垂直偏上 1/3」的位置（仅移动，不改尺寸）。
// hwnd 必须已创建（GetWindowRect 可用）。失败返回 false。
static bool centerWindowInWorkArea(HWND hwnd, float vBias = 0.33f) {
    if (!hwnd) return false;
    RECT wa{};
    if (!getMonitorWorkArea(hwnd, wa)) return false;
    RECT wr{};
    if (!::GetWindowRect(hwnd, &wr)) return false;
    const int winW = wr.right - wr.left;
    const int winH = wr.bottom - wr.top;
    const int areaW = wa.right - wa.left;
    const int areaH = wa.bottom - wa.top;
    // 兜底：窗口比工作区还大 → 钳制在左上角，避免跑出屏幕（多显示器小屏场景）。
    int x = wa.left + std::max(0, (areaW - winW) / 2);
    int y = wa.top  + std::max(0, int((areaH - winH) * vBias));
    if (winW > areaW) x = wa.left;
    if (winH > areaH) y = wa.top;
    return ::SetWindowPos(hwnd, nullptr, x, y, 0, 0,
                          SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
}

// 把 child 窗口定位到「工作区水平居中、垂直偏上」——标准次级窗口行为。
// 注意：不用 parent 尺寸做基准——设置窗口可能比主窗口还大（逻辑 760×560
// 经 DPI 缩放后 776×599 > 主窗口 900×560 的垂直方向），用 parent 尺寸会
// 算出负偏移被钳到 0，且主窗口被用户拖动后每帧位置都会变。工作区是稳定
// 基准，定位一次即收敛。parent 仅用于「多显示器时跟随主窗口所在屏」。
static bool centerChildInWorkArea(HWND child, HWND parent, float vBias = 0.33f) {
    if (!child) return false;
    // 多显示器：取 parent 所在屏的工作区；parent 不可用则用主屏。
    HMONITOR mon = (parent && ::IsWindow(parent))
                     ? ::MonitorFromWindow(parent, MONITOR_DEFAULTTONEAREST)
                     : ::MonitorFromPoint({0, 0}, MONITOR_DEFAULTTONEAREST);
    RECT wa{};
    if (mon) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (::GetMonitorInfoW(mon, &mi)) wa = mi.rcWork;
    }
    if (wa.right <= wa.left || wa.bottom <= wa.top) {
        if (!getMonitorWorkArea(nullptr, wa)) return false;
    }
    RECT cr{};
    if (!::GetWindowRect(child, &cr)) return false;
    const int winW = cr.right - cr.left;
    const int winH = cr.bottom - cr.top;
    const int areaW = wa.right - wa.left;
    const int areaH = wa.bottom - wa.top;
    int x = wa.left + std::max(0, (areaW - winW) / 2);
    int y = wa.top  + std::max(0, int((areaH - winH) * vBias));
    if (winW > areaW) x = wa.left;
    if (winH > areaH) y = wa.top;
    return ::SetWindowPos(child, nullptr, x, y, 0, 0,
                          SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
}

// 首帧定位标记（进程级 atomic）。compose 每帧都会跑，只在第一次拿到 HWND
// 时定位一次；之后用户拖动/系统重排都不再覆盖（尊重用户意图，OS 原生行为）。
static std::atomic<bool> g_mainWindowPlaced{false};

// 判断窗口是否「可见且有有效尺寸」。僵死判定用：窗口虽存活但既不可见
// 又是 0 尺寸，说明它已无法承载任何交互，必须允许重开覆盖。
static bool windowHasVisibleArea(HWND hwnd) {
    if (!hwnd) return false;
    if (::IsWindowVisible(hwnd) == FALSE) return false;
    RECT r{};
    if (::GetWindowRect(hwnd, &r) == FALSE) return false;
    return (r.right - r.left) > 0 && (r.bottom - r.top) > 0;
}

// ── 托盘重启/退出请求消费（C 桥接，定义在 app/tray.cpp）──
// 托盘采用「符号遮蔽」方案：app/tray.cpp 导出与 eui_neo.lib 同名的 eui_tray_*，
// 顶替 SDK 内置托盘实现（中文菜单「显示/重启/退出」）。托盘初始化由 SDK 主循环
// 在 cfg.tray(true) 时自行调用 eui_tray_init，**应用层不再手动 init/shutdown**。
// 「显示」恢复也走 SDK 闭环：tray.cpp 置位 show 标志 → SDK 主循环消费并
// restoreWindowFromTray（glfwRestoreWindow/glfwShowWindow/glfwFocusWindow）。
// 这里只声明重启/退出两个应用层自定义通道（SDK 无重启消费点；Exit 走正常关窗
// 路径会跳过保存配置/关引擎/释放互斥体三步收尾，故退出也走自定义通道）。
extern "C" int eui_tray_consume_restart_requested(void);
extern "C" int eui_tray_consume_exit_requested(void);

// ── 色板转换：应用自有 app::ThemeColor → SDK core::Color ──
// 两者同为 0..1 浮点 RGBA、内存布局一致，但属不同类型，需逐分量转换
// （core::Color 无接受 app::ThemeColor 的转换运算符，不能直接赋值）。
static core::Color toSdkColor(const app::ThemeColor& c) {
    return core::Color{c.r, c.g, c.b, c.a};
}

// ── 色板转换：应用自有 app::UiPalette → SDK ThemeColorTokens ──
// UiPalette 与 ThemeColorTokens 的颜色字段一一对应，逐字段转换；
// metrics 尺寸 token 用 SDK 默认值（主题只改颜色，不改布局尺寸）。
// 返回静态对象（compose 单线程渲染，无并发访问）。
static const components::theme::ThemeColorTokens&
tokensFromPalette(const app::UiPalette& p) {
    static components::theme::ThemeColorTokens tok;
    tok.background = toSdkColor(p.background);
    tok.primary = toSdkColor(p.primary);
    tok.surface = toSdkColor(p.surface);
    tok.surfaceHover = toSdkColor(p.surfaceHover);
    tok.surfaceActive = toSdkColor(p.surfaceActive);
    tok.text = toSdkColor(p.text);
    tok.border = toSdkColor(p.border);
    tok.dark = p.dark;
    return tok;
}

// ── 设置窗口（2026-12-10 原型：设置从主窗口内切页改为独立子窗口）──
// 设计要点（方案 C + 用户决策）：
//   · 单例：以「设置窗口句柄是否真实存在」为准防重复弹出（见 openSettingsWindow）；
//   · 非模态：modal(false)，用户可边改设置边看识别页；
//   · 关窗保存配置：设置页 onChange 本就走 saveConfig/requestConfigSave 落盘，
//     配置在改动当时即写入内存 + 排队落盘，点 X 关窗不丢配置（见 compose 内说明）；
//   · 子窗口点 X 直接销毁、不进托盘（SDK 对子窗口无托盘拦截，符合预期）。
//
// 2026-12-11 修复「第一次点设置不显示、关闭后第二次才显示」的竞态：
//   旧实现用 g_settingsOpen 标志做单例，且只在自绘关闭按钮 onClick 里复位。
//   但 PostMessage(WM_CLOSE) 是异步的——标志复位时窗口句柄还没被 SDK 销毁
//   （pruneClosedWindows 要等下一帧事件泵）。于是「标志已复位、窗口仍残留」
//   的窗口期内再点「设置」，openWindow 提交的新请求会撞上残留窗口，导致新窗口
//   内容/边框渲染异常（第一次点击框不显示）。
//   修复：彻底移除该标志，单例以窗口句柄实时探测为准（见 settingsWindowAlive
//   与 openSettingsWindow）。句柄由 Windows 在窗口销毁时即刻失效，探测天然与
//   SDK 生命周期同步，不存在「标志复位早于窗口销毁」的竞态窗口期。无论窗口
//   以何种方式关闭（自绘按钮 / Alt+F4 / 系统菜单），都能正确判定。
//
// 2026-12-11 二次加固（「程序出错后点设置不再弹出」修复）：
//   纯句柄探测仍有盲区——若程序出错导致主循环停止推进，关窗后的异步销毁
//   （pruneClosedWindows）永远执行不到，残留句柄让探测永久判定「存活」，
//   每次点击都静默跳过。现叠加「逻辑关闭标记」（点关闭按钮即刻置位，
//   compose 首帧复位）+「僵死壳判定」（存活但无可见区域视为死亡）两层
//   自愈，详见 g_settingsCloseRequested 与 settingsWindowAlive 注释。

// 设置窗口 compose：共享 g_appState，渲染设置页。签名与 DslWindowCompose 一致
// （std::function<void(Ui&, const Screen&)>），由 openWindow 在子窗口 UI 更新
// 阶段调用。screen 是该子窗口自己的逻辑尺寸，布局按新窗口宽度自适应。
//
// 2026-12-10 路 1：顶部加自绘标题栏（拖拽 + 关闭），并在首帧用 Win32 剥掉
// 原生标题栏样式（见文件头「无边框窗口支持」说明）。
static void settingsWindowCompose(eui::Ui& ui, const eui::Screen& screen) {
    AppState& st = g_appState;
    ensureConfigLoaded();   // 幂等：主窗口已加载则直接跳过

    RenderState rs = snapshotState(st);

    // ── 剥掉原生标题栏（无边框化）——每帧幂等，不用静态标记 ──
    // 子窗口由 SDK 创建时始终带原生标题栏（app_main.cpp 的 createManagedWindow
    // 不设 decorated，取默认 true），需在 compose 里拿到本窗口 HWND 后
    // SetWindowLongPtr 剥掉 WS_CAPTION 等样式。
    //
    // 2026-12-11 修复「关闭后重开又冒出系统标题栏」：
    //   旧实现在此放了 `static bool frameStripped`，首次剥样式成功即置真且
    //   **永不复位**。该静态量是进程级的，与窗口实例无关——用户点自绘关闭
    //   按钮关掉设置窗口后，下次点侧边栏「设置」会创建一个**全新的** GLFW
    //   窗口（带原生标题栏），而静态标记仍为 true → 剥样式分支被整个跳过 →
    //   系统「—□×」标题栏与 compose 自绘标题栏上下叠加显示。
    //   （SDK 无 per-window 的 decorated 开关，子窗口只能靠这条 Win32 路径。）
    //
    //   现改为每帧无条件探测：stripWindowFrame 内部先 GetWindowLongPtr 比对，
    //   样式已是目标值就直接返回 false，不做任何系统调用副作用。因此
    //   「已剥好」时每帧只是一次 GetWindowLongPtr + 一次位比较，开销可忽略，
    //   换来的是对任意窗口实例（首开/重开/未来多开）都成立。
    {
        HWND hwnd = findWindowByTitle(L"设置");
        if (hwnd && stripWindowFrame(hwnd)) {
            // 只在「本帧真的改了样式」时落日志：正常一次开窗口只会出现一条。
            // 重开窗口时这条会再次出现，正是「新窗口已重新剥样式」的验证信号。
            diag::log("settings window: native frame stripped (borderless)");
        }
        // ── 缩放支持（2026-12-11 方案 B）──
        // stripWindowFrame 剥掉了 WS_THICKFRAME（连同 WS_CAPTION），窗口无法
        // 缩放。这里在剥样式**之后**补回 WS_THICKFRAME + 挂载 WM_NCHITTEST
        // 子类化（幂等，见 enableBorderlessResize）。顺序不可颠倒：先剥样式
        // 再补回，避免 GLFW 重建样式时与补回的样式冲突。
        if (hwnd && enableBorderlessResize(hwnd)) {
            diag::log("settings window: resize enabled (WS_THICKFRAME restored + NCHITTEST)");
        }
        // ── 设置窗口定位（2026-12-11）──
        // 子窗口 SDK 无位置 API（见「窗口首开定位」段注释），默认落 (0,0)。
        // 把它定位到「工作区水平居中、垂直偏上」——标准次级窗口行为。
        //
        // 2026-12-11 修复「第二次打开跑到左上角」：
        //   旧实现用 static 的 lastW/lastH 做「连续两帧尺寸一致才定位」的
        //   稳定判定，且**关闭时不复位**。第二次打开新窗口时，compose 首帧
        //   GetWindowRect 返回逻辑尺寸（760×560），与残留的物理尺寸（776×599）
        //   不一致；若窗口此后尺寸一直稳定，就再也不会出现「两帧相同」，
        //   placed 永不置位 → 定位代码永不执行 → 窗口停在 (0,0)。
        //
        //   现改为**窗口句柄身份**判定：每帧检测设置窗口句柄，发现是「新句柄」
        //   （新开的窗口）即重置 placed 并立即定位（compose 首帧窗口已创建、
        //   尺寸有效，居中计算天然正确）。同一窗口生命周期内只定位一次，
        //   尊重用户拖动/系统重排。句柄变化即新窗口，天然覆盖「关→重开」场景。
        static HWND placedHwnd = nullptr;
        static bool placed = false;
        if (hwnd && hwnd != placedHwnd) {
            // 新窗口（句柄变化）→ 重置状态并立即定位
            placed = false;
            placedHwnd = hwnd;
        }
        if (hwnd && !placed) {
            if (centerChildInWorkArea(hwnd, findWindowByTitle(L"OCR QF"))) {
                placed = true;
                diag::log("settings window: placed in work area (center-top)");
            }
        }
    }

    // ── 首帧复位「逻辑关闭」标记（2026-12-11 加固）──
    // 窗口确认创建成功（compose 已被 SDK 调用）→ 复位标记，本窗口进入
    // 「可被单例探测认作存活」状态。复位放在 compose 而非 openWindow：
    // openWindow 只是把请求入队，真正创建要等主循环消费，此时若窗口创建
    // 失败（createManagedWindow 返回空），标记保持置位，下次点击仍可重开。
    g_settingsCloseRequested.store(false, std::memory_order_relaxed);
    diag::log("settings window: compose entered (window created & first frame)");

    // 主题/字号/样式与主窗口同一套（保证设置窗口与主界面视觉一致）。
    app::UiThemeName themeName = app::UiThemeName::Blue;
    if (!app::uiThemeNameFromStr(rs.cfg.ui_theme, themeName))
        themeName = app::UiThemeName::Blue;
    const app::UiTheme theme = app::resolveUiTheme(themeName);
    const components::theme::ThemeColorTokens& th = tokensFromPalette(theme.palette);
    const core::Color thAccent = toSdkColor(theme.accent);
    const core::Color thWarn = toSdkColor(theme.warn);
    const float fs = rs.cfg.font_size;
    widgets::Style style{th, thAccent, thWarn, fs};

    // ── 自绘标题栏常量 ──
    // 高度用文件级 kTitleBarH（与 WM_NCHITTEST 命中测试共用，单一来源）；
    // 按钮 32x28，关闭按钮 hover 红底。
    constexpr float kTitleBtnW = 32.0f;
    constexpr float kTitleBtnH = 28.0f;
    const float titleFont = widgets::scaledFont(fs, 13.0f);

    // ── 内容区几何（2026-12-11 桌面端改版）──
    // 设置页 = 左侧分类导航 + 右侧分组行式列表（renderSettingsPage 内部自绘）。
    // 导航宽按响应式断点推导（settingsNavWidth，与页面内部共用同一函数）；
    // 右侧 scrollView 只收 float，故内容区宽度在这里算好传给页面。
    // 兜底：totalW - navW 最小 240，防极窄窗口下内容区变负（旧版 UI 问题）。
    const float totalH = screen.height - kTitleBarH;
    const float navW = settingsNavWidth(screen.width);
    const float contentW = std::max(240.0f, screen.width - navW);

    auto root = ui.stack("settings.root")
                  .size(screen.width, screen.height)
                  .content([&] {
        // ── 整页背景 ──
        ui.rect("settings.bg")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .color(th.background).build();

        // ── 纵向：标题栏 + 内容区（导航 + 滚动列表）──
        ui.column("settings.col")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .gap(0.0f)
           .content([&] {
            // ══════ 自绘标题栏（拖拽区 + 关闭按钮）══════
            // 用 stack 叠层而非 row：拖拽区/标题文字/关闭按钮三者需要各自定位
            // （position 只在 stack 中覆盖自动对齐，row 里不可靠），且关闭按钮
            // 必须压在拖拽区之上才能接收点击。
            ui.stack("settings.titlebar")
               .width(core::SizeValue::fill()).height(kTitleBarH)
               .content([&] {
                // ① 标题栏底色：与侧边栏同款 surface，形成视觉分隔。
                ui.rect("settings.titlebar.bg")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(th.surface).build();

                // ② 拖拽区：占满整栏宽，onPress 触发 Win32 标题栏拖拽。
                //    整栏宽即可——关闭按钮 zIndex 更高，点击命中按钮而非拖拽区。
                ui.rect("settings.titlebar.drag")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(components::theme::withOpacity(th.background, 0.0f))
                   .zIndex(1)
                   .onPress([](const eui::PointerEvent&, const eui::Rect&) {
                       HWND hwnd = findWindowByTitle(L"设置");
                       beginTitleBarDrag(hwnd);
                   }).build();

                // ③ 标题文字（靠左，zIndex 高于拖拽区保证可读，但不拦截点击：
                //    text 非 interactive，指针事件穿透到下层拖拽区）。
                ui.text("settings.titlebar.title")
                   .text("设置").fontSize(titleFont).fontWeight(600)
                   .color(th.text)
                   .zIndex(2)
                   .position(12.0f, (kTitleBarH - titleFont) * 0.5f)
                   .build();

                // ④ 关闭按钮（靠右，zIndex 最高）：Win32 PostMessage WM_CLOSE 关窗。
                //    注意：这里**不再**复位 g_settingsOpen——PostMessage 是异步的，
                //    此刻窗口句柄还没被 SDK 销毁，立即复位标志会造成「标志已清、
                //    窗口残留」的竞态窗口期（正是旧版重开不显示的根因）。标志复位
                //    统一交给主窗口 compose 的句柄探测（见 compose 内说明）。
                auto btnClose = components::button(ui, "settings.titlebar.close");
                btnClose.icon(0xF00D).text("")
                        .size(kTitleBtnW, kTitleBtnH)
                        .fontSize(widgets::scaledFont(fs, 13.0f)).theme(th, false);
                btnClose.onClick([]() {
                    // 先置「逻辑关闭」标记再发 WM_CLOSE：标记立即生效，
                    // 单例探测不再依赖物理销毁时机（见 g_settingsCloseRequested
                    // 注释）。即使 WM_CLOSE 因出错未能送达/销毁延迟，标记也已
                    // 让下次点击可以重开，杜绝「错误后设置窗口永不再弹」。
                    g_settingsCloseRequested.store(true, std::memory_order_relaxed);
                    HWND hwnd = findWindowByTitle(L"设置");
                    closeWindowByPostMessage(hwnd);
                    diag::log("settings window: closed via titlebar button");
                });
                btnClose.zIndex(3).position(screen.width - kTitleBtnW - 8.0f,
                                            (kTitleBarH - kTitleBtnH) * 0.5f)
                         .build();
            });

            // ══════ 内容区：左侧导航 + 右侧分组行式列表 ══════
            // 2026-12-11 桌面端改版：旧版是「纯卡片流 scrollView」，现改为
            // renderSettingsPage 内部自绘「侧栏导航（含底色）+ 内容滚动区」。
            // 导航宽与内容区宽按响应式断点在此算好（settingsNavWidth 与页面
            // 内部共用同一函数，杜绝两处脱节），页面内部只负责渲染。
            renderSettingsPage(ui, rs, st, style, screen.width, totalH, contentW);
        });
    });
    root.build();
}

// 探测设置窗口当前是否「真实存活且可用」：句柄存在且有效。
// 这是设置窗口单例的判据——取代旧的 g_settingsOpen 标志（标志会在
// PostMessage 异步关窗的窗口期内与 SDK 实际销毁状态脱节，引发重开竞态）。
//
// 2026-12-11 加固（「程序出错后点设置不再弹出」修复）：
//   纯句柄探测有个盲区——若窗口句柄因异常残留（出错导致主循环停止推进，
//   pruneClosedWindows 永远没机会销毁；或窗口被隐藏/尺寸归零成僵死壳），
//   IsWindow 仍为真 → 单例判定「存活」→ 每次点击都静默跳过，永不再弹。
//   现在叠加两层自愈判定，任一命中即视为「不可用」，放行重开：
//     ① 逻辑关闭标记已置位（用户点过关闭，无论物理销毁是否完成）；
//     ② 窗口存活但无可见区域（不可见或 0 尺寸 = 僵死壳，无法承载交互）。
//   两种情况都只放行重开 + 落日志，不越界裸 DestroyWindow（物理销毁交给
//   SDK 正常路径，避免 GLFW 内部状态与 SDK 生命周期脱节）。
static bool settingsWindowAlive() {
    // 2026-12-11 关键修复：findWindowByTitle 已改为「进程过滤」版（见函数定义），
    // 只匹配本进程窗口，不会再被系统「设置」应用（ApplicationFrameHost）干扰。
    HWND hwnd = findWindowByTitle(L"设置");
    // ① 逻辑关闭标记置位 → 一律视为不存活（关窗即刻生效，不等物理销毁）。
    //    标记已足够让单例放行重开；物理销毁交给 SDK 正常路径（pruneClosed
    //    检测到 shouldClose 后自行销毁），应用层不越界裸 DestroyWindow——
    //    那会让 GLFW 内部状态与 SDK 生命周期脱节。
    if (g_settingsCloseRequested.load(std::memory_order_relaxed)) {
        diag::log("settings window: close flag set, treat as not alive (self-heal)");
        return false;
    }
    if (!isWindowAlive(hwnd)) return false;   // 句柄不存在或已失效 → 可重开
    // ② 僵死壳判定：存活但无可见区域（隐藏/0 尺寸）→ 无法承载交互，
    //    视为不存活放行重开。残留句柄由 SDK 或新窗口创建后自然覆盖。
    if (!windowHasVisibleArea(hwnd)) {
        diag::log("settings window: alive but no visible area (zombie), treat as dead");
        return false;
    }
    return true;
}

// 弹出设置窗口（单例 + 非模态）。在侧边栏「设置」按钮 onClick 里调用。
// 注：DslWindowConfig / openWindow 均在 namespace app（eui/app.h、eui/dsl_app.h），
// 与 OCR_qf 自身的 app 命名空间同名——本文件就在 namespace app 内，直接限定名引用。
//
// 单例判据 = 窗口句柄实时探测 + 逻辑关闭标记（settingsWindowAlive）：
//   · 窗口存活且未标记逻辑关闭 → 直接返回，不叠加；
//   · 逻辑关闭标记已置位（关窗即刻生效，不等物理销毁）→ 放行重开；
//   · 句柄在但已标记关闭/僵死（关窗途中或异常残留）→ 放行重开，
//     新窗口创建后旧残留由 SDK pruneClosed 或标题匹配自然覆盖；
//   · 句柄不存在 → 放行创建。
// 标记复位时机 = 新窗口 compose 首帧（窗口确认创建成功后），复位早于任何
// 下一次点击，不存在「标志复位早于窗口销毁」的竞态窗口期。
static void openSettingsWindow() {
    diag::log("settings window: nav button clicked, probing singleton");
    if (settingsWindowAlive()) {         // 单例：窗口真实存活则不叠加
        diag::log("settings window: already alive, skip reopen");
        return;
    }
    // ── 2026-12-11 根因 4 加固（修订版）：放行重开前只回收「明确死亡」的残留 ──
    // 上一版无条件对残留句柄补发 WM_CLOSE，存在严重误伤：
    //   ① settingsWindowAlive() 返回 false 的常见情形是「逻辑关闭标记置位」
    //      ——它由 compose 首帧复位，而 compose 要到主循环消费开窗请求时才执行。
    //      此刻旧窗口可能完全健康，只是标记还没轮到复位；
    //   ② PostMessage(WM_CLOSE) 是异步的，新窗口创建前旧窗口已收到关闭消息，
    //      新旧窗口生命周期交叠（DslWindowManager::createPending 无去重），
    //      表现即「点设置后窗口闪一下/不显示」。
    // 现改为只在「窗口句柄存在但已不可见（僵死壳）」时才补发 WM_CLOSE；
    // 标记置位而窗口仍可见时一律不动它——新窗口创建后 SDK 的
    // pruneClosedWindows 会自然完成销毁。
    {
        HWND residual = findWindowByTitle(L"设置");
        if (isWindowAlive(residual) && !windowHasVisibleArea(residual)) {
            diag::log("settings window: zombie residual found, sending WM_CLOSE to recycle");
            closeWindowByPostMessage(residual);
        }
    }
    DslWindowConfig cfg;
    cfg.title("设置")
       .pageId("settings_window")
       .logicalWindowSize(760, 560)   // 逻辑单位，继承主应用 uiScale（字号缩放跟随）
       .modal(false);                 // 非模态：可边改设置边看识别页
    app::openWindow(cfg, settingsWindowCompose);
    app::requestUpdate();
    diag::log("settings window: open request submitted");
}

// 注：wideToUtf8（UTF-16 → UTF-8）复用 app/ui/ui_external_page.hpp 的声明
//（定义在 ui_external_page.cpp），避免与既有 app::wideToUtf8 重复定义（LNK2005）。

// ── 托盘开关：dslAppConfig() 在窗口/托盘初始化前被 SDK 读取（早于 compose 里的 loadConfig），
//    因此这里直接从 config.ini 读取 ui.tray_on_close，决定启动时是否启用系统托盘。
//    解析逻辑与 launcher 的 externalEnabled 共用 config/app_config.cpp 的
//    readIniBoolEarly（2026-12-08，P1-C2 抽取，消除两份手写 ini 解析）。
//    缺省/键缺失 → 默认开启（点「X」缩进托盘，托盘右键「退出」才退出）。
bool readTrayOnClose() {
    return ocr_qf::readIniBoolEarly(exeDir() + "config.ini", "ui.tray_on_close");
}

// ── HTTP 服务跟随 UI 同开同关（2026-12-10）──
// 两个钩子都挂在 dslAppConfig() 的 onStart / onShutdown 上。由于 onStart 早于
// compose 里的 loadConfig（state 尚未建立），两个钩子都**直接从 config.ini 读键**
//（readIniBoolEarly），不依赖 AppState，保持对称且无生命周期耦合。
//
// onStart：follow_ui 且 external_http（授权开关）都开 → 自动拉起服务。
// 走与 GUI「启动服务」按钮相同的三道防线：端口预检（isPortAvailable）、
// processRunning 去重（已在运行则跳过）、startHttpService 失败静默（diag::log，
// 不打扰用户——自动启动失败不该弹框）。no_window 决定是否隐藏控制台窗口。
//
// 可观测性：onStart 早于 compose 首帧的 loadConfig，此时 diag 开关尚未由
// loadConfig 启用（diag::setEnabled 在 ui_state.cpp 的 loadConfig 里调用）。
// 故本函数开头**主动按 diag.enabled 提前启用 diag**，否则跟随模式的诊断日志
// 全被 isDiagEnabled()=false 吞掉，用户开启 follow_ui 后启动失败将无从排查。
void autoStartHttpServiceIfFollowUi() {
    const std::string ini = exeDir() + "config.ini";
    // 提前启用 diag（readIniBoolEarly 缺失→true 的语义不适用于 diag，diag 默认关；
    // 这里用 readIniBoolEarlyDefault 精确按配置值启用，避免误开）。
    diag::setEnabled(ocr_qf::readIniBoolEarlyDefault(ini, "diag.enabled", false));
    // follow_ui 默认关闭：旧配置无此键，必须用 readIniBoolEarlyDefault（缺失→false），
    // 不能用 readIniBoolEarly（缺失→true，会把旧配置误判为开启跟随）。
    if (!ocr_qf::readIniBoolEarlyDefault(ini, "external.http.follow_ui", false)) return;
    // external.http.enabled 默认开启：用 readIniBoolEarly（缺失→true，兼容旧配置）。
    if (!ocr_qf::readIniBoolEarly(ini, "external.http.enabled")) return;     // 授权关闭
    // 端口/绑定地址：跟随模式下服务自己读 config.ini，这里只做预检。
    const bool noWin = ocr_qf::readIniBoolEarly(ini, "external.http.no_window");
    // 去重：服务已在运行则跳过（避免重复拉起 / 用户已手动启动）。
    if (processRunning(L"ocr_qf_http.exe")) {
        diag::log("follow_ui: ocr_qf_http.exe already running, skip auto-start");
        return;
    }
    std::wstring startErr;
    DWORD pid = 0;
    // 端口预检：读 external.http.port / bind 做占用探测，冲突则静默放弃。
    const std::string portStr = ocr_qf::readIniStringEarly(ini, "external.http.port", "8080");
    const std::string bindStr = ocr_qf::readIniStringEarly(ini, "external.http.bind", "127.0.0.1");
    const int port = atoi(portStr.c_str());
    if (!ocr_qf::validHttpPort(portStr) || !isPortAvailable(bindStr, port)) {
        diag::log("follow_ui: port " + portStr + " unavailable, skip auto-start");
        return;
    }
    if (startHttpService(exeDir(), noWin, startErr, pid)) {
        diag::log("follow_ui: auto-started ocr_qf_http.exe pid=" + std::to_string(pid));
    } else {
        diag::log("follow_ui: auto-start failed: " + wideToUtf8(startErr));
    }
}

// onShutdown：follow_ui 开 → 停止服务进程。手动启动的服务（非跟随）不停——
// 只有跟随模式才承诺「UI 关闭即服务关闭」。findProcessIdByName 未找到则跳过。
void autoStopHttpServiceIfFollowUi() {
    const std::string ini = exeDir() + "config.ini";
    // follow_ui 默认关闭，用 readIniBoolEarlyDefault（缺失→false）。
    if (!ocr_qf::readIniBoolEarlyDefault(ini, "external.http.follow_ui", false)) return;
    const DWORD pid = findProcessIdByName(L"ocr_qf_http.exe");
    if (pid == 0) {
        diag::log("follow_ui: no ocr_qf_http.exe running on shutdown");
        return;
    }
    if (stopHttpService(pid)) {
        diag::log("follow_ui: stopped ocr_qf_http.exe pid=" + std::to_string(pid));
    } else {
        diag::log("follow_ui: failed to stop ocr_qf_http.exe pid=" + std::to_string(pid));
    }
}

// ── 单实例：已迁移到 app/instance_control.hpp/.cpp（2026-12-09）──
// 原实现（互斥体 + EnumWindows 激活）混在本文件里，且只做了「互斥体存在
// → 激活旧窗口 → 退出」一层判定，导致重启交接的新进程被误判自杀。
// 现由 instance_control 的三层判定接管：
//   ① 重启交信号事件置位 → 接管互斥体继续启动；
//   ② 枚举到活窗口 → 激活它并退出本进程；
//   ③ 互斥体残影 → 接管继续启动。
// 本文件只保留调用点（见 dslAppConfig）。

// ── 自测：复现「真实 App（GLFW 主窗口活跃）+ 独立线程覆盖窗」的截图路径 ──
// 由环境变量 OCRQF_SELFTEST=1 触发（App 首次 compose 时启动）。
// 与 capture_test 的差异：主线程正在跑 GLFW 消息泵，覆盖窗在独立线程创建。
// 用 PostMessage 注入单击（沙箱安全，不移动真实鼠标），验证活跃 GLFW 环境是否破坏覆盖窗。
void runSelfTest() {
    static bool done = false;
    if (done) return;
    done = true;
    // P2-1：getenv 触发 C4996，改用 _dupenv_s
    char* stBuf = nullptr;
    size_t stLen = 0;
    const bool hasSelfTest = (_dupenv_s(&stBuf, &stLen, "OCRQF_SELFTEST") == 0 && stBuf);
    if (stBuf) free(stBuf);
    if (!hasSelfTest) return;

    diag::log("SELFTEST: start (main thread tid=" + std::to_string((int)GetCurrentThreadId()) + ", GLFW window active)");

    std::thread([mainTid = GetCurrentThreadId()] {
        diag::log("SELFTEST: worker thread tid=" + std::to_string((int)GetCurrentThreadId()) + " (main=" + std::to_string((int)mainTid) + ")");

        // 注入线程：等覆盖窗出现，再 PostMessage 模拟单击（中心点）。
        std::thread injector([] {
            HWND target = nullptr;
            for (int i = 0; i < 400; ++i) {
                target = FindWindow(nullptr, "截图选择");
                if (target) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            if (!target) { diag::log("SELFTEST: overlay NOT found (timeout)"); return; }
            // HWND 是指针（64 位下 8 字节），转 int 会截断（C4311/C4302）。
            // 日志用途：转 uintptr_t 再 to_string，无截断且 /W4 干净。
            diag::log("SELFTEST: overlay found hwnd=" +
                      std::to_string(reinterpret_cast<uintptr_t>(target)));
            Sleep(400);
            int x = GetSystemMetrics(SM_CXSCREEN) / 2;
            int y = GetSystemMetrics(SM_CYSCREEN) / 2;
            PostMessage(target, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
            Sleep(50);
            PostMessage(target, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
            diag::log("SELFTEST: posted LBUTTONDOWN/UP at (" + std::to_string(x) + "," + std::to_string(y) + ")");
        });

        auto shot = ocr_qf::captureScreenRegion();
        diag::log("SELFTEST: captureScreenRegion returned size=" + std::to_string(shot.size()));
        if (!shot.empty()) {
            diag::log("SELFTEST: PASS - 覆盖窗在活跃 GLFW 环境下正常完成选择");
        } else {
            diag::log("SELFTEST: FAIL - 覆盖窗在活跃 GLFW 环境下未能完成选择（复现真实失败）");
        }
        injector.join();
        // 自测结束：关闭 App，使进程退出（便于无头运行读取日志）。
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        diag::log("SELFTEST: calling app::shutdown() to exit");
        app::shutdown();
    }).detach();
}

const DslAppConfig& dslAppConfig() {
    // 单实例：若已有活实例在运行，激活其窗口并退出本进程（不启动第二个窗口）。
    // 判定细节（含重启交接的竞态处理）见 app/instance_control.cpp。
    // 注意：重启交接的新进程会在此走「接管」分支返回 false，正常继续启动。
    if (ensureSingleInstance()) {
        ExitProcess(0);
    }

    static DslAppConfig cfg;
    cfg.title("OCR QF");
    // ── 无边框（2026-12-10 路 1）──
    // 关掉系统标题栏，改由 compose 里的自绘标题栏提供拖拽/最小化/关闭。
    // 注意 decorated 是 app 级全局，子窗口（设置窗口）不受此影响——它由
    // settingsWindowCompose 首帧用 Win32 SetWindowLongPtr 单独剥样式。
    cfg.decorated(false);
    // 布局优化：窗口高度由 640 降至 560。
    // 原 640 时卡片内容只占约 560，底部出现大片留白、视觉重心偏下。
    // 缩到 560 让内容区填满窗口，整体重心上移并居中偏上。
    cfg.windowSize(900, 560);
    // 最小客户区尺寸（2026-12-08，P1-L1）：防止窗口被拖到极小后布局崩坏——
    // 侧边栏 64（窄屏）+ 主区 MAIN_PAD 10 + 内容限宽推导下，窗口过窄时
    // 卡片 inW 可能变负、磁贴变负、导航按钮宽度变负。520×380 是能容纳
    // 窄屏侧边栏（64）+ 卡片内容（含 16px 内缩）的最小合理值；
    // 低于此值用户会看到不可用界面，故直接限制。
    cfg.minWindowSize(520, 380);
    cfg.centerWindow();
    // 字体：默认文本字体用微软雅黑（SDK assets 可放 ttc 集合字体），图标用
    // Font Awesome；原「优设标题黑」艺术字体观感突兀，弃用（保留在 assets 供回退）。
    cfg.fonts("assets/msyh.ttc", "assets/Font Awesome 7 Free-Solid-900.otf");
    // ── 系统托盘（关闭时最小化到托盘）──
    // SDK 在此处（窗口/托盘初始化前）读取 trayEnabled()，决定是否创建托盘并
    // 启用「点窗口 X → 缩进托盘」拦截 + 托盘右键「退出」才真正退出。
    // 由 config.ini 的 ui.tray_on_close 控制；关闭则点 X 直接退出（无托盘）。
    // 托盘图标复用窗口图标 assets/icon.png（trayIconPath 空时 SDK 回退到 iconPath）。
    // 符号遮蔽：cfg.tray(true) 让 SDK 主循环调 eui_tray_init——该符号被
    // app/tray.cpp 顶替为中文托盘实现，全进程仅注册一个托盘图标（单图标方案）。
    if (readTrayOnClose()) {
        cfg.tray(true).trayTitle("OCR QF");
    }
    // ── HTTP 服务跟随 UI 同开同关（2026-12-10）──
    // onStart：主窗口初始化后、首次 compose 前调用一次（UI 线程）。此时 state
    // 尚未建立，autoStartHttpServiceIfFollowUi 直接从 config.ini 读键。
    // onShutdown：UI/渲染线程退出回调（主窗口 GPU 设备销毁前）。同样直接读键。
    // 两个钩子都只在 follow_ui 开启时才实际拉起/停止服务，否则为空操作。
    cfg.onStart([] { autoStartHttpServiceIfFollowUi(); });
    cfg.onShutdown([] { autoStopHttpServiceIfFollowUi(); });
    return cfg;
}

void compose(eui::Ui& ui, const eui::Screen& screen) {
    // ── 应用级 AppState 单点（2026-12-10 设置窗口原型，方案 C）──
    // 不再用 ui.state<AppState>("app_state")（那是主窗口 StateStore 的托管成员，
    // 子窗口拿不到）。主窗口与设置窗口 compose 共享同一 g_appState：配置零同步、
    // 写回调捕获的指针进程级稳定（无悬垂）。详见 ui_state.hpp 的 g_appState 注释。
    AppState& st = g_appState;

    // ── 主窗口首帧定位 + 缩放支持（2026-12-11）──
    // SDK 的 GLFW 版 createWindow 忽略 x/y（见「窗口首开定位」段注释），
    // cfg.centerWindow() 实际不生效 → 窗口默认落 (0,0) 屏幕左上角。
    // 这里在 compose 首帧（窗口已创建、GetWindowRect 可用）用 Win32 把它
    // 定位到工作区居中偏上；只定位一次，之后尊重用户拖动/系统重排。
    //
    // 缩放支持（方案 B）：decorated(false) 后窗口无 WS_THICKFRAME 无法缩放，
    // 每帧探测补回样式 + 挂载 WM_NCHITTEST 子类化（幂等，见 enableBorderlessResize）。
    // 定位与缩放解耦：定位只跑一次（g_mainWindowPlaced），缩放探测每帧跑但
    // 幂等（已挂载后只是一次遍历 + 一次位比较，开销可忽略）。
    if (HWND hwnd = findWindowByTitle(L"OCR QF")) {
        if (!g_mainWindowPlaced.load(std::memory_order_relaxed)) {
            if (centerWindowInWorkArea(hwnd)) {
                g_mainWindowPlaced.store(true, std::memory_order_relaxed);
                diag::log("main window: placed in work area (center-top)");
            }
        }
        if (enableBorderlessResize(hwnd)) {
            diag::log("main window: resize enabled (WS_THICKFRAME restored + NCHITTEST)");
        }
    }

    // 配置初始化（幂等）：主窗口/设置窗口谁先 compose 谁加载，后到的直接跳过。
    // 刷新线程与自测钩子只在「本窗口首次真正执行初始化」时跑一次。
    const bool firstInit = !g_configLoaded;
    ensureConfigLoaded();
    if (firstInit) {
        startRefreshThread();
        // P2-1：getenv 触发 C4996，改用 _dupenv_s
        char* stBuf = nullptr;
        size_t stLen = 0;
        const bool hasSelfTest = (_dupenv_s(&stBuf, &stLen, "OCRQF_SELFTEST") == 0 && stBuf);
        if (stBuf) free(stBuf);
        if (hasSelfTest) runSelfTest();  // 自测：复现真实 App 环境下的截图路径
    }

    // ── 设置窗口关窗落盘（2026-12-10 原型）──
    // 用户决策「点 X 关设置窗口时配置要存」。该需求已被现有落盘机制覆盖：
    //   · 设置页每个控件的 onChange 都当场落盘——离散开关/下拉走 saveConfig
    //     （立即写盘），滑块/连续输入走 requestConfigSave（防抖 worker 300ms
    //     静默期后写盘，见 config/app_config.cpp）；
    //   · 因此「点 X 关窗」时，磁盘上的 config.ini 已是最新值，无需额外动作。
    // 唯一的边缘场景：滑块拖到一半立刻点 X，防抖 worker 可能还在 300ms 静默期。
    // 但防抖 worker 是进程级常驻线程，静默期一到必落盘（最后一次请求必落盘是
    // 其语义保证），关窗不会丢失它。故此处不需要每帧 flush 兜底。
    //
    // 设置窗口单例不再依赖任何应用层标志（2026-12-11）：openSettingsWindow
    // 每次用 FindWindowW + IsWindow 实时探测窗口句柄（见 settingsWindowAlive），
    // 句柄即唯一真相源，无需跨帧复位，也就没有「标志与窗口销毁脱节」的竞态。

    // ── 托盘「重启 / 退出」请求消费（UI 线程）──
    // 托盘菜单点「重启」/「退出」→ tray.cpp 置位 atomic 标志 → 本处消费。
    // restartApp：保存配置、关引擎、启新进程、ExitProcess 结束本进程；
    // exitApp：保存配置、关引擎、释放互斥体、ExitProcess。
    // 两者调用后本进程都即将退出，故此处不再继续渲染。消费即复位，只触发一次。
    if (eui_tray_consume_restart_requested()) {
        restartApp(st);
        return;   // restartApp 已 ExitProcess，本帧不再渲染
    }
    if (eui_tray_consume_exit_requested()) {
        exitApp(st);
        return;   // exitApp 已 ExitProcess，本帧不再渲染
    }

    // ── 渲染快照：worker 会并发写 status/文本/块/耗时/可信度等，这里一次性锁内读入局部，
    //    后续渲染全程从 rs 读，避免渲染中途读到「半写」的字符串（数据竞争）。──
    RenderState rs = snapshotState(st);

    // ── 主题：按配置（ui.theme）解析语义化主题（app/ui/ui_theme.*）──
    // 颜色全部来自主题 token（背景/表面/文字/边框/强调/警示），
    // 切换主题只改颜色，不触碰布局与交互（见 ui_theme.hpp 设计原则）。
    app::UiThemeName themeName = app::UiThemeName::Blue;
    if (!app::uiThemeNameFromStr(rs.cfg.ui_theme, themeName))
        themeName = app::UiThemeName::Blue;   // 非法值回落默认蓝色
    const app::UiTheme theme = app::resolveUiTheme(themeName);
    // 把应用自有色板（app::UiPalette，0..1 浮点 RGBA）逐字段转成 SDK 的
    // ThemeColorTokens（同布局，可隐式转换）；metrics 尺寸 token 用 SDK 默认值。
    // accent/warn 为 app::ThemeColor，转成 SDK core::Color 后绑定（同布局逐分量转换）。
    const components::theme::ThemeColorTokens& th = tokensFromPalette(theme.palette);
    const core::Color thAccent = toSdkColor(theme.accent);
    const core::Color thWarn = toSdkColor(theme.warn);

    // ── 全局基准字号：所有文本按 13.0 为基准等比缩放 ──
    const float fs = rs.cfg.font_size;          // 用户可调基准字号

    // 页面渲染上下文：主题 token + 强调色 + 警示色 + 基准字号 + 真实 AppState（写回用）
    widgets::Style style{th, thAccent, thWarn, fs};

    // ── 布局常量：左侧导航栏 + 右侧卡片化内容区（窄屏自适应）──
    // 窄屏（窗口宽 < 860px，如移动端/小窗）：侧边栏收窄、主区限宽居中，
    // 避免内容被拉得过宽或侧边栏挤占过多空间；宽屏保持原布局。
    const bool narrow = screen.width < 860.0f;
    const float SB_W = narrow ? 64.0f : 168.0f;   // 侧边栏宽度（窄屏收窄为图标栏）
    const float SB_PAD = narrow ? 8.0f : 12.0f;   // 侧边栏内边距
    const float MAIN_PAD = narrow ? 10.0f : 16.0f; // 主区外边距（窄屏再收紧）
    const float mainW = std::max(320.0f, screen.width - SB_W);
    // 主区内容宽度：随窗口增长（2026-12-10 用户反馈「拉长窗口出现大量空白」）。
    // 旧实现固定限宽 820，窗口拉宽后滚动区宽度不增长，右侧出现大片空白。
    // 现在滚动区 = 主区可用宽（mainW - 2*MAIN_PAD），内容随窗口自适应填充；
    // 窄屏（mainW-2*MAIN_PAD < 320）时保底 320 与 mainW 的推导口径一致，
    // 避免极窄窗口下内容宽变负（minWindowSize 520 已挡住大部分场景，此处兜底）。
    const float scrollW = std::max(320.0f, mainW - 2.0f * MAIN_PAD);
    // ── 滚动区高度：按状态行实际高度反推，不再用硬编码 58 ──
    // 旧实现 `screen.height - 2*MAIN_PAD - 58` 的 58 是按默认字号 13 的状态行
    // 估的常量。状态行在 column 里按内容测量，字号 40 时实测高度约 48px，
    // 子项总高超出可用高度后 measureColumnContent 走 overflow 分支，把状态行
    // 排到滚动区之下 → 被挤出窗口底部、只剩半截（2026-12-09 用户报告的根因）。
    // 改为按标题/状态行的真实字号算高度，字号变大时滚动区自动收窄，
    // 状态行始终贴底完整显示（见 app/ui/status_layout.hpp 文件头说明）。
    const float titleFont = widgets::scaledFont(fs, 18.0f);
    const float statusFont = app::status_layout::statusFontSize(fs);
    // ── 自绘标题栏（2026-12-10 路 1：无边框）──
    // 高度用文件级 kTitleBarH（与 WM_NCHITTEST 命中测试共用，单一来源）；
    // 滚动区/侧边栏高度都要扣除它。
    constexpr float kTitleBtnW = 32.0f;
    constexpr float kTitleBtnH = 28.0f;
    const float titleBarFont = widgets::scaledFont(fs, 13.0f);
    const float scrollH = app::status_layout::scrollHeightFor(
        screen.height - kTitleBarH, MAIN_PAD, titleFont, statusFont, 10.0f);

    auto root = ui.stack("root")
                  .size(screen.width, screen.height)
                  .content([&] {
        // ── 整页背景 ──
        ui.rect("root.bg")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .color(th.background).build();

        // ── 纵向：自绘标题栏 + 横向双栏 ──
        ui.column("root.col")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .gap(0.0f)
           .content([&] {
            // ══════ 自绘标题栏（拖拽区 + 品牌 + 最小化 + 关闭）══════
            // stack 叠层：拖拽区铺满、品牌靠左、按钮靠右，zIndex 分层保证
            // 按钮可点、拖拽区兜住空白。关闭按钮 = 隐藏到托盘（用户决策）。
            ui.stack("titlebar")
               .width(core::SizeValue::fill()).height(kTitleBarH)
               .content([&] {
                ui.rect("titlebar.bg")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(th.surface).build();

                // 拖拽区：整栏宽，onPress → Win32 标题栏拖拽。
                ui.rect("titlebar.drag")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(components::theme::withOpacity(th.background, 0.0f))
                   .zIndex(1)
                   .onPress([](const eui::PointerEvent&, const eui::Rect&) {
                       HWND hwnd = findWindowByTitle(L"OCR QF");
                       beginTitleBarDrag(hwnd);
                   }).build();

                // 品牌区（靠左）：图标 + 标题，zIndex 高于拖拽区保证可读。
                ui.row("titlebar.brand").gap(8.0f).alignItems(core::Align::CENTER)
                   .zIndex(2).position(12.0f, (kTitleBarH - titleBarFont) * 0.5f)
                   .content([&] {
                    ui.text("titlebar.brand.icon")
                       .icon(0xF002).fontSize(widgets::scaledFont(fs, 15.0f)).color(thAccent).build();
                    ui.text("titlebar.brand.title")
                       .text("OCR QF").fontSize(titleBarFont).fontWeight(700)
                       .color(th.text).build();
                });

                // 按钮区（靠右）：最小化 + 关闭。zIndex 最高，压住拖拽区。
                // 最小化：ShowWindow(SW_MINIMIZE)。
                auto btnMin = components::button(ui, "titlebar.min");
                btnMin.icon(0xF068).text("")
                      .size(kTitleBtnW, kTitleBtnH)
                      .fontSize(widgets::scaledFont(fs, 12.0f)).theme(th, false);
                btnMin.onClick([]() {
                    minimizeWindow(findWindowByTitle(L"OCR QF"));
                });
                btnMin.zIndex(3).position(screen.width - 2.0f * kTitleBtnW - 12.0f,
                                          (kTitleBarH - kTitleBtnH) * 0.5f)
                         .build();

                // 关闭：隐藏到托盘（用户决策）。tray_on_close 关闭时退回
                // PostMessage WM_CLOSE 走正常退出路径（无托盘可藏）。
                // 符号遮蔽方案下 SDK close 回调会拦截 WM_CLOSE（trayAvailable
                // 时置 hideToTrayRequested），故统一走 PostMessage WM_CLOSE：
                // 有托盘时 SDK 自动隐藏到托盘，无托盘时正常退出。
                auto btnClose = components::button(ui, "titlebar.close");
                btnClose.icon(0xF00D).text("")
                        .size(kTitleBtnW, kTitleBtnH)
                        .fontSize(widgets::scaledFont(fs, 12.0f)).theme(th, false);
                btnClose.onClick([]() {
                    HWND hwnd = findWindowByTitle(L"OCR QF");
                    closeWindowByPostMessage(hwnd);
                });
                btnClose.zIndex(3).position(screen.width - kTitleBtnW - 8.0f,
                                            (kTitleBarH - kTitleBtnH) * 0.5f)
                         .build();
            });

            // ── 横向双栏：左导航 + 右内容 ──
            ui.row("root.row")
               .size(core::SizeValue::fill(), core::SizeValue::fill())
               .gap(0.0f)
               .content([&] {
            // ══════ 左侧导航栏 ══════
            ui.stack("sidebar")
               .width(SB_W).height(core::SizeValue::fill())
               .content([&] {
                // 侧边栏去掉边框：surface 与 background 已有明度差，
                // 边框在浅色主题下形成生硬分界线（用户反馈「左右拥挤」的来源之一）。
                ui.rect("sidebar.bg")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(th.surface).build();

                ui.column("sidebar.col")
                   .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                   .padding(SB_PAD).gap(10.0f).alignItems(core::Align::CENTER)
                   .content([&] {
                    // ── 品牌区 ──
                    ui.row("sidebar.brand").gap(8.0f).alignItems(core::Align::CENTER)
                       .content([&] {
                        ui.text("sidebar.brand.icon")
                           .icon(0xF002).fontSize(widgets::scaledFont(fs, 18.0f)).color(thAccent).build();
                        // 窄屏（图标栏）隐藏品牌标题与副标题，只留图标
                        if (!narrow) {
                            ui.text("sidebar.brand.title")
                               .text("OCR QF").fontSize(widgets::scaledFont(fs, 17.0f)).fontWeight(700)
                               .color(th.text).build();
                        }
                    });
                    if (!narrow) {
                        ui.text("sidebar.sub")
                           .text("识别 · 翻译工作台").fontSize(widgets::scaledFont(fs, 11.0f))
                           .color(components::theme::withOpacity(th.text, 0.55f)).build();
                    }

                    // ── 导航项：识别 / 设置 / 外部入口 ──
                    auto navRec = components::button(ui, "nav_rec");
                    navRec.icon(0xF002).text("识别")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(widgets::scaledFont(fs, 14.0f)).theme(th, rs.currentTab == 0);
                    navRec.onClick([&st]() {
                        st.currentTab = 0;
                        app::requestUpdate();
                    });
                    navRec.build();

                    auto navSet = components::button(ui, "nav_set");
                    navSet.icon(0xF013).text("设置")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(widgets::scaledFont(fs, 14.0f)).theme(th, false);
                    // 2026-12-10：设置改为独立子窗口（不再主窗口内切页）。
                    // 按钮不再高亮（设置窗口有自己的标题栏，无需侧边栏选中态）。
                    navSet.onClick([]() {
                        openSettingsWindow();
                    });
                    navSet.build();

                    auto navExt = components::button(ui, "nav_ext");
                    navExt.icon(0xF0C1).text("外部入口")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(widgets::scaledFont(fs, 14.0f)).theme(th, rs.currentTab == 2);
                    navExt.onClick([&st]() {
                        st.currentTab = 2;
                        app::requestUpdate();
                    });
                    navExt.build();

                    // ── 底部版本水印：fill 占满剩余空间把水印推到底部，
                    //    填充侧边栏下方留白，避免导航栏下半截空旷 ──
                    // 版本号取 ocr_qf::kAppVersion（app_config.hpp 单一来源，
                    // 2026-12-08 P2）：不再手写 "v1.0.3"，发版只改常量。
                    ui.stack("sidebar.foot")
                       .width(core::SizeValue::fill())
                       .height(core::SizeValue::fill())
                       .content([&] {
                        ui.text("sidebar.foot.ver")
                           .text(ocr_qf::kAppVersion)
                           .fontSize(widgets::scaledFont(fs, 10.0f))
                           .color(components::theme::withOpacity(th.text, 0.38f))
                           .horizontalAlign(core::HorizontalAlign::Center)
                           .verticalAlign(core::VerticalAlign::Bottom)
                           .width(core::SizeValue::fill())
                           .height(core::SizeValue::fill())
                           .build();
                    });
                });
            });

            // ══════ 右侧内容区 ══════
            // alignItems(CENTER)：scrollW 限宽 760 后，超宽屏下标题/滚动区/
            // 状态行整体居中，避免内容贴左、右侧大片留白。
            ui.column("main")
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .padding(MAIN_PAD).gap(10.0f).alignItems(core::Align::CENTER)
               .content([&] {
                // 2026-12-11：设置页已改独立窗口，主窗口标题只剩识别/外部入口。
                const char* pageTitle = rs.currentTab == 0 ? "识别工作台" : "外部入口";
                // 主标题降调（18px/600）：原 20px/700 加粗配合艺术字体观感过重，
                // 收敛后与卡片标题形成一致的层级节奏。
                ui.text("main.title")
                   .text(pageTitle).fontSize(titleFont).fontWeight(600)
                   .color(th.text).build();

                auto scroll = components::scrollView(ui, "main_scroll");
                scroll.size(scrollW, scrollH).gap(14.0f).theme(th)
                    .content([&](eui::Ui& ui2, float contentW, float) {
                    // 卡片内可用宽度：与 addCard 的 padding 共用 widgets::kCardInset
                    // 单一来源（ui_widgets.hpp），二者永不脱节——旧代码两处各自写死
                    // 数值（padding 12 / inW 扣 20），导致内容比卡片宽、贴边溢出。
                    const float inW = contentW - 2.0f * widgets::kCardInset;

                    // ── 页面分派：识别 / 外部入口 ──
                    // 2026-12-11：设置页已改为独立子窗口（openSettingsWindow），
                    // 主窗口 currentTab 只会是 0（识别）或 2（外部入口），
                    // 旧的 currentTab==1「设置」分支成为死代码，一并移除
                    // （侧边栏「设置」按钮 onClick 直接 openSettingsWindow，
                    // 不再切 currentTab）。
                    if (rs.currentTab == 0) {
                        renderRecognizePage(ui2, rs, st, style, inW);
                    } else {
                        renderExternalPage(ui2, rs, st, style, inW);
                    }
                });
                scroll.build();

                // ── 状态行（忙碌反馈，2026-12-08；布局预算修正，2026-12-09）──
                // 忙碌时：前置 FA spinner 图标（0xF110）+ 强调色，配合 doWork 的
                // "处理中..." 文案给出明确进度提示；空闲时恢复中性灰纯文本。
                // 注意：SDK TextBuilder 的 icon(codepoint) 会整体替换 text 且
                // 切换字体为 "Icon"，icon(0) 不是安全空值——故忙/闲分开构建，
                // 两种形态共用同一元素 ID "status_line"（retained-mode 按 ID 识别）。
                //
                // ── 状态行显示 bug 的正确修法（2026-12-09，用户报告）──
                // 症状：字号调大后状态栏文字显示不全、模糊。
                // 根因：滚动区高度用硬编码 `- 58` 扣状态栏空间，而状态行在 column
                //   里按内容测量，字号 40 时行高约 48px 远超预算 → 子项总高溢出，
                //   measureColumnContent 把状态行排到滚动区之下、挤出窗口底部。
                // 修法（字体跟着变化 + 变大的时候往上移）：
                //   1. 字号跟随全局 ui.font_size（statusFontSize 只做下限保护），
                //      不再钳死在 16px——状态行本就该跟着一起变大；
                //   2. 滚动区高度按状态行实际高度反推（scrollHeightFor，见上方
                //      scrollH 计算处），字号变大时滚动区收窄，状态行贴底不被挤；
                //   3. 状态行给固定高度 statusBoxHeight + 显式 lineHeight + 垂直
                //      居中：字号 40 时文本宽约 1600px 远超窗口，SDK 的行数裁剪
                //      （runtime_render.h:1043 floor(frame.height / 行高)）会算出
                //      0 行导致整段不画；固定高度使行数恒为 1，配合按宽截断保证
                //      单行完整呈现。
                // 可用宽度 = 主区内容宽（scrollW 同口径）- 少量内边距；忙碌形态
                // 前置 spinner 图标占约 1.2 倍字号宽，截断预算相应扣除。
                const float statusAvailW = std::max(120.0f, scrollW - 24.0f);
                const float statusBoxH = app::status_layout::statusBoxHeight(statusFont);
                if (rs.busy) {
                    // spinner 图标（Icon 字体）按 1.2 * 字号宽估算，从文本预算扣除。
                    const float iconW = 1.2f * statusFont + 6.0f;
                    const std::string shown = app::status_layout::truncateToWidth(
                        rs.status, statusAvailW - iconW, statusFont);
                    ui.text("status_line")
                       .text(shown)
                       .icon(0xF110)
                       .fontSize(statusFont)
                       .lineHeight(app::status_layout::statusLineHeight(statusFont))
                       .width(statusAvailW)
                       .height(statusBoxH)
                       .color(thAccent)
                       .overflow(core::overflow::Ellipsis)
                       .verticalAlign(core::VerticalAlign::Center)
                       .build();
                } else {
                    const std::string shown = app::status_layout::truncateToWidth(
                        rs.status, statusAvailW, statusFont);
                    ui.text("status_line")
                       .text(shown)
                       .fontSize(statusFont)
                       .lineHeight(app::status_layout::statusLineHeight(statusFont))
                       .width(statusAvailW)
                       .height(statusBoxH)
                       .color(components::theme::withOpacity(th.text, 0.85f))
                       .overflow(core::overflow::Ellipsis)
                       .verticalAlign(core::VerticalAlign::Center)
                       .build();
                }
            });
            });   // root.row（横向双栏）
        });       // root.col（标题栏 + 双栏）
    });
    root.build();
}

} // namespace app