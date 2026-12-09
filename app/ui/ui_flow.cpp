// ─────────────────────────────────────────────────────────────────────────────
// ui_flow.cpp — 输入源流程实现：runFlow / doWork / 剪贴板 / 提示弹窗 / 刷新线程。
// 声明见 ui_flow.hpp。从原 app/main.cpp 拆出（2026-12-07 重构），逻辑零改动。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_names.hpp"
#include "eui/app.h"          // app::requestUpdate / app::shutdown
#include "core/text_fix.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "app/screen_capture.hpp"
#include "app/diag_log.hpp"
#include "app/instance_control.hpp"   // launchRestartSuccessor（重启交接，2026-12-09）

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace app {

// ── 托盘重启请求桥接（C，定义在 app/tray.cpp）──
// peek：刷新线程只读窥探，决定是否 requestUpdate 驱动一帧；
// consume：compose（UI 线程）消费并复位（在 main.cpp 调用，此处仅声明 peek）。
extern "C" int eui_tray_peek_restart_requested(void);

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
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            // 忙碌时持续驱动界面刷新；同时轮询托盘「重启」请求——
            // 托盘点击不伴随 busy，若不主动 requestUpdate，compose 不会重跑，
            // 重启标志将无人消费。命中即驱动一帧，由 compose（UI 线程）消费。
            if (g_busy.load(std::memory_order_relaxed) ||
                eui_tray_peek_restart_requested()) {
                app::requestUpdate();
            }
        }
    }).detach();
}

