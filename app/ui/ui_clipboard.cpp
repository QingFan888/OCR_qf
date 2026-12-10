// ─────────────────────────────────────────────────────────────────────────────
// ui_clipboard.cpp — 剪贴板辅助 + 识别成功提示弹窗 + 界面刷新线程。
// 声明见 ui_flow.hpp。2026-12-09 从 ui_flow.cpp 拆出（R 大文件治理）：
// 原 ui_flow.cpp 744 行混杂剪贴板/弹窗/刷新/识别流程/重启，按职责拆为
// ui_clipboard.cpp（本文件）/ ui_flow_work.cpp（doWork）/ ui_flow.cpp（runFlow + restartApp）。
// 逻辑零改动，仅按行原样迁移。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_names.hpp"
#include "eui/app.h"          // app::requestUpdate
#include "app/diag_log.hpp"

#include <chrono>
#include <cstring>
#include <thread>

namespace app {

// ── 托盘重启/退出请求桥接（C，定义在 app/tray.cpp）──
// peek：刷新线程只读窥探，决定是否 requestUpdate 驱动一帧；
// consume：compose（UI 线程）消费并复位（在 main.cpp 调用，此处仅声明 peek）。
extern "C" int eui_tray_peek_restart_requested(void);
extern "C" int eui_tray_peek_exit_requested(void);

std::vector<unsigned char> clipBmp() {
    if (!IsClipboardFormatAvailable(CF_DIB)) return {};
    if (!OpenClipboard(nullptr)) return {};

    HANDLE h = GetClipboardData(CF_DIB);
    if (!h) { CloseClipboard(); return {}; }

    const unsigned char* p = static_cast<const unsigned char*>(GlobalLock(h));
    if (!p) { CloseClipboard(); return {}; }
    const size_t n = GlobalSize(h);

    std::vector<unsigned char> bmp;
    bmp.reserve(n + 14);
    const unsigned int total = static_cast<unsigned int>(n + 14);
    bmp.push_back('B'); bmp.push_back('M');
    bmp.push_back(static_cast<unsigned char>(total));
    bmp.push_back(static_cast<unsigned char>(total >> 8));
    bmp.push_back(static_cast<unsigned char>(total >> 16));
    bmp.push_back(static_cast<unsigned char>(total >> 24));
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);
    bmp.push_back(14); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);
    bmp.insert(bmp.end(), p, p + n);

    GlobalUnlock(h);
    CloseClipboard();
    return bmp;
}

std::string clipText() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};
    if (!OpenClipboard(nullptr)) return {};

    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (!h) { CloseClipboard(); return {}; }

    const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
    if (!p) { CloseClipboard(); return {}; }
    const size_t capacity = GlobalSize(h) / sizeof(wchar_t);
    std::wstring w(p, capacity);
    GlobalUnlock(h);
    CloseClipboard();

    // CF_UNICODETEXT 以 NUL 结尾，转换时不能把 NUL 也送进翻译接口。
    const size_t nul = w.find(L'\0');
    if (nul != std::wstring::npos) w.resize(nul);

    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                        &utf8[0], n, nullptr, nullptr);
    return utf8;
}

void setClipboardText(const std::string& utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                nullptr, 0);
    if (n <= 0) return;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        &w[0], n);

    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (mem) {
        wchar_t* dst = static_cast<wchar_t*>(GlobalLock(mem));
        if (dst) {
            std::memcpy(dst, w.c_str(), w.size() * sizeof(wchar_t));
            dst[w.size()] = L'\0';
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        }
    }
    CloseClipboard();
}

