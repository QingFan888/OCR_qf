// ── 自写 Win32 系统托盘（NOTIFYICON）────────────────────────────────────────
// 目的：SDK 内置托盘的菜单文本（"Show"/"Exit"）与双击行为都硬编码在预编译库
//   eui_neo.lib 里，无法直接修改。调用链为：
//     app_main.cpp（由 eui_neo_configure_app 注入、编译进本目标）
//       → core::platform::initializeTray / pollTray / consumeTrayShowRequested /
//          consumeTrayExitRequested / shutdownTray     （定义在 eui_neo.lib 的 platform.obj）
//       → eui_tray_init / eui_tray_poll / eui_tray_consume_show_requested /
//          eui_tray_consume_exit_requested / eui_tray_shutdown   （C 桥接，定义在 eui_neo.lib 的 tray 对象，
//            菜单文本 "Show"/"Exit" 与窗口过程都在此对象）
//   C++ wrapper（platform.obj）是 app_main 需要的其它平台函数的同一对象，无法 shadow。
//   因此这里 shadow 的是**最底层的 C 桥接 eui_tray_***：app_main.cpp 与 C++ wrapper
//   的逻辑完全不动，只是它们最终调到的托盘实现换成我们自己的。
//
// 相比 SDK 内置托盘，这里提供：
//   1. 右键菜单中文「显示 / 退出」。
//   2. 左键单击托盘图标（WM_LBUTTONUP）→ 恢复窗口（双击同样触发）。
//   3. 图标复用窗口图标 assets/icon.png（相对路径按 exe 目录解析），tooltip 固定为 "OCR QF"。
//
// 关键：Shell_NotifyIcon 只有在 uFlags 带 NIF_MESSAGE 并给出 uCallbackMessage 时，
// 才会把图标鼠标事件（WM_LBUTTONUP / WM_LBUTTONDBLCLK / WM_RBUTTONUP）以回调消息
// 投递到 hWnd。不设置 NIF_MESSAGE 时鼠标事件不会到达窗口过程 —— 这就是右键/双击
// 全部失效的原因。这里改用规范的 NIF_MESSAGE 回调模式。

// windows.h 提前完整包含（SDK 头以 WIN32_LEAN_AND_MEAN 引入，但本文件自包含 Win32 符号）。
#include <windows.h>
#include <shellapi.h>
#include <gdiplus.h>
#include <string>
#include <atomic>