// doWork 在后台线程执行 OCR/翻译。
// 截图（模态覆盖窗口）已在 UI 主线程完成，结果通过 shot 传入，避免跨线程创建 Win32 窗口。
// 跨线程安全：cfg/inputSource 在开头一次性快照；结果累积到局部变量，仅在 finish()
// 里加锁一次性提交到 AppState，绝不把锁跨 OCR/翻译等耗时调用持有。
void doWork(AppState& st, std::vector<unsigned char> shot) {
    // ── 开头快照：读取 cfg / inputSource（worker 与主线程可能并发编辑 cfg）──
    ocr_qf::AppConfig cfg;
    int inputSource = 0;
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        cfg = st.cfg;
        inputSource = st.inputSource;
    }

    // ── 结果累积到局部，finish() 里一次性锁内提交 ──
    std::string status = "处理中...";
    std::string originalText;
    std::string translatedText;
    std::vector<ocr_qf::OcrBlock> blocks;
    double engineStartMs = 0.0;
    double ocrMs = 0.0;
    double engineStopMs = 0.0;
    double translateMs = 0.0;
    double totalMs = 0.0;
    double confidence = 0.0;
    bool hasConfidence = false;
    bool lowConfidence = false;
    bool lOneSuspect = false;
    std::vector<ocr_qf::SegmentedText::Seg> segs;
    bool translationOk = false;

    // 把「忙碌标志复位 + 刷新界面」收口，避免任何提前返回把按钮永久锁死。
    auto finish = [&]() {
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.busy = false;
            st.status = status;
            st.originalText = std::move(originalText);
            st.translatedText = std::move(translatedText);
            st.blocks = std::move(blocks);
            st.engineStartMs = engineStartMs;
            st.ocrMs = ocrMs;
            st.engineStopMs = engineStopMs;
            st.translateMs = translateMs;
            st.totalMs = totalMs;
            st.confidence = confidence;
            st.hasConfidence = hasConfidence;
            st.lowConfidence = lowConfidence;
            st.lOneSuspect = lOneSuspect;
            st.segs = std::move(segs);
            st.translationOk = translationOk;
        }
        g_busy.store(false, std::memory_order_relaxed);
        app::requestUpdate();
        diag::log("doWork finish: status=\"" + status + "\" originalText len=" + std::to_string(originalText.size()));
    };

    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        st.busy = true;
    }
    app::requestUpdate();

    try {
        std::vector<unsigned char> img;
        std::string txt;

        diag::log("doWork start, inputSource=" + std::to_string(inputSource) + ", shot size=" + std::to_string(shot.size()));
        switch (inputSource) {
            case 0: {
                // 截图已由 worker 线程完成并通过 shot 传入；这里直接使用。
                img = std::move(shot);
                if (img.empty()) {
                    // shot 为空 = 用户取消（Esc/右键）或未选中区域。
                    // 取消是用户的正常操作，不应显示「错误」状态（那会让界面看起来像出错），
                    // 而是静默恢复到初始状态：清空结果、复位忙碌标志、回到待命提示。
                    // captureScreenRegion 已对取消做硬性短路（返回空），这里绝不触发识别。
                    diag::log("doWork: shot EMPTY -> 截图已取消/未选中区域，静默恢复（不识别）");
                    status = "已取消截图";
                    originalText.clear();
                    translatedText.clear();
                    blocks.clear();
                    segs.clear();
                    engineStartMs = ocrMs = engineStopMs = translateMs = totalMs = 0.0;
                    confidence = 0.0;
                    hasConfidence = false;
                    lowConfidence = false;
                    lOneSuspect = false;
                    translationOk = false;
                    finish();
                    return;
                }
                break;
            }
            case 1: {
                img = clipBmp();
                if (img.empty()) {
                    status = "错误：剪贴板中无图片 (CF_DIB)";
                    finish();
                    return;
                }
                break;
            }
            case 2: {
                txt = clipText();
                if (txt.empty()) {
                    status = "错误：剪贴板中无文字 (CF_UNICODETEXT)";
                    finish();
                    return;
                }
                break;
            }
            default:
                break;
        }

        // 计时起点：拿到输入（截图/剪贴板文字）之后才开始算，
        // 不把「用户框选截图」的等待时间计入总耗时。
        const auto tStart = std::chrono::steady_clock::now();

        if (!img.empty()) {
            // ── 常驻引擎：复用同一 worker 进程，省掉每次的模型加载与进程等待 ──
            // cfg 里引擎路径是原始（相对）值；引擎 start 需要绝对路径，
            // 在这里解析成副本 rcfg 交给引擎，cfg（供 UI/save）保持原始值。
            const ocr_qf::AppConfig rcfg = resolvedEnginePaths(cfg);
            const int idx = static_cast<int>(cfg.engine);
            std::string modelPath;
            switch (cfg.engine) {
                case ocr_qf::EngineType::Tiny:   modelPath = rcfg.tiny_model_dir; break;
                case ocr_qf::EngineType::Paddle: modelPath = rcfg.paddle_model_dir; break;
                case ocr_qf::EngineType::Onnx:   modelPath = rcfg.onnx_model_dir; break;
                default:                          modelPath = rcfg.paddle_model_dir; break;  // AI 无 OCR 模型
            }
            const std::string pythonPath = rcfg.venv_python;
            // 引擎复用条件追加 det_tile_size：设置页改了分块块大小后，
            // 旧引擎实例的 start 快照已过期，必须重建才能生效。
            const bool sameEngine = (g_engine != nullptr) && (g_engineIdx == idx)
                                    && (g_engineModel == modelPath) && (g_enginePython == pythonPath)
                                    && (g_engineTileSize == rcfg.det_tile_size);

            diag::log("doWork: sameEngine=" + std::to_string(sameEngine ? 1 : 0) + " engineIdx=" + std::to_string(idx));
            if (!sameEngine) {
                // 引擎类型/模型/解释器变化：先关闭旧引擎（计时），再创建并启动新引擎
                if (g_engine) {
                    const auto tStop0 = std::chrono::steady_clock::now();
                    g_engine->stop();
                    engineStopMs += std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - tStop0).count();
                }
                g_engine = ocr_qf::createOcrEngine(rcfg);
                const auto tEngineStart = std::chrono::steady_clock::now();
                if (!g_engine->start(rcfg)) {
                    status = "错误：OCR 引擎启动失败 (" + g_engine->name() + ")";
                    g_engine.reset();
                    g_engineIdx = -1;
                    finish();
                    return;
                }
                engineStartMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - tEngineStart).count();
                g_engineIdx = idx;
                g_engineModel = modelPath;
                g_enginePython = pythonPath;
                g_engineTileSize = rcfg.det_tile_size;
            }

            const auto tOcr = std::chrono::steady_clock::now();
            ocr_qf::OcrResult r = g_engine->recognize(img);
            diag::log("doWork: recognize done, ok=" + std::to_string(r.ok ? 1 : 0) + " error=\"" + r.error + "\" blocks=" + std::to_string(r.blocks.size()));
            const auto tOcrEnd = std::chrono::steady_clock::now();
            ocrMs = std::chrono::duration<double, std::milli>(tOcrEnd - tOcr).count();
            // 识别完成后不 stop，引擎常驻供下次复用（第二次起引擎启动≈0）。
            if (!r.ok) {
                status = "OCR 失败: " + r.error;
                finish();
                return;
            }
            // 分段拼接：segs 与 originalText 文本完全一致（buildSegmented 是
            // fullText 的内部实现）。UI 据此仅对「问题块」段渲染警示黄。
            auto segmented = r.buildSegmented();
            originalText = r.fullTextOf(segmented);
            segs = std::move(segmented.segs);
            blocks = r.blocks;
            // 可信度：各识别块置信度的算术平均
            if (!r.blocks.empty()) {
                double sum = 0.0;
                for (const auto& b : r.blocks) sum += b.confidence;
                confidence = sum / static_cast<double>(r.blocks.size());
                // P1-4：置信度全为 0 表示引擎不提供置信度（AI vision 接口），
                // 与 session 层 fillConfidence 同语义：视为无置信度，不触发警示。
                hasConfidence = confidence > 0.0;
                // 低于阈值 → 标记低可信度，UI 黄色高亮提示人工审核
                lowConfidence = hasConfidence && confidence < kLowConfidenceThreshold;
                // l/1 混淆检测：任一块含「字母间 1」（如 fu1Text）也标记需审核。
                // 不自动替换（无法确定原图是单个 l 还是被吞的 ll），只提示人工核对。
                if (!lOneSuspect) {
                    for (const auto& b : r.blocks)
                        if (ocr_qf::looksLikeOneForEll(b.text)) { lOneSuspect = true; break; }
                }
            }
        } else {
            originalText = txt;
            segs.clear(); // 剪贴板文字输入无块级信息，原文整体按正常色渲染
            // 剪贴板文字输入无识别块，无可信度（也无需低可信度/l1 高亮）
            hasConfidence = false;
            lowConfidence = false;
            lOneSuspect = false;
        }

        if (!originalText.empty() && !cfg.target_lang.empty() && cfg.enable_translate) {
            auto tr = createTranslator(cfg);
            if (tr->start(cfg)) {
                const auto tTr = std::chrono::steady_clock::now();
                ocr_qf::TranslateResult trRes =
                    tr->translate(originalText, cfg.source_lang, cfg.target_lang);
                const auto tTrEnd = std::chrono::steady_clock::now();
                translateMs = std::chrono::duration<double, std::milli>(tTrEnd - tTr).count();
                tr->stop();
                translatedText = trRes.ok ? trRes.text : ("翻译失败: " + trRes.error);
                translationOk = trRes.ok;
            } else {
                translatedText = "翻译器启动失败";
            }
        } else if (originalText.empty()) {
            translatedText = "(无输入)";
        } else if (!cfg.enable_translate) {
            translatedText = "(已禁用翻译)";
        } else {
            translatedText = "(目标语言为空，跳过翻译)";
        }

        const auto tEnd = std::chrono::steady_clock::now();
        totalMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

        status = std::string("完成 | 引擎:") + kEngineNames[static_cast<int>(cfg.engine)]
                  + " | 后端:" + kBackendNames[static_cast<int>(cfg.translate_backend)]
                  + " | 源:" + kSourceNames[inputSource];

        // ── 识别后自动复制 ──
        // 开启时：翻译有效则复制译文，否则复制原始识别文本；关闭时不复制。
        // 识别成功提示弹窗：仅在「识别后自动复制」开启且为 OCR 源（非文字粘贴）时弹出——
        // 第一行"已复制到剪贴板"只有真实发生复制后才成立；durationSec <= 0 表示不弹。
        if (cfg.auto_copy && !originalText.empty()) {
            const bool useTranslation = cfg.enable_translate && translationOk;
            const std::string& copyText = useTranslation ? translatedText : originalText;
            setClipboardText(copyText);
            status += std::string(" | 已自动复制") + (useTranslation ? "（译文）" : "（原文）");
            diag::log(std::string("auto_copy: copied ") + (useTranslation ? "translation" : "original") + " len=" + std::to_string(copyText.size()));

            // ── 识别成功提示弹窗（OCR 源，非文字粘贴）──
            // 弹窗文本取本次实际复制到剪贴板的文本；在独立线程弹出
            //（showToast 内部创建 Win32 窗口 + 专属阻塞消息循环，不阻塞 GLFW 主线程）。
            // toast_enabled 为总开关（设置页「识别后行为」卡）：开启保持原有
            // 自动弹出逻辑，关闭则不再弹出；durationSec <= 0 同样不弹。
            // 配色从当前主题导出（resolveUiTheme(cfg.ui_theme).toast），
            // 保证「复制成功」提示框适配所有主题（在 worker 线程内解析，
            // 纯值计算无共享状态，跨线程安全）。
            if (cfg.toast_enabled && inputSource != 2 && cfg.toast_duration_sec > 0) {
                const std::string toastText = copyText;
                UiThemeName themeName = UiThemeName::Blue;
                if (!uiThemeNameFromStr(cfg.ui_theme, themeName))
                    themeName = UiThemeName::Blue;   // 非法值回落默认蓝色
                const ToastColors toastColors = resolveUiTheme(themeName).toast;
                std::thread([t = std::move(toastText), dur = cfg.toast_duration_sec,
                             fs1 = cfg.toast_font_size_line1, fs2 = cfg.toast_font_size,
                             colors = toastColors]() {
                    showToast(t, dur, fs1, fs2, colors);
                }).detach();
            }
        }
    } catch (const std::exception& e) {
        status = std::string("异常: ") + e.what();
    }

    finish();
}