// ── 识别成功提示弹窗（Win32 独立窗口）──
// 300×64 像素，屏幕底部居中。两行文字：
//   第一行："已复制到剪贴板 HH:MM:SS"（字号 = fontSizeLine1）
//   第二行：识别文本（字号 = fontSizeLine2，超出窗口宽度时省略号截断）
// 交互约束：文字不可选中（Win32 窗口天然无文本选择）；双击 → 打开主窗口。
// 渐隐：显示 durationSec 秒后，最后 500ms 线性渐隐至透明，销毁窗口。
// 本函数在独立线程内创建窗口并跑专属消息循环（模态阻塞），不阻塞 GLFW 主线程。
// colors：弹窗配色（背景/边框/两行文字），由调用方从当前主题导出
//（resolveUiTheme(cfg.ui_theme).toast），保证提示框适配所有主题。
void showToast(const std::string& text, float durationSec,
               float fontSizeLine1, float fontSizeLine2,
               const ToastColors& colors) {
    if (durationSec <= 0.0f || text.empty()) return;

    const int TW = 300;
    // 弹窗高度随两行字号自适应，避免字号调大后被固定 64px 高度截断。
    // 默认 11/12px 时 TH≈63，与原先 64px 观感基本一致。
    const int line1Px = static_cast<int>(fontSizeLine1);
    const int line2Px = static_cast<int>(fontSizeLine2);
    const int line1H = line1Px + 16;              // 第一行行高（含上下留白）
    const int line2H = line2Px + 16;              // 第二行行高（含上下留白）
    const int TH = line1H + line2H + 8;           // 上下各 4px 外边距
    const int screenW = GetSystemMetrics(SM_CXSCREEN);
    const int screenH = GetSystemMetrics(SM_CYSCREEN);
    const int x = (screenW - TW) / 2;
    const int y = screenH - TH - 60;  // 距屏幕底部 60px，位置上移，避免贴底

    // ── 注册窗口类（仅一次）──
    static bool s_clsRegistered = false;
    if (!s_clsRegistered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
            switch (m) {
                case WM_SETCURSOR:
                    // 悬停时强制系统默认箭头，杜绝 busy/wait 光标（WS_EX_NOACTIVATE 工具窗口
                    // 在默认 DefWindowProc 下偶尔继承调用方的忙碌光标）。
                    SetCursor(LoadCursor(nullptr, IDC_ARROW));
                    return TRUE;
                case WM_LBUTTONDBLCLK: {
                    // 双击弹窗 → 打开并置顶主窗口（软件主页面）
                    HWND main = FindWindowW(nullptr, L"OCR QF");
                    if (main) { ShowWindow(main, SW_SHOW); SetForegroundWindow(main); }
                } break;
                case WM_DESTROY:
                    PostQuitMessage(0);
                    break;
                default:
                    return DefWindowProcW(h, m, w, l);
            }
            return 0;
        };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW); // 显式箭头，避免继承忙碌光标
        wc.lpszClassName = L"OCrqfToast";
        wc.hbrBackground = nullptr;
        LONG r = RegisterClassW(&wc);
        // 首次注册成功（r!=0）；若已存在（ERROR_CLASS_EXISTS）也视为可用。
        if (r == 0) return;
        s_clsRegistered = true;
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
        L"OCrqfToast", L"", WS_POPUP,
        x, y, TW, TH, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return;

    // ── 准备 32-bit BGRA DIB（在兼容 DC 上绘制）──
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = TW;
    bmi.bmiHeader.biHeight = TH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screenDC = GetDC(nullptr);
    HDC hdc = CreateCompatibleDC(screenDC);
    HBITMAP bmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) { ReleaseDC(nullptr, screenDC); DeleteDC(hdc); DestroyWindow(hwnd); return; }
    HBITMAP oldBmp = (HBITMAP)SelectObject(hdc, bmp);

    // 背景与边框：取主题导出的 ToastColors（随界面主题适配，不再硬编码）。
    // 背景 FillRect 取 RECT* 参数；边框用 FrameRect 沿窗口内缘描 1px。
    RECT full = {0, 0, TW, TH};
    HBRUSH bgBrush = CreateSolidBrush(RGB(colors.bgR, colors.bgG, colors.bgB));
    FillRect(hdc, &full, bgBrush);
    DeleteObject(bgBrush);
    HBRUSH borderBrush = CreateSolidBrush(RGB(colors.borderR, colors.borderG, colors.borderB));
    RECT borderRect = {0, 0, TW, TH};
    FrameRect(hdc, &borderRect, borderBrush);
    DeleteObject(borderBrush);

    // 关键修复：DrawTextW 默认以 OPAQUE 背景模式、白色背景色绘制，
    // 会先用纯白填满文字矩形——白字画在白底上就成了"看不清的白色实心块"。
    // 设为 TRANSPARENT 后文字直接叠在深色背景上，字形清晰可见。
    SetBkMode(hdc, TRANSPARENT);

    // 第一行字体（用户可配置字号）
    HFONT font1 = CreateFontW(line1Px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    // 第二行字体（用户可配置字号）
    HFONT font2 = CreateFontW(line2Px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");

    // 第一行：已复制到剪贴板 + 当前时间
    // 用 UTF-8→UTF-16 转换构造中文字符串，避免宽字面量转义出错。
    SYSTEMTIME stm;
    GetLocalTime(&stm);
    wchar_t timeBuf[32];
    swprintf(timeBuf, 32, L"%02d:%02d:%02d", stm.wHour, stm.wMinute, stm.wSecond);
    const char* copyLabel = "\xE5\xB7\xB2\xE5\xA4\x8D\xE5\x88\xB6\xE5\x88\xB0\xE5\x89\xAA\xE8\xB4\xB4\xE6\x9D\xBF ";
    int cwLen = MultiByteToWideChar(CP_UTF8, 0, copyLabel, static_cast<int>(strlen(copyLabel)), nullptr, 0);
    std::wstring copyLabelW(static_cast<size_t>(cwLen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, copyLabel, static_cast<int>(strlen(copyLabel)), &copyLabelW[0], cwLen);
    std::wstring line1 = copyLabelW + timeBuf;

    // 第二行：识别文本（UTF-8 → UTF-16，超出宽度时省略号截断）
    int wlen = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring line2(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &line2[0], wlen);

    // 绘制第一行（颜色取主题 ToastColors.line1）
    SetTextColor(hdc, RGB(colors.line1R, colors.line1G, colors.line1B));
    SelectObject(hdc, font1);
    RECT r1 = {8, 4, TW - 8, 4 + line1H};
    DrawTextW(hdc, line1.c_str(), -1, &r1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // 绘制第二行（颜色取主题 ToastColors.line2；超出窗口宽度时省略号截断）
    SetTextColor(hdc, RGB(colors.line2R, colors.line2G, colors.line2B));
    SelectObject(hdc, font2);
    std::wstring line2c = line2;
    SIZE sz{};
    const int maxW = TW - 16;
    if (!line2c.empty()) {
        GetTextExtentPoint32W(hdc, line2c.c_str(), static_cast<int>(line2c.size()), &sz);
        while (!line2c.empty() && sz.cx > maxW - 20) {
            line2c.pop_back();
            GetTextExtentPoint32W(hdc, line2c.c_str(), static_cast<int>(line2c.size()), &sz);
        }
        line2c += L"\x2026";
    }
    RECT r2 = {8, 4 + line1H, TW - 8, TH - 4};
    DrawTextW(hdc, line2c.c_str(), -1, &r2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    DeleteObject(font1);
    DeleteObject(font2);

    // ── 用 UpdateLayeredWindow（新版 9 参，HDC-based）设置窗口内容 ──
    // AlphaFormat=0：整窗统一用 SourceConstantAlpha 控制透明度（渐隐用），
    // 不受像素级 alpha 影响（FillRect 未写 alpha 通道）。
    POINT ptDst = {x, y};
    POINT ptSrc = {0, 0};
    SIZE size = {TW, TH};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = 0;

    UpdateLayeredWindow(hwnd, screenDC, &ptDst, &size, hdc, &ptSrc, 0, &bf, 0);
    ShowWindow(hwnd, SW_SHOW);
    {
        char durBuf[32];
        std::snprintf(durBuf, sizeof(durBuf), "%.1f", durationSec);
        diag::log("toast: shown, text len=" + std::to_string(text.size()) + ", dur=" + durBuf + "s, fs1=" + std::to_string(fontSizeLine1) + ", fs2=" + std::to_string(fontSizeLine2));
    }

    // ── 消息循环 + 渐隐定时器 ──
    // 显示 durationSec 秒（可含 0.5 秒粒度），最后 500ms 线性渐隐至透明后销毁窗口。
    const int totalMs = static_cast<int>(durationSec * 1000.0f);
    const int fadeMs = 500;
    const int tick = 100;
    int elapsed = 0;
    SetTimer(hwnd, 1, tick, nullptr);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_TIMER) {
            elapsed += tick;
            if (elapsed >= totalMs) {
                KillTimer(hwnd, 1);
                DestroyWindow(hwnd);
                diag::log("toast: done");
                break;
            }
            int alpha = 255;
            if (elapsed >= totalMs - fadeMs) {
                int fadeElapsed = elapsed - (totalMs - fadeMs);
                alpha = 255 - (255 * fadeElapsed) / fadeMs;
                if (alpha < 0) alpha = 0;
            }
            bf.SourceConstantAlpha = static_cast<BYTE>(alpha);
            UpdateLayeredWindow(hwnd, screenDC, &ptDst, &size, hdc, &ptSrc, 0, &bf, 0);
        } else {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }

    // ── 清理 ──
    SelectObject(hdc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(hdc);
    ReleaseDC(nullptr, screenDC);
}

void startRefreshThread() {
    if (g_refreshStarted) return;
    g_refreshStarted = true;
    std::thread([] {
        // ── 内存优化（2026-12-10）：busy 期间刷新降频 100ms → 500ms ──
        // 动机：每次 requestUpdate 都触发完整 compose（重建整棵元素树，
        // 设置页约 50 个控件），OCR 一跑数百毫秒到数秒，100ms 节奏下
        // busy 期间产生 10Hz 的元素树重建 churn——这是长时间使用后
        // 内存持续增长的主要来源之一（元素/回调/字形缓存反复创建销毁）。
        // 忙碌反馈（spinner + 「处理中...」状态行）500ms 刷新一次观感上
        // 完全够用；doWork 结束时 finish() 会再 requestUpdate 一次，
        // 结果上屏不受降频影响。
        // 托盘轮询同节奏：托盘点击后最迟 500ms 被消费，无感。
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            // 忙碌时持续驱动界面刷新；同时轮询托盘「重启 / 退出」请求——
            // 托盘点击不伴随 busy，若不主动 requestUpdate，compose 不会重跑，
            // 标志将无人消费。命中即驱动一帧，由 compose（UI 线程）消费。
            if (g_busy.load(std::memory_order_relaxed) ||
                eui_tray_peek_restart_requested() ||
                eui_tray_peek_exit_requested()) {
                app::requestUpdate();
            }
        }
    }).detach();
}

} // namespace app