namespace {

constexpr wchar_t kWindowClass[] = L"EUI_OCRQF_TrayWnd";
constexpr int IDC_TRAY_SHOW = 1;
constexpr int IDC_TRAY_RESTART = 3;   // 菜单 ID：重启（2 留给历史 Exit，不再使用）
constexpr int IDC_TRAY_EXIT = 2;
constexpr UINT kTrayId = 1;
// 托盘鼠标事件回调消息（NIF_MESSAGE 模式）。
constexpr UINT kTrayCallback = WM_APP + 1;
constexpr wchar_t kTooltip[] = L"OCR QF";

struct TrayState {
    bool active = false;
    HWND hwnd = nullptr;      // 隐藏消息窗口，接收托盘鼠标事件
    HICON icon = nullptr;
    HMENU menu = nullptr;
    bool showRequested = false;
    bool exitRequested = false;
};

TrayState g_tray;

// ── 重启请求标志 ──
// SDK 主循环（app_runner，预编译在 eui_neo.lib）只消费 Show/Exit 两个托盘标志，
// 没有「重启」消费点。故重启请求走独立 atomic 标志：托盘窗口过程置位，
// 应用层（compose，UI 线程）通过 eui_tray_consume_restart_requested() 消费
// 并调用 restartApp()。atomic 保证跨线程（托盘消息窗口线程 → UI 线程）安全。
std::atomic<bool> g_restartRequested{false};

// ── 工具：UTF-8 → UTF-16。
// SDK 以 WIN32_LEAN_AND_MEAN 模式引入 windows.h，MultiByteToWideCharW 在此环境下
// 不可直接引用。iconPath 与 tooltip 均为 ASCII，逐字节提升为宽字符即可（ASCII 安全）。
std::wstring toWide(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

// ── 工具：图标路径解析。相对路径拼到 exe 目录；空串回退 assets/icon.png ──
std::wstring resolveIconPathW(const std::string& path) {
    std::string p = path;
    if (p.empty()) p = "assets/icon.png";
    const bool isAbsolute = (p.find(':') != std::string::npos) ||
        (p.front() == '/') || (p.front() == '\\');
    if (isAbsolute) {
        return toWide(p);
    }
    wchar_t exePath[4096];
    GetModuleFileNameW(nullptr, exePath, 4096);
    std::wstring dir(exePath);
    const auto slash = dir.find_last_of(L'\\');
    if (slash != std::wstring::npos) dir = dir.substr(0, slash);
    return dir + L"\\" + toWide(p);
}

HICON LoadTrayIcon(const std::string& path) {
    const std::wstring wpath = resolveIconPathW(path);
    // 尝试加载 .ico 格式（IMAGE_ICON 原生支持）
    HICON icon = reinterpret_cast<HICON>(
        LoadImageW(nullptr, wpath.c_str(), IMAGE_ICON, 0, 0,
                   LR_LOADFROMFILE | LR_DEFAULTSIZE));
    if (!icon) {
        // .ico 加载失败，尝试用 GDI+ 加载 PNG 并转 HICON
        // GDI+ 原生支持 PNG，且能正确处理 alpha 通道
        Gdiplus::GdiplusStartupInput gdiplusStartupInput;
        ULONG_PTR gdiplusToken;
        Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusStartupInput, nullptr);
        
        Gdiplus::Bitmap* bmp = Gdiplus::Bitmap::FromFile(wpath.c_str());
        if (bmp != nullptr) {
            // 获取位图尺寸
            INT width = bmp->GetWidth();
            INT height = bmp->GetHeight();
            
            // 创建 32 位 DIB（带 alpha）
            HDC hdcScreen = GetDC(nullptr);
            HDC hdcMem = CreateCompatibleDC(hdcScreen);
            BITMAPV5HEADER bi{};
            bi.bV5Size = sizeof(bi);
            bi.bV5Width = width;
            bi.bV5Height = -height;  //  top-down
            bi.bV5Planes = 1;
            bi.bV5BitCount = 32;
            bi.bV5Compression = BI_BITFIELDS;
            bi.bV5RedMask = 0x00FF0000;
            bi.bV5GreenMask = 0x0000FF00;
            bi.bV5BlueMask = 0x000000FF;
            bi.bV5AlphaMask = 0xFF000000;
            
            void* bits = nullptr;
            HBITMAP hbmColor = CreateDIBSection(hdcScreen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (hbmColor) {
                HGDIOBJ hbmOld = SelectObject(hdcMem, hbmColor);
                // 用 GDI+ 绘制到位图
                Gdiplus::Graphics graphics(hdcMem);
                graphics.DrawImage(bmp, 0, 0, width, height);
                SelectObject(hdcMem, hbmOld);
                
                // 创建掩码（全白 = 完全可见）
                HBITMAP hbmMask = CreateBitmap(width, height, 1, 1, nullptr);
                HDC hdcMask = CreateCompatibleDC(hdcScreen);
                HGDIOBJ hbmMaskOld = SelectObject(hdcMask, hbmMask);
                PatBlt(hdcMask, 0, 0, width, height, WHITENESS);
                SelectObject(hdcMask, hbmMaskOld);
                DeleteDC(hdcMask);
                
                // 创建图标
                ICONINFO ii{};
                ii.fIcon = TRUE;
                ii.hbmColor = hbmColor;
                ii.hbmMask = hbmMask;
                icon = CreateIconIndirect(&ii);
                // CreateIconIndirect 拥有 hbmColor 和 hbmMask，不要手动删除
            }
            DeleteDC(hdcMem);
            ReleaseDC(nullptr, hdcScreen);
            delete bmp;
        }
        Gdiplus::GdiplusShutdown(gdiplusToken);
    }
    if (!icon) {
        // 回退到系统默认图标，保证托盘始终可见。
        // IDI_APPLICATION 本质是 MAKEINTRESOURCE(0x7F00)（LPSTR），与 LoadIconW 的
        // LPCWSTR 不匹配；改用 MAKEINTRESOURCEW 生成宽字符整型资源。
        icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(0x7F00));
    }
    return icon;
}

LRESULT TrayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // NIF_MESSAGE 模式：Shell 把托盘图标鼠标事件以 kTrayCallback 消息投递过来，
    // 事件类型在 lParam 里（WM_LBUTTONUP / WM_LBUTTONDBLCLK / WM_RBUTTONUP）。
    if (msg == kTrayCallback) {
        switch (lParam) {
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONUP:
            // 需求 2：单击（含双击）托盘图标直接恢复窗口
            g_tray.showRequested = true;
            return 0;
        case WM_RBUTTONUP: {
            // 需求 1：右键弹出中文菜单「显示 / 退出」
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            const int item = TrackPopupMenu(g_tray.menu, TPM_RIGHTALIGN | TPM_RETURNCMD,
                                             pt.x, pt.y, 0, hwnd, nullptr);
            switch (item) {
            case IDC_TRAY_SHOW: g_tray.showRequested = true; break;
            case IDC_TRAY_RESTART: g_restartRequested.store(true); break;
            case IDC_TRAY_EXIT: g_tray.exitRequested = true; break;
            default: break;
            }
            return 0;
        }
        default:
            return 0;
        }
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

// ── C 桥接层（extern "C"），shadow 掉 eui_neo.lib 里的 eui_tray_* ──
extern "C" {

int eui_tray_init(const char* icon_path) {
    if (g_tray.active) {
        return 1;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TrayWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc)) {
        return 0;
    }
    g_tray.hwnd = CreateWindowExW(0, kWindowClass, L"", WS_POPUP, 0, 0, 0, 0,
                                  nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_tray.hwnd) {
        return 0;
    }

    g_tray.icon = LoadTrayIcon(icon_path ? icon_path : "");
    g_tray.menu = CreatePopupMenu();
    // 菜单顺序：显示 → 重启 → 退出（用户要求）。
    AppendMenuW(g_tray.menu, MF_STRING, IDC_TRAY_SHOW, L"显示");
    AppendMenuW(g_tray.menu, MF_STRING, IDC_TRAY_RESTART, L"重启");
    AppendMenuW(g_tray.menu, MF_STRING, IDC_TRAY_EXIT, L"退出");

    NOTIFYICONDATAW nii{};
    nii.cbSize = sizeof(nii);
    nii.hWnd = g_tray.hwnd;
    nii.uID = kTrayId;
    // NIF_MESSAGE + uCallbackMessage：让 Shell 把图标鼠标事件以回调消息投递到
    // hWnd（托盘鼠标事件只有这样才能到达窗口过程）。
    nii.uFlags = NIF_TIP | NIF_ICON | NIF_MESSAGE;
    nii.uCallbackMessage = kTrayCallback;
    nii.hIcon = g_tray.icon;
    // szTip 是 WIN128（128 个 wchar_t，含结尾 NUL），故最大可写 127 字符。
    // 用 wcsncpy_s 取代 wcsncpy：后者在 MSVC /W4 下触发 C4996（视为不安全）。
    // _countof 让长度跟随结构体定义，避免 128/127 两处硬编码失配。
    wcsncpy_s(nii.szTip, _countof(nii.szTip), kTooltip, _TRUNCATE);

    g_tray.active = Shell_NotifyIconW(NIM_ADD, &nii);
    return g_tray.active ? 1 : 0;
}

int eui_tray_is_initialized(void) {
    return g_tray.active ? 1 : 0;
}

void eui_tray_poll(int blocking) {
    // 标志位由窗口过程在 GLFW 的 PeekMessage 中设置，主线程同步读取，无竞态。
    // 非阻塞：drain 掉积压消息，让窗口过程先执行。
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE) != 0) {
        if (m.message == WM_QUIT) {
            break;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    // blocking 参数保留以匹配签名；主循环已自带事件等待，这里不额外阻塞。
    (void)blocking;
}

int eui_tray_consume_show_requested(void) {
    if (g_tray.showRequested) {
        g_tray.showRequested = false;
        return 1;
    }
    return 0;
}

int eui_tray_consume_exit_requested(void) {
    if (g_tray.exitRequested) {
        g_tray.exitRequested = false;
        return 1;
    }
    return 0;
}

// ── 重启请求消费（自定义扩展，非 SDK 桥接）──
// 托盘菜单点「重启」时置位 g_restartRequested；应用层在 compose（UI 线程）
// 轮询本函数，命中则调 restartApp()。消费即复位，保证只触发一次。
int eui_tray_consume_restart_requested(void) {
    bool expected = true;
    if (g_restartRequested.compare_exchange_strong(expected, false)) {
        return 1;
    }
    return 0;
}

// 只读窥探（不复位）：供刷新线程判断是否需要 requestUpdate 驱动一帧，
// 让 compose（UI 线程）去消费真正的重启请求。窥探与消费分离，避免
// 刷新线程误吞标志导致 compose 永远看不到。
int eui_tray_peek_restart_requested(void) {
    return g_restartRequested.load() ? 1 : 0;
}

void eui_tray_shutdown(void) {
    if (!g_tray.active) {
        return;
    }
    NOTIFYICONDATAW nii{};
    nii.cbSize = sizeof(nii);
    nii.hWnd = g_tray.hwnd;
    nii.uID = kTrayId;
    Shell_NotifyIconW(NIM_DELETE, &nii);

    if (g_tray.menu) {
        DestroyMenu(g_tray.menu);
        g_tray.menu = nullptr;
    }
    if (g_tray.icon) {
        DestroyIcon(g_tray.icon);
        g_tray.icon = nullptr;
    }
    if (g_tray.hwnd) {
        DestroyWindow(g_tray.hwnd);
        g_tray.hwnd = nullptr;
    }
    g_tray.active = false;
}

} // extern "C"