// 统一的流程启动入口：三个按钮（截图 / 粘贴图 / 粘贴文字）各自触发对应输入源。
// 截图源需要弹出全屏覆盖层，必须在「独立线程 + 专属阻塞消息循环」里创建与泵送，
// 不能在 EUI-NEO（GLFW）的主线程 onClick 内嵌套跑消息循环（与 Greenshot/Snipaste 一致）。
// 剪贴板图/文字源无覆盖层，直接在同一线程读取剪贴板后跑 doWork。
void runFlow(AppState& st, int source) {
    if (g_busy.exchange(true, std::memory_order_relaxed)) return;

    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        st.inputSource = source;
        st.status = source == 0 ? "正在准备截图..." : "正在读取剪贴板...";
    }
    app::requestUpdate();
    diag::log("flow start, inputSource=" + std::to_string(source));

    std::vector<unsigned char> shot;
    if (source == 0) {
        // 截图：worker 线程创建覆盖窗并泵送，阻塞到用户完成选择，随后跑 OCR/翻译。
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.status = "请在屏幕上左键单击（取窗口/元素）或长按拖拽框选...";
        }
        app::requestUpdate();
        std::thread([s = &st]() {
            diag::log("worker thread: calling captureScreenRegion");
            auto shot = ocr_qf::captureScreenRegion();
            diag::log("worker thread: captureScreenRegion returned, shot size=" + std::to_string(shot.size()));
            doWork(*s, std::move(shot));
        }).detach();
    } else {
        // 剪贴板图/文字：同样丢进 worker 线程跑 doWork（doWork 内部按 inputSource 分派）。
        // 与截图路径一致，避免 OCR/翻译在主 UI 线程同步执行导致窗口冻结数秒。
        std::thread([s = &st]() {
            diag::log("worker thread: clipboard source=" + std::to_string(s->inputSource));
            doWork(*s, {});
        }).detach();
    }
}

// ── 应用重启 ──
// 时序（解决单实例互斥体冲突 + 旧实例不退出的双问题）：
//   1. 保存配置（saveConfig 落盘，新进程启动时读到最新值）；
//   2. 关闭常驻引擎（释放 onnx/paddle 模型内存，避免新旧进程同时占模型文件）；
//   3. launchRestartSuccessor()：置位重启交信号事件 → 释放互斥体 → 启新进程；
//   4. ExitProcess(0) 强制结束本进程。
//
// ── 为什么第 4 步必须是 ExitProcess 而不是 app::shutdown()（2026-12-09 修复）──
// 旧代码末尾调 app::shutdown() 就以为进程会退出，实际不会。读 SDK 源码
// （eui/detail/dsl_app_impl.h:382）可见 shutdown() 只做四件事：
//     core::async::shutdown() → shutdownHandler → dslRuntime().shutdown()
//     → network::shutdown()
// 全是「释放服务资源」，**没有任何一步会让主循环结束**。
// eui_app_run()（share/eui-neo/app/app_main.cpp:544）的主循环条件是
//     while (!glfwWindowShouldClose(window))
// 循环末尾是 glfwWaitEvents()。shutdown() 返回后主线程仍阻塞在
// glfwWaitEvents 上等下一个事件——窗口、托盘、进程全都还活着。
// 这正是「点重启后新实例已启动但旧实例未关闭、多个程序同时运行」的根因。
//
// 可以直接 ExitProcess 强杀的前提：步骤 1/2 已完成「保存配置 + 关闭常驻引擎」，
// 没有需要优雅收尾的状态；GPU/托盘/互斥体资源交给系统随进程回收。
//
// ── 为什么第 3 步要先置位交信号事件 ──
// 新进程启动时旧进程可能还活着（ExitProcess 尚未执行），此刻新进程枚举窗口
// 会看到旧窗口。若无交信号，新进程会误判「用户重复启动」→ 激活旧窗口后自杀，
// 表现为「点了重启，旧窗口闪一下，新进程没起来」。交信号事件让新进程走
// 「接管互斥体」分支，绕开这个竞态（见 app/instance_control.cpp）。
void restartApp(AppState& st) {
    // ── 忙碌保护（2026-12-08，P0-I2）──
    // 下方步骤 2 会 g_engine.reset()，与 doWork 的 recognize()/引擎重建并发
    // 会导致崩溃。旧注释假设「重启时 worker 必已空闲」但无任何检查；
    // 设置页「重启」按钮与托盘「重启」都不经过 g_busy 去重，忙时点击
    // 会直接进入重启流程。这里显式拒绝并提示，等待当前识别完成后再试。
    if (g_busy.load(std::memory_order_relaxed)) {
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.status = "识别进行中，请等待完成后再重启";
        }
        app::requestUpdate();
        diag::log("restartApp: rejected (busy)");
        return;
    }

    diag::log("restartApp: begin");

    // 1. 保存配置（与设置页 onChange 相同路径：exeDir()/config.ini）。
    //    锁内取 cfg 副本，锁外落盘（saveConfig 是文件 IO，不持锁跨 IO）。
    ocr_qf::AppConfig cfgSnapshot;
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        cfgSnapshot = st.cfg;
    }
    // 防抖队列兜底（P1-I4）：滑块/输入框拖动后 300ms 内点重启，防抖 worker
    // 可能尚未落盘；flushConfigSave 先强制写盘，再走本处 saveConfig，
    // 保证新进程读到的 config.ini 与当前内存一致。
    ocr_qf::flushConfigSave();
    ocr_qf::saveConfig(exeDir() + "config.ini", cfgSnapshot);
    diag::log("restartApp: config saved");

    // 2. 关闭常驻引擎（若存在）。g_engine 由 doWork 单 worker 线程读写；
    //    函数开头已检查 g_busy 为 false（识别完成），worker 此刻不在
    //    recognize()/引擎重建路径上，此处 reset 安全。
    if (g_engine) {
        g_engine->stop();
        g_engine.reset();
        g_engineIdx = -1;
        g_engineModel.clear();
        g_enginePython.clear();
        g_engineTileSize = 0;
        diag::log("restartApp: engine stopped");
    }

    // 3. 启动新进程（内部完成：置位交信号事件 → 释放互斥体 → CreateProcess）。
    if (!launchRestartSuccessor()) {
        // 新进程没起来：不能就这么退出，否则用户连程序都没了。
        // 回退到「保持当前实例」，并在状态栏说明原因。
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.status = "重启失败：无法启动新实例，请手动重新打开程序";
        }
        app::requestUpdate();
        diag::log("restartApp: 新进程启动失败，保持当前实例");
        return;
    }

    // 4. 强制结束本进程（见函数头注释：app::shutdown() 不会结束主循环）。
    //    ExitProcess 会触发 DLL_PROCESS_DETACH 与 CRT 清理，但不会跑
    //    析构函数/静态对象销毁——这正是我们要的：引擎已在步骤 2 关闭，
    //    剩下的资源交给系统回收，避免 shutdown 路径上的任何卡顿拖住重启。
    diag::log("restartApp: ExitProcess 结束当前进程");
    ExitProcess(0);
}

} // namespace app