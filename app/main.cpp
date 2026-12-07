#include "eui_neo.h"
#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "core/types.hpp"
#include "core/text_fix.hpp"
#include "screen_capture.hpp"
#include "diag_log.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <tlhelp32.h>   // CreateToolhelp32Snapshot：检测外部服务进程是否运行

namespace app {

struct AppState {
    std::string status;
    std::string originalText;
    std::string translatedText;
    bool busy = false;
    int inputSource = 0;
    int currentTab = 0; // 0=识别, 1=设置, 2=外部入口（侧边栏导航选中项）
    std::vector<ocr_qf::OcrBlock> blocks;
    ocr_qf::AppConfig cfg;
    // 上一次运行的耗时与可信度（毫秒 / [0,1]）
    double engineStartMs = 0.0;  // 引擎启动（首次含模型加载，常驻后≈0）
    double ocrMs = 0.0;          // OCR 识别
    double engineStopMs = 0.0;   // 引擎关闭（常驻后通常为 0，仅切换引擎时出现）
    double translateMs = 0.0;    // 翻译
    double totalMs = 0.0;        // 拿到输入后的总耗时
    double confidence = 0.0;   // 块置信度均值
    bool hasConfidence = false; // 文字输入源无块，无可信度
    bool lowConfidence = false; // 本次 OCR 平均可信度低于阈值（结果需人工审核，UI 黄色高亮）
    bool lOneSuspect = false;   // 本次识别存在「疑似 l/1 混淆」块（字母间 1，如 fu1Text），需人工审核
    // 原文分段渲染：每段文本 + 对应块索引。UI 仅对「问题块」段（块级低置信度
    // 或 l/1 嫌疑）渲染警示黄，其余段保持正常色，便于快速定位问题位置。
    // 与 originalText 的文本拼接完全一致（buildSegmented 是 fullText 的内部实现）。
    std::vector<ocr_qf::SegmentedText::Seg> segs;
    bool translationOk = false; // 本次运行翻译是否成功（用于「识别后自动复制」选择复制内容）
};

namespace {

const char* kEngineNames[] = {"tiny", "paddle", "ai", "onnx"};
const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};
const char* kSourceNames[] = {"截图", "剪贴板图", "剪贴板文字"};
const char* kAiProviderNames[] = {"OpenAiCompatible", "Doubao", "Kimi", "Zhipu", "Ollama"};

// 低可信度阈值：OCR 块平均可信度低于此值时，判定结果可靠性不足，
// 在「识别结果」卡片加黄色高亮提示，便于人工审核。
constexpr double kLowConfidenceThreshold = 0.75;

// 块级低置信度阈值：单个识别块置信度低于此值时，该块在原文中渲染警示黄。
// 与均值阈值分开：均值 0.75 是「整体可靠性」线，块级 0.75 是「单行可疑」线，
// 二者相同但语义独立，便于单独调整（如只对最差的行标黄可下调至 0.6）。
constexpr double kBlockLowConfidenceThreshold = 0.75;

std::atomic<bool> g_busy{false};
bool g_configLoaded = false;
bool g_refreshStarted = false;

// ── AppState 跨线程保护 ──
// doWork（worker 线程）与 compose/onClick（主 UI 线程）并发读写 AppState。
// 所有对 AppState 的读/写（尤其 std::string、std::vector）都在 g_stateMtx 下进行，
// 消除数据竞争（未定义行为）。规则：
//   · 渲染：compose 开头一次性快照易变字段，后续从局部变量读；
//   · 写：doWork 把结果累积到局部，在 finish() 里一次性加锁提交；
//   · 交互：onClick/onChange 内对 cfg/status/文本的写加锁。
// 绝不把锁跨 OCR/翻译等耗时调用持有（避免把 worker 阻塞锁住）。
std::mutex g_stateMtx;

// 渲染用快照：把 worker 会写的易变字段一次性锁内读入局部，供 compose 全程使用。
struct RenderState {
    std::string status;
    std::string originalText;
    std::string translatedText;
    bool busy = false;
    int currentTab = 0;
    std::vector<ocr_qf::OcrBlock> blocks;
    ocr_qf::AppConfig cfg;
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
};

RenderState snapshotState(const AppState& st) {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    RenderState rs;
    rs.status = st.status;
    rs.originalText = st.originalText;
    rs.translatedText = st.translatedText;
    rs.busy = st.busy;
    rs.currentTab = st.currentTab;
    rs.blocks = st.blocks;
    rs.cfg = st.cfg;
    rs.engineStartMs = st.engineStartMs;
    rs.ocrMs = st.ocrMs;
    rs.engineStopMs = st.engineStopMs;
    rs.translateMs = st.translateMs;
    rs.totalMs = st.totalMs;
    rs.confidence = st.confidence;
    rs.hasConfidence = st.hasConfidence;
    rs.lowConfidence = st.lowConfidence;
    rs.lOneSuspect = st.lOneSuspect;
    rs.segs = st.segs;
    rs.translationOk = st.translationOk;
    return rs;
}

// ── 常驻 OCR 引擎 ──
// 引擎类型 + 模型路径 + venv 一致时复用同一进程，避免每次识别都重新
// 拉起 Python worker 并加载 PP-OCR 模型（秒级开销）。仅当配置变化时重建。
std::unique_ptr<ocr_qf::IOcrEngine> g_engine;
int g_engineIdx = -1;          // 当前常驻引擎类型索引（-1 表示尚未创建）
std::string g_engineModel;      // 当前常驻引擎的模型路径
std::string g_enginePython;     // 当前常驻引擎的 Python 解释器路径
int g_engineTileSize = 0;       // 当前常驻引擎的 det 分块块大小（改动需重建引擎）

std::string exeDir() {
    char buf[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf);
    auto p = s.find_last_of("\\/");
    return (p != std::string::npos) ? s.substr(0, p + 1) : std::string();
}

// 相对路径统一按 exe 目录解析，避免从别处启动时找不到内置引擎。
std::string resolvePath(const std::string& base, const std::string& value) {
    if (value.empty()) return value;
    if (value[0] == '/' || value[0] == '\\') return value;
    if (value.size() > 1 && value[1] == ':') return value;
    return base + value;
}

bool exists(const std::string& path) {
    return !path.empty() && GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// ── 托盘开关：dslAppConfig() 在窗口/托盘初始化前被 SDK 读取（早于 compose 里的 loadConfig），
//    因此这里直接从 config.ini 读取 ui.tray_on_close，决定启动时是否启用系统托盘。
//    缺省/键缺失 → 默认开启（点「X」缩进托盘，托盘右键「退出」才退出）。
bool readTrayOnClose() {
    std::ifstream f(exeDir() + "config.ini");
    std::string line;
    while (std::getline(f, line)) {
        const auto p = line.find('=');
        if (p == std::string::npos) continue;
        std::string k = line.substr(0, p);
        auto trim = [](std::string s) {
            const auto b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return std::string();
            const auto e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        };
        if (trim(k) != "ui.tray_on_close") continue;
        std::string v = trim(line.substr(p + 1));
        return !(v == "0" || v == "false" || v == "False" || v == "no");
    }
    return true;  // 未找到该键或文件不存在 → 默认开启
}

// ── 单实例：用命名互斥体保证 OCR_qf.exe 全局唯一。
//    dslAppConfig() 在窗口/托盘初始化前被 SDK 调用，是最早的可控注入点。
//    若互斥体已存在（已有实例在运行），激活已有实例的窗口并退出本进程，
//    避免重复启动出第二个窗口。互斥体句柄为静态，随进程结束自动释放。
static HANDLE g_instanceMutex = nullptr;

// EnumWindows 回调：按窗口标题前缀 "OCR QF" 匹配已有实例的窗口。
// WNDENUMPROC 要求 __stdcall 调用约定与 BOOL 返回。
static BOOL CALLBACK ensureSingleInstanceEnum(HWND h, LPARAM lp) {
    HWND* out = reinterpret_cast<HWND*>(lp);
    wchar_t buf[256];
    if (GetWindowTextW(h, buf, 256)) {
        if (wcsncmp(buf, L"OCR QF", 6) == 0) {
            *out = h;
            return FALSE;  // 停止枚举
        }
    }
    return TRUE;
}

bool ensureSingleInstance() {
    static bool checked = false;
    if (checked) return false;  // 已检测过：首次是新实例，后续调用放行
    checked = true;

    g_instanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\OCR_QF_SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已有实例在运行：激活它的窗口（窗口标题可能带 " - N FPS" 后缀，
        // 故用 EnumWindows 前缀匹配 "OCR QF"），然后退出本进程（调用方执行 ExitProcess）。
        static HWND found = nullptr;
        found = nullptr;
        EnumWindows(&ensureSingleInstanceEnum, reinterpret_cast<LPARAM>(&found));
        if (found) {
            ShowWindow(found, SW_RESTORE);
            SetForegroundWindow(found);
        }
        return true;  // 已有实例
    }
    // 新实例：保留互斥体句柄，正常继续启动。
    return false;
}

// ── 引擎路径解析：cfg 里引擎路径字段存的是原始（相对）值，真正需要绝对路径时
//    （可用性检测、启动引擎）在这里统一按 exe 目录解析一次，返回可用的副本。
//    这样 UI 显示 / saveConfig 回写都保留原始相对值，config.ini 永不被绝对路径污染。
ocr_qf::AppConfig resolvedEnginePaths(const ocr_qf::AppConfig& cfg) {
    const std::string base = exeDir();
    ocr_qf::AppConfig r = cfg;
    r.tiny_worker    = resolvePath(base, r.tiny_worker);
    r.tiny_model_dir = resolvePath(base, r.tiny_model_dir);
    r.paddle_exe     = resolvePath(base, r.paddle_exe);
    r.paddle_model_dir = resolvePath(base, r.paddle_model_dir);
    r.onnx_model_dir = resolvePath(base, r.onnx_model_dir);
    r.onnx_runtime   = resolvePath(base, r.onnx_runtime);
    return r;
}

// ── 引擎可用性检测 ──
// 只有运行时文件真正存在的引擎才在 UI 中列出，避免主 zip（仅自带 onnx）
// 却显示未下载的 tiny/paddle 选项。
// cfg 里引擎路径是原始（相对）值，检测前先 resolve 成绝对路径。
// 判定规则：
//   · tiny   → tiny_worker 脚本存在（worker.py）
//   · paddle → PaddleOCR-json.exe 存在
//   · ai     → 已配置 AI API URL（AI 识别引擎依赖外部 API，无本地运行时文件）
//   · onnx   → onnx 模型目录存在（含 det/rec 模型）
bool engineAvailable(const ocr_qf::AppConfig& cfg, ocr_qf::EngineType t) {
    const ocr_qf::AppConfig r = resolvedEnginePaths(cfg);
    switch (t) {
        case ocr_qf::EngineType::Tiny:   return exists(r.tiny_worker);
        case ocr_qf::EngineType::Paddle: return exists(r.paddle_exe);
        case ocr_qf::EngineType::AI:     return !r.ai_api_url.empty();
        case ocr_qf::EngineType::Onnx:   return exists(r.onnx_model_dir);
    }
    return false;
}

// 当前已可用引擎的数量（用于识别页「单引擎徽章 vs 多引擎分段」切换）。
int countAvailableEngines(const ocr_qf::AppConfig& cfg) {
    int n = 0;
    for (int i = 0; i < 4; ++i) {
        if (engineAvailable(cfg, static_cast<ocr_qf::EngineType>(i))) ++n;
    }
    return n;
}

// ── 外部入口状态检测 ──
// 检测指定进程是否在运行（用于判断 HTTP 服务是否已开启）。
bool processRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// 外部入口检测结果：产物是否存在 + 服务是否在运行
struct ExternalStatus {
    bool cliFile = false;      // ocr_qf_cli.exe 存在
    bool httpFile = false;     // ocr_qf_http.exe 存在
    bool dllFile = false;      // ocr_qf_api.dll 存在
    bool httpRunning = false;  // HTTP 服务进程正在运行
};
ExternalStatus detectExternal() {
    ExternalStatus s;
    const std::string base = exeDir();
    s.cliFile = exists(base + "ocr_qf_cli.exe");
    s.httpFile = exists(base + "ocr_qf_http.exe");
    s.dllFile = exists(base + "ocr_qf_api.dll");
    s.httpRunning = processRunning(L"ocr_qf_http.exe");
    return s;
}

void loadConfig(AppState& st) {
    const std::string base = exeDir();
    ocr_qf::AppConfig cfg;
    if (!ocr_qf::loadConfig(base + "config.ini", cfg)) {
        cfg = ocr_qf::defaultConfig();
        cfg.tiny_worker = "engines/tiny_worker/worker.py";
        cfg.tiny_model_dir = "assets/models/PP-OCRv6_tiny";
        cfg.paddle_exe = "engines/paddle/PaddleOCR-json.exe";
        cfg.paddle_model_dir = "engines/paddle/models";
        cfg.onnx_model_dir = "assets/models/PP-OCRv6_tiny";
        cfg.venv_python = "runtime/python/Scripts/python.exe";
    }

    // 内置轻量运行时优先，外部 3GB venv 作为兼容回退。
    const std::string bundledPython = base + "runtime/python/Scripts/python.exe";
    cfg.venv_python = exists(bundledPython)
        ? bundledPython
        : "E:/Functional/ppocr_venv/Scripts/python.exe";

    // 引擎路径字段（tiny_worker / tiny_model_dir / paddle_exe / paddle_model_dir /
    // onnx_model_dir / onnx_runtime）保持 config.ini 里的**原始（相对）值**存入 cfg：
    //   · UI 设置框直接显示原始值（直观、可移植）；
    //   · saveConfig 回写原始值，不污染出厂的相对路径，整个目录搬到别处仍能跑。
    // 真正需要绝对路径时（可用性检测、启动引擎）由 resolvedEnginePaths() 临时解析。
    // venv_python 本质是机器相关的绝对路径（内置运行时或外部 venv），保留解析。
    cfg.venv_python = resolvePath(base, cfg.venv_python);
    // onnx 路径缺失（config.ini 未配置）时给默认值，保证 onnx 引擎开箱可用
    if (cfg.onnx_model_dir.empty()) cfg.onnx_model_dir = "assets/models/PP-OCRv6_tiny";

    // 配置里的引擎若运行时不存在（如主 zip 仅自带 onnx 却配了 Tiny），
    // 吸附到第一个可用引擎，保证「UI 隐藏不可用引擎」与实际运行引擎一致，
    // 避免主 zip 开箱即报「引擎启动失败」。
    if (!engineAvailable(cfg, cfg.engine)) {
        for (int i = 0; i < 4; ++i) {
            if (engineAvailable(cfg, static_cast<ocr_qf::EngineType>(i))) {
                cfg.engine = static_cast<ocr_qf::EngineType>(i);
                break;
            }
        }
    }

    st.cfg = cfg;
    st.busy = false;
    st.inputSource = 0;
    st.status = std::string("就绪 | 引擎:") + kEngineNames[static_cast<int>(cfg.engine)]
              + " | 后端:" + kBackendNames[static_cast<int>(cfg.translate_backend)]
              + " | 源:" + kSourceNames[st.inputSource];
}

void startRefreshThread() {
    if (g_refreshStarted) return;
    g_refreshStarted = true;
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (g_busy.load(std::memory_order_relaxed)) app::requestUpdate();
        }
    }).detach();
}

// ── 自测：复现「真实 App（GLFW 主窗口活跃）+ 独立线程覆盖窗」的截图路径 ──
// 由环境变量 OCRQF_SELFTEST=1 触发（App 首次 compose 时启动）。
// 与 capture_test 的差异：主线程正在跑 GLFW 消息泵，覆盖窗在独立线程创建。
// 用 PostMessage 注入单击（沙箱安全，不移动真实鼠标），验证活跃 GLFW 环境是否破坏覆盖窗。
void runSelfTest() {
    static bool done = false;
    if (done) return;
    done = true;
    if (std::getenv("OCRQF_SELFTEST") == nullptr) return;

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
            diag::log("SELFTEST: overlay found hwnd=" + std::to_string((int)target));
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

// ---- 剪贴板 / 截图辅助 ----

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
void showToast(const std::string& text, float durationSec,
               float fontSizeLine1, float fontSizeLine2) {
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

    // 深色背景（FillRect 取 RECT* 参数）
    RECT full = {0, 0, TW, TH};
    HBRUSH bgBrush = CreateSolidBrush(RGB(30, 30, 30));
    FillRect(hdc, &full, bgBrush);
    DeleteObject(bgBrush);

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

    // 绘制第一行
    SetTextColor(hdc, RGB(200, 200, 200));
    SelectObject(hdc, font1);
    RECT r1 = {8, 4, TW - 8, 4 + line1H};
    DrawTextW(hdc, line1.c_str(), -1, &r1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // 绘制第二行（超出窗口宽度时省略号截断）
    SetTextColor(hdc, RGB(255, 255, 255));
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

// 毫秒 -> "1.234 s" / "456 ms"，便于阅读
std::string fmtMs(double ms) {
    char buf[64];
    if (ms >= 1000.0)
        std::snprintf(buf, sizeof(buf), "%.3f s", ms / 1000.0);
    else
        std::snprintf(buf, sizeof(buf), "%.0f ms", ms);
    return buf;
}

// 可信度 [0,1] -> 百分比文本（读渲染快照，避免跨线程竞争）
std::string fmtConfidence(const RenderState& rs) {
    if (!rs.hasConfidence) return "—";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%%", rs.confidence * 100.0);
    return buf;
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
                const auto tStart = std::chrono::steady_clock::now();
                if (!g_engine->start(rcfg)) {
                    status = "错误：OCR 引擎启动失败 (" + g_engine->name() + ")";
                    g_engine.reset();
                    g_engineIdx = -1;
                    finish();
                    return;
                }
                engineStartMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - tStart).count();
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
                hasConfidence = true;
                // 低于阈值 → 标记低可信度，UI 黄色高亮提示人工审核
                lowConfidence = confidence < kLowConfidenceThreshold;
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
            if (inputSource != 2 && cfg.toast_duration_sec > 0) {
                const std::string toastText = copyText;
                std::thread([t = std::move(toastText), dur = cfg.toast_duration_sec,
                             fs1 = cfg.toast_font_size_line1, fs2 = cfg.toast_font_size]() {
                    showToast(t, dur, fs1, fs2);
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

} // namespace

const DslAppConfig& dslAppConfig() {
    // 单实例：若已有 OCR_qf.exe 在运行，激活其窗口并退出本进程（不启动第二个窗口）。
    if (ensureSingleInstance()) {
        ExitProcess(0);
    }

    static DslAppConfig cfg;
    cfg.title("OCR QF");
    // 布局优化：窗口高度由 640 降至 560。
    // 原 640 时卡片内容只占约 560，底部出现大片留白、视觉重心偏下。
    // 缩到 560 让内容区填满窗口，整体重心上移并居中偏上。
    cfg.windowSize(900, 560);
    cfg.centerWindow();
    cfg.fonts("assets/YouSheBiaoTiHei-2.ttf", "assets/Font Awesome 7 Free-Solid-900.otf");
    // ── 系统托盘（关闭时最小化到托盘）──
    // SDK 在此处（窗口/托盘初始化前）读取 trayEnabled()，决定是否创建托盘并
    // 启用「点窗口 X → 缩进托盘」拦截 + 托盘右键「退出」才真正退出。
    // 由 config.ini 的 ui.tray_on_close 控制；关闭则点 X 直接退出（无托盘）。
    // 托盘图标复用窗口图标 assets/icon.png（trayIconPath 空时 SDK 回退到 iconPath）。
    if (readTrayOnClose()) {
        cfg.tray(true).trayTitle("OCR QF");
    }
    return cfg;
}

void compose(eui::Ui& ui, const eui::Screen& screen) {
    auto& st = ui.state<AppState>("app_state");

    if (!g_configLoaded) {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        loadConfig(st);
        g_configLoaded = true;
        startRefreshThread();
        if (std::getenv("OCRQF_SELFTEST") != nullptr) runSelfTest();  // 自测：复现真实 App 环境下的截图路径
    }

    // ── 渲染快照：worker 会并发写 status/文本/块/耗时/可信度等，这里一次性锁内读入局部，
    //    后续渲染全程从 rs 读，避免渲染中途读到「半写」的字符串（数据竞争）。──
    RenderState rs = snapshotState(st);

    const auto th = components::theme::dark();
    // ── 文字强调色：比 primary 蓝更亮的蓝色，专门用于「文字」强调（卡片标题、指标数值、品牌图标）。
    //    primary 蓝 (56,113,224) 在深底上对比度仅 ~3.3:1，不满足 WCAG AA（需 ≥4.5:1）。
    //    提亮到 (110,170,255) 后，在 surface 上达 6.31:1、在背景上达 7.35:1，均达标。
    //    primary 仍保留用于填充/按钮等非文字强调，避免改变整体配色。
    const auto thAccent = components::theme::color(110.0f / 255.0f, 170.0f / 255.0f, 1.0f);
    // ── 低可信度警示色：琥珀黄。用于「可信度偏低」的高亮（警示横幅文字 + 可信度磁贴），
    //    与 thAccent 蓝色强调区分，提示用户该结果需人工审核。
    const auto thWarn = components::theme::color(255.0f / 255.0f, 193.0f / 255.0f, 7.0f / 255.0f);

    // ── 全局基准字号：所有文本按 13.0 为基准等比缩放 ──
    const float fs = rs.cfg.font_size;          // 用户可调基准字号
    const float scale = fs / 13.0f;             // 相对默认基准 13px 的缩放比例
    auto font = [scale](float base) { return base * scale; }; // 缩放某个基准字号

    // ── 布局常量：左侧导航栏 + 右侧卡片化内容区 ──
    const float SB_W = 188.0f;        // 侧边栏宽度
    const float SB_PAD = 14.0f;       // 侧边栏内边距
    const float MAIN_PAD = 18.0f;     // 主区外边距
    const float mainW = std::max(320.0f, screen.width - SB_W);
    const float scrollW = mainW - 2.0f * MAIN_PAD;
    const float scrollH = std::max(240.0f, screen.height - 2.0f * MAIN_PAD - 58.0f);

    auto root = ui.stack("root")
                  .size(screen.width, screen.height)
                  .content([&] {
        // ── 整页背景 ──
        ui.rect("root.bg")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .color(th.background).build();

        // ── 横向双栏：左导航 + 右内容 ──
        ui.row("root.row")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .gap(0.0f)
           .content([&] {
            // ══════ 左侧导航栏 ══════
            ui.stack("sidebar")
               .width(SB_W).height(core::SizeValue::fill())
               .content([&] {
                ui.rect("sidebar.bg")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(th.surface).border(1.0f, th.border).build();

                ui.column("sidebar.col")
                   .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                   .padding(SB_PAD).gap(10.0f).alignItems(core::Align::CENTER)
                   .content([&] {
                    // ── 品牌区 ──
                    ui.row("sidebar.brand").gap(8.0f).alignItems(core::Align::CENTER)
                       .content([&] {
                        ui.text("sidebar.brand.icon")
                           .icon(0xF002).fontSize(font(18.0f)).color(thAccent).build();
                        ui.text("sidebar.brand.title")
                           .text("OCR QF").fontSize(font(17.0f)).fontWeight(700)
                           .color(th.text).build();
                    });
                    ui.text("sidebar.sub")
                       .text("识别 · 翻译工作台").fontSize(font(11.0f))
                       .color(components::theme::withOpacity(th.text, 0.55f)).build();

                    // ── 导航项：识别 / 设置 ──
                    auto navRec = components::button(ui, "nav_rec");
                    navRec.icon(0xF002).text("识别")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(font(14.0f)).theme(th, rs.currentTab == 0);
                    navRec.onClick([&st]() {
                        st.currentTab = 0;
                        app::requestUpdate();
                    });
                    navRec.build();

                    auto navSet = components::button(ui, "nav_set");
                    navSet.icon(0xF013).text("设置")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(font(14.0f)).theme(th, st.currentTab == 1);
                    navSet.onClick([&st]() {
                        st.currentTab = 1;
                        app::requestUpdate();
                    });
                    navSet.build();

                    // ── 导航项：外部入口（CLI / HTTP / DLL 开关与状态）──
                    auto navExt = components::button(ui, "nav_ext");
                    navExt.icon(0xF0C1).text("外部入口")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(font(14.0f)).theme(th, st.currentTab == 2);
                    navExt.onClick([&st]() {
                        st.currentTab = 2;
                        app::requestUpdate();
                    });
                    navExt.build();
                });
            });

            // ══════ 右侧内容区 ══════
            ui.column("main")
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .padding(MAIN_PAD).gap(12.0f)
               .content([&] {
                const char* pageTitle = rs.currentTab == 0 ? "识别工作台"
                                      : rs.currentTab == 1 ? "设置" : "外部入口";
                ui.text("main.title")
                   .text(pageTitle).fontSize(font(20.0f)).fontWeight(700)
                   .color(th.text).build();

                auto scroll = components::scrollView(ui, "main_scroll");
                scroll.size(scrollW, scrollH).gap(14.0f).theme(th)
                    .content([&](eui::Ui& ui2, float contentW, float) {
                    // 卡片内可用宽度（扣除卡片 inset）
                    const float cardW = contentW;
                    const float inW = contentW - 2.0f * th.metrics.spacing.large;

                    // ── 通用卡片容器：标题 + 主体 ──
                    auto addCard = [&](const char* id, const char* title,
                                       std::function<void()> body) {
                        auto c = components::card(ui2, id);
                        c.width(cardW).padding(th.metrics.spacing.large).theme(th);
                        c.content([&] {
                            // 卡片内容容器是 Stack（子节点叠放）：标题与主体必须放进
                            // 同一个 Column 才会纵向排列，否则两者会重叠在同一行。
                            auto col = ui2.column(std::string(id) + ".col")
                                .width(core::SizeValue::fill()).gap(10.0f);
                            col.content([&] {
                                ui2.text(std::string(id) + ".title")
                                    .text(title).fontSize(font(14.0f)).fontWeight(700)
                                    .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                                    .color(thAccent)
                                    .horizontalAlign(core::HorizontalAlign::Left).build();
                                auto bodyCol = ui2.column(std::string(id) + ".body")
                                    .width(core::SizeValue::fill()).gap(8.0f)
                                    .alignItems(core::Align::CENTER);
                                bodyCol.content(body).build();
                            });
                            col.build();
                        });
                        c.build();
                    };

                    auto hint = [&](const char* id, const char* text) {
                        ui2.text(id).text(text).fontSize(font(12.0f))
                           .width(core::SizeValue::fill()).wrap(true)
                           .color(components::theme::withOpacity(th.text, 0.62f)).build();
                    };
                    // ── ⓘ + 悬停提示 ──
                    // ⓘ = 圆环(O) + 下方实心圆点，构成标准 ⓘ 图标。
                    // 圆环 rect 是悬停源：必须设置 state colors（正常透明 / 悬停淡色），
                    // 否则 hasStateColors 为 false，Runtime 不会驱动 hoverBlend，tooltip 永不显隐。
                    // tooltip 是 ignoreLayout 浮层，由 hoverOpacityFrom(ⓘid) 控制显隐：悬停 ⓘ 时淡入、移出淡出。
                    // 二者都作为「字段列」的浮层子节点，位置相对该列原点，不占用布局空间。
                    // 层级：tooltip 的 zIndex 用递减计数器（文档序越靠前的行越高）。
                    // 原因：若各行 tooltip 同 zIndex，stable_sort 保持文档序，行 N 的 tooltip
                    // 仍画在行 N+1 之前 → 被下一行文字盖住。递减后行 N 的 tooltip 永远画在
                    // 后续行之后，且 subtreeMaxZIndex 传播到 scroll .content 层，可盖过后续卡片。
                    int tipZ = 2000;
                    auto addInfo = [&](const char* id, const char* tip, float rowH, float tipTopY) {
                        const float infoSize = 16.0f;
                        const float ringX = inW - infoSize - 2.0f;
                        const float ringY = (rowH - infoSize) * 0.5f;
                        const core::Color idleFill = components::theme::color(0.0f, 0.0f, 0.0f, 0.0f);
                        const core::Color hoverFill = components::theme::withAlpha(thAccent, 0.16f);
                        const core::Color pressedFill = components::theme::withAlpha(thAccent, 0.28f);
                        // 圆环（O）：透明填充 + 强调色描边；悬停时淡色填充（驱动 hoverBlend）
                        ui2.rect(std::string(id) + ".info")
                            .ignoreLayout(true)
                            .x(ringX).y(ringY)
                            .size(infoSize, infoSize).radius(infoSize * 0.5f)
                            .states(idleFill, hoverFill, pressedFill)
                            .border(1.2f, thAccent)
                            .build();
                        // 圆点（i 的下半）：实心小圆，叠在圆环内下方
                        const float dot = 3.2f;
                        ui2.rect(std::string(id) + ".info.dot")
                            .ignoreLayout(true)
                            .x(ringX + (infoSize - dot) * 0.5f).y(ringY + infoSize - dot - 3.5f)
                            .size(dot, dot).radius(dot * 0.5f)
                            .color(thAccent)
                            .build();
                        auto tipBg = th.dark
                            ? core::mixColor(th.surface, components::theme::color(0.0f, 0.0f, 0.0f), 0.18f)
                            : components::theme::color(1.0f, 1.0f, 1.0f, 0.96f);
                        ui2.stack(std::string(id) + ".tip")
                            .ignoreLayout(true)
                            .x(0.0f).y(tipTopY)
                            .width(core::SizeValue::fill()).padding(6.0f)
                            .zIndex(--tipZ)
                            .hoverOpacityFrom(std::string(id) + ".info")
                            .content([&] {
                                ui2.rect(std::string(id) + ".tip.bg")
                                    .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                                    .color(tipBg).radius(6.0f)
                                    .border(1.0f, components::theme::withOpacity(th.border, 0.76f))
                                    .shadow(12.0f, 4.0f, components::theme::color(0.0f, 0.0f, 0.0f, 0.16f))
                                    .build();
                                ui2.text(std::string(id) + ".tip.text")
                                    .text(tip).fontSize(font(11.0f))
                                    .width(core::SizeValue::fill()).wrap(true)
                                    .color(components::theme::withOpacity(th.text, 0.92f))
                                    .horizontalAlign(core::HorizontalAlign::Left)
                                    .build();
                            })
                            .build();
                    };
                    // 标签 + 输入框，写入当前作用域（由调用处决定父容器）
                    auto buildInputPair = [&](const char* id, const char* label, std::string& field) {
                        ui2.text(std::string(id) + ".label")
                            .text(label).fontSize(font(12.0f))
                            .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                            .color(components::theme::withOpacity(th.text, 0.72f))
                            .horizontalAlign(core::HorizontalAlign::Left).build();
                        auto in = components::input(ui2, id);
                        in.size(inW, 34.0f).fontSize(font(13.0f))
                          .value(field).placeholder(label).theme(th);
                        in.onChange([&st, &field](const std::string& v) {
                            std::lock_guard<std::mutex> lock(g_stateMtx);
                            field = v;
                            ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                        });
                        in.build();
                    };
                    auto addInput = [&](const char* id, const char* label, std::string& field, const char* tip = "") {
                        if (tip && tip[0]) {
                            // 带说明：包一层列，ⓘ/tooltip 作为该列的浮层子节点
                            ui2.column(std::string(id) + ".wrap").width(inW).gap(8.0f)
                                .content([&] {
                                    buildInputPair(id, label, field);
                                    addInfo(id, tip, 16.0f, 16.0f);
                                })
                                .build();
                        } else {
                            buildInputPair(id, label, field);
                        }
                    };
                    // 复选框 + 悬停提示：包一层列，ⓘ/tooltip 作为该列的浮层子节点
                    auto addCheckboxWithTip = [&](const char* id, const char* label, bool checked,
                                                  std::function<void(bool)> onChange, const char* tip) {
                        ui2.column(std::string(id) + ".wrap").width(inW).gap(8.0f)
                            .content([&] {
                                auto chk = components::checkbox(ui2, id);
                                chk.text(label).checked(checked)
                                    .size(inW, 32.0f).fontSize(font(13.0f)).theme(th);
                                chk.onChange(onChange);
                                chk.build();
                                addInfo(id, tip, 32.0f, 32.0f);
                            })
                            .build();
                    };

                    if (rs.currentTab == 0) {
                        // ── 卡片 1：识别配置 ──
                        addCard("card_config", "识别配置", [&]() {
                            // 只列出运行时真正已安装的引擎（主 zip 仅自带 onnx）。
                            // 收集可用引擎索引：
                            std::vector<int> avail;
                            for (int i = 0; i < 4; ++i) {
                                if (engineAvailable(rs.cfg, static_cast<ocr_qf::EngineType>(i)))
                                    avail.push_back(i);
                            }
                            const int cur = static_cast<int>(rs.cfg.engine);

                            if (avail.size() <= 1) {
                                // 单引擎（或无引擎）→ 徽章显示当前引擎名，不再铺开分段。
                                // 无可用引擎时回退显示当前配置名，避免空徽章。
                                const char* name = (avail.size() == 1)
                                    ? kEngineNames[avail[0]]
                                    : kEngineNames[cur];
                                ui2.text("engine_badge")
                                   .text(std::string("当前引擎：") + name)
                                   .fontSize(font(14.0f)).fontWeight(700)
                                   .color(thAccent)
                                   .horizontalAlign(core::HorizontalAlign::Left).build();
                            } else {
                                // 多引擎 → 仅列出已安装引擎的分段控件。
                                std::vector<std::string> names;
                                names.reserve(avail.size());
                                for (int i : avail) names.push_back(kEngineNames[i]);
                                // 当前引擎在可用列表中的下标（若当前引擎不可用则回退到第一个）
                                int selIdx = 0;
                                for (size_t k = 0; k < avail.size(); ++k) {
                                    if (avail[k] == cur) { selIdx = static_cast<int>(k); break; }
                                }
                                auto segEngine = components::segmented(ui2, "seg_engine");
                                segEngine.items(names).selected(selIdx)
                                          .size(inW, 38.0f).fontSize(font(13.0f)).theme(th);
                                segEngine.onChange([&st, avail](int idx) {
                                    // 把分段下标映射回真实 EngineType
                                    if (idx < 0 || idx >= (int)avail.size()) return;
                                    const int real = avail[idx];
                                    std::lock_guard<std::mutex> lock(g_stateMtx);
                                    st.cfg.engine = static_cast<ocr_qf::EngineType>(real);
                                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                    app::requestUpdate();
                                });
                                segEngine.build();
                            }

                            auto segTrans = components::segmented(ui2, "seg_trans");
                            segTrans.items({"mymemory", "onlineapi", "localhttp", "llamacpp"})
                                     .selected(static_cast<int>(st.cfg.translate_backend))
                                     .size(inW, 38.0f).fontSize(font(13.0f)).theme(th);
                            segTrans.onChange([&st](int idx) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(idx);
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            segTrans.build();

                            addInput("input_src_lang", "源语言", st.cfg.source_lang,
                                    "auto 表示自动检测，也可填写 zh-CN / en 等");
                            addInput("input_target_lang", "目标语言", st.cfg.target_lang,
                                    "如 zh-CN，目标语言的 BCP-47 代码");
                        });

                        // ── 卡片 2：执行 ──
                        addCard("card_run", "截图选项", [&]() {
                            // 三个按钮各自直接触发对应输入源流程（runFlow）。
                            // 输入按钮统一用中性色（surface，theme(th,false)），
                            // 与下方蓝色（primary）复制按钮形成视觉对比。
                            auto btnShot = components::button(ui2, "btn_shot");
                            btnShot.icon(0xF061).text("截图")
                                   .size(inW, 48.0f).fontSize(font(16.0f)).theme(th, false);
                            btnShot.onClick([&st]() { runFlow(st, 0); });
                            btnShot.build();

                            auto btnPasteImg = components::button(ui2, "btn_paste_img");
                            btnPasteImg.icon(0xF03E).text("粘贴")
                                   .size(inW, 48.0f).fontSize(font(16.0f)).theme(th, false);
                            btnPasteImg.onClick([&st]() { runFlow(st, 1); });
                            btnPasteImg.build();

                            auto btnPasteText = components::button(ui2, "btn_paste_text");
                            btnPasteText.icon(0xF0F6).text("粘贴")
                                   .size(inW, 48.0f).fontSize(font(16.0f)).theme(th, false);
                            btnPasteText.onClick([&st]() { runFlow(st, 2); });
                            btnPasteText.build();

                            hint("hint_rec", "截图：弹出全屏选择层，左键单击取窗口/元素或长按拖拽框选，Esc/右键取消。粘贴：读取剪贴板中的图片/文字。");
                        });

                        // ── 需审核标志：OCR 平均可信度低于阈值、或存在疑似 l/1 混淆块。
                        //    仅用于结果卡片顶部警示横幅（概览提示）；原文与磁贴不再整体变色，
                        //    问题定位由原文中「按块着色」的警示黄段承担。
                        const bool needReview = rs.hasConfidence && (rs.lowConfidence || rs.lOneSuspect);

                        // ── 卡片 3：结果 ──
                        addCard("card_result", "识别结果", [&]() {
                            // ── 需审核警示横幅：置顶黄色提示，提醒用户结果可靠性不足、需人工审核。
                            //    文案与实际标黄范围对齐：仅当存在具体可疑块时才提示「已标黄」。
                            if (needReview) {
                                // 是否存在具体问题块（块级低置信度或 l/1 嫌疑）
                                bool hasBlockIssue = false;
                                if (rs.hasConfidence && !rs.segs.empty()) {
                                    for (const auto& b : rs.blocks)
                                        if (b.confidence < kBlockLowConfidenceThreshold ||
                                            ocr_qf::looksLikeOneForEll(b.text)) { hasBlockIssue = true; break; }
                                }
                                char warnBuf[112];
                                if (rs.lOneSuspect && !rs.lowConfidence) {
                                    std::snprintf(warnBuf, sizeof(warnBuf),
                                                  "⚠ 检测到疑似 l/1 混淆（如 1 误识为 l），问题处已标黄，建议人工核对");
                                } else if (rs.lOneSuspect && rs.lowConfidence) {
                                    std::snprintf(warnBuf, sizeof(warnBuf),
                                                  "⚠ 可信度较低（%.0f%%）且疑似 l/1 混淆，问题处已标黄，建议人工核对",
                                                  rs.confidence * 100.0);
                                } else if (hasBlockIssue) {
                                    std::snprintf(warnBuf, sizeof(warnBuf),
                                                  "⚠ 部分行可信度较低，问题行已标黄，建议人工核对");
                                } else {
                                    std::snprintf(warnBuf, sizeof(warnBuf),
                                                  "⚠ 识别可信度较低（%.0f%%），结果可能有误，建议人工核对",
                                                  rs.confidence * 100.0);
                                }
                                ui2.stack("warn_conf_row").width(inW).height(34.0f)
                                   .content([&] {
                                    // 底色垫底（rect 填满），文字叠放其上居中
                                    ui2.rect("warn_conf_bg")
                                       .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                                       .color(components::theme::withAlpha(thWarn, 0.16f))
                                       .radius(8.0f).build();
                                    ui2.text("warn_conf_txt")
                                       .text(warnBuf).fontSize(font(13.0f)).fontWeight(700)
                                       .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                                       .wrap(true)
                                       .color(thWarn)
                                       .horizontalAlign(core::HorizontalAlign::Center)
                                       .verticalAlign(core::VerticalAlign::Center).build();
                                }).build();
                            }

                            // 复制按钮放在卡片最上方，避免 OCR/译文很长时按钮被推到底部、需要滚动很久才能点到。
                            // 两个按钮水平并排（row），节省垂直空间。
                            // 用主题强调色（primary，蓝色）区别于「截图选项」的中性输入按钮。
                            const float btnGap = 8.0f;
                            const float halfW = (inW - btnGap) / 2.0f;

                            ui2.row("btn_copy_row").width(inW).gap(btnGap)
                               .content([&] {
                                auto btnCopyOcr = components::button(ui2, "btn_copy_ocr");
                                btnCopyOcr.icon(0xF0C5).text("复制OCR内容")
                                       .size(halfW, 38.0f).fontSize(font(14.0f)).theme(th, true);
                                btnCopyOcr.onClick([&st]() {
                                    std::string text;
                                    {
                                        std::lock_guard<std::mutex> lock(g_stateMtx);
                                        text = st.originalText;
                                    }
                                    if (!text.empty()) {
                                        setClipboardText(text);
                                        std::lock_guard<std::mutex> lock(g_stateMtx);
                                        st.status = "OCR 内容已复制到剪贴板";
                                        app::requestUpdate();
                                    }
                                });
                                btnCopyOcr.build();

                                auto btnCopyTrans = components::button(ui2, "btn_copy_trans");
                                btnCopyTrans.icon(0xF0C5).text("复制翻译")
                                       .size(halfW, 38.0f).fontSize(font(14.0f)).theme(th, true);
                                btnCopyTrans.onClick([&st]() {
                                    std::string text;
                                    {
                                        std::lock_guard<std::mutex> lock(g_stateMtx);
                                        text = st.translatedText;
                                    }
                                    if (!text.empty()) {
                                        setClipboardText(text);
                                        std::lock_guard<std::mutex> lock(g_stateMtx);
                                        st.status = "译文已复制到剪贴板";
                                        app::requestUpdate();
                                    }
                                });
                                btnCopyTrans.build();
                            }).build();

                            ui2.text("lbl_orig").text("── 原文 ──").fontSize(font(12.0f))
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            // ── 原文渲染：仅对「问题块」段着警示黄，其余段保持正常色 ──
                            // 问题块判定（与顶部横幅同源）：
                            //   · 块级低置信度：单块 confidence < kBlockLowConfidenceThreshold
                            //   · l/1 混淆嫌疑：块文本含「字母间 1」（如 fu1Text）
                            // 无分段信息（剪贴板文字/旧数据）或无可疑块时，原文整体正常色。
                            auto blockIsSuspicious = [&](const ocr_qf::OcrBlock& b) {
                                return b.confidence < kBlockLowConfidenceThreshold ||
                                       ocr_qf::looksLikeOneForEll(b.text);
                            };
                            const bool hasSegs = rs.hasConfidence && !rs.segs.empty() &&
                                                 rs.segs.size() == rs.blocks.size();
                            bool anySuspicious = false;
                            if (hasSegs) {
                                for (size_t i = 0; i < rs.segs.size(); ++i) {
                                    const int bi = rs.segs[i].blockIndex;
                                    if (bi >= 0 && bi < static_cast<int>(rs.blocks.size()) &&
                                        blockIsSuspicious(rs.blocks[bi])) { anySuspicious = true; break; }
                                }
                            }
                            if (rs.originalText.empty()) {
                                ui2.text("txt_orig").text("(无)")
                                   .fontSize(font(13.0f)).width(core::SizeValue::fill())
                                   .maxLines(0).wrap(true).color(th.text).build();
                            } else if (hasSegs && anySuspicious) {
                                // 按块分段渲染：问题块段警示黄，正常块段正常色。
                                // 段内换行（\n）保留在段文本里，视觉上与整体渲染一致。
                                ui2.column("orig_segs").width(core::SizeValue::fill()).gap(0.0f)
                                   .content([&] {
                                    for (size_t i = 0; i < rs.segs.size(); ++i) {
                                        const int bi = rs.segs[i].blockIndex;
                                        const bool suspect = bi >= 0 &&
                                            bi < static_cast<int>(rs.blocks.size()) &&
                                            blockIsSuspicious(rs.blocks[bi]);
                                        ui2.text("orig_seg_" + std::to_string(i))
                                           .text(rs.segs[i].text)
                                           .fontSize(font(13.0f))
                                           .width(core::SizeValue::fill())
                                           .maxLines(0).wrap(true)
                                           .color(suspect ? thWarn : th.text).build();
                                    }
                                }).build();
                            } else {
                                // 无可疑块（或无分段信息）：整体正常色，不做任何变色
                                ui2.text("txt_orig")
                                   .text(rs.originalText)
                                   .fontSize(font(13.0f)).width(core::SizeValue::fill())
                                   .maxLines(0).wrap(true).color(th.text).build();
                            }

                            ui2.text("lbl_trans").text("── 译文 ──").fontSize(font(12.0f))
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            ui2.text("txt_trans")
                               .text(rs.translatedText.empty() ? "(无)" : rs.translatedText)
                               .fontSize(font(13.0f)).width(core::SizeValue::fill())
                               .maxLines(0).wrap(true).color(th.text).build();
                        });

                        // ── 卡片 4：性能指标（2×2 磁贴）──
                        addCard("card_metrics", "性能指标", [&]() {
                            const float gap = 10.0f;
                            const float third = (inW - 2.0f * gap) / 3.0f;
                            // valueColorOverride：非空则用它渲染数值（如低可信度用警示黄），
                            // 否则按 emphasize 决定（强调=白字，普通=蓝强调字）。
                            auto tile = [&](const std::string& id, const char* label,
                                            const std::string& value, bool emphasize,
                                            const core::Color* valueColorOverride = nullptr) {
                                auto t = ui2.stack(id)
                                    .width(third).height(52.0f);
                                t.content([&] {
                                    ui2.rect(id + ".bg")
                                       .size(core::SizeValue::fill(), core::SizeValue::fill())
                                       .color(emphasize ? th.primary : th.surface)
                                       .radius(8.0f).build();
                                    ui2.column(id + ".col")
                                       .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                                       .gap(2.0f).align(core::Align::CENTER, core::Align::CENTER)
                                       .content([&] {
                                        ui2.text(id + ".label")
                                           .text(label).fontSize(font(11.0f))
                                           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                                           .color(components::theme::withOpacity(th.text, 0.72f))
                                           .horizontalAlign(core::HorizontalAlign::Center).build();
                                        const core::Color valColor = valueColorOverride
                                            ? *valueColorOverride
                                            : (emphasize ? th.text : thAccent);
                                        ui2.text(id + ".value")
                                           .text(value).fontSize(font(15.0f)).fontWeight(700)
                                           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                                           .color(valColor)
                                           .horizontalAlign(core::HorizontalAlign::Center).build();
                                    });
                                });
                                t.build();
                            };
                            ui2.row("mgrid").width(inW).gap(gap).alignItems(core::Align::CENTER)
                               .content([&] {
                                ui2.column("mcol_1").width(third).gap(gap)
                                   .alignItems(core::Align::CENTER).content([&] {
                                        tile("m_start", "引擎启动", fmtMs(rs.engineStartMs), false);
                                        // 可信度磁贴保持正常样式（不再整体变色）：
                                        // 问题定位靠原文中按块着色的警示黄段，磁贴只作数值展示。
                                        tile("m_conf", "可信度", fmtConfidence(rs), false);
                                    });
                                ui2.column("mcol_2").width(third).gap(gap)
                                   .alignItems(core::Align::CENTER).content([&] {
                                        tile("m_ocr", "OCR 耗时", fmtMs(rs.ocrMs), false);
                                        tile("m_trans", "翻译耗时", fmtMs(rs.translateMs), false);
                                    });
                                ui2.column("mcol_3").width(third).gap(gap)
                                   .alignItems(core::Align::CENTER).content([&] {
                                        tile("m_stop", "引擎关闭", fmtMs(rs.engineStopMs), false);
                                        tile("m_total", "总耗时", fmtMs(rs.totalMs), true);
                                    });
                            });
                        });
                    } else if (rs.currentTab == 1) {
                        // ── 设置页：按界面 / AI / 路径 / 翻译分组 ──
                        hint("hint_settings", "所有修改自动保存到 config.ini，下次启动自动恢复。");

                        addCard("card_ui", "界面", [&]() {
                            char fsLabel[48];
                            std::snprintf(fsLabel, sizeof(fsLabel), "当前字号：%g px（应用于全界面文本）",
                                          rs.cfg.font_size);
                            ui2.text("fontsize_label").text(fsLabel).fontSize(font(12.0f))
                               .width(core::SizeValue::fill()).wrap(true)
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            auto fsSlider = components::slider(ui2, "slider_fontsize");
                            fsSlider.value(rs.cfg.font_size)
                                    .range(10.0f, 40.0f)
                                    .step(1.0f)
                                    .size(inW, 28.0f).theme(th);
                            fsSlider.onChange([&st](float v) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.font_size = v;
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            fsSlider.build();

                            // ── 识别成功提示弹窗配置 ──
                            char toastDurLabel[64];
                            std::snprintf(toastDurLabel, sizeof(toastDurLabel),
                                          "提示弹窗持续时长：%g 秒（最小 0.5 秒，0 = 不弹）", rs.cfg.toast_duration_sec);
                            ui2.text("toast_dur_label").text(toastDurLabel).fontSize(font(12.0f))
                               .width(core::SizeValue::fill()).wrap(true)
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            auto toastDurSlider = components::slider(ui2, "slider_toast_dur");
                            toastDurSlider.value(rs.cfg.toast_duration_sec)
                                    .range(0.0f, 10.0f)
                                    .step(0.5f)
                                    .size(inW, 28.0f).theme(th);
                            toastDurSlider.onChange([&st](float v) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.toast_duration_sec = v;
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            toastDurSlider.build();

                            char toastFs1Label[64];
                            std::snprintf(toastFs1Label, sizeof(toastFs1Label),
                                          "提示弹窗第一行字号：%g px（已复制提示）", rs.cfg.toast_font_size_line1);
                            ui2.text("toast_fs1_label").text(toastFs1Label).fontSize(font(12.0f))
                               .width(core::SizeValue::fill()).wrap(true)
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            auto toastFs1Slider = components::slider(ui2, "slider_toast_fs1");
                            toastFs1Slider.value(rs.cfg.toast_font_size_line1)
                                    .range(8.0f, 48.0f)
                                    .step(1.0f)
                                    .size(inW, 28.0f).theme(th);
                            toastFs1Slider.onChange([&st](float v) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.toast_font_size_line1 = v;
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            toastFs1Slider.build();

                            char toastFsLabel[64];
                            std::snprintf(toastFsLabel, sizeof(toastFsLabel),
                                          "提示弹窗第二行字号：%g px（识别文本）", rs.cfg.toast_font_size);
                            ui2.text("toast_fs_label").text(toastFsLabel).fontSize(font(12.0f))
                               .width(core::SizeValue::fill()).wrap(true)
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            auto toastFsSlider = components::slider(ui2, "slider_toast_fs");
                            toastFsSlider.value(rs.cfg.toast_font_size)
                                    .range(8.0f, 48.0f)
                                    .step(1.0f)
                                    .size(inW, 28.0f).theme(th);
                            toastFsSlider.onChange([&st](float v) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.toast_font_size = v;
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            toastFsSlider.build();

                            // ── 关闭时最小化到系统托盘 ──
                            // 开启：点窗口「X」缩进托盘（驻留通知区域），仅托盘右键「退出」才真正退出；
                            // 关闭：点「X」直接退出。注意：SDK 在启动时读取该值决定是否创建托盘，
                            // 因此改动在「下次启动」生效（本提示让用户知悉）。
                            addCheckboxWithTip("chk_tray_on_close", "关闭时最小化到系统托盘", st.cfg.tray_on_close,
                                [&st](bool on) {
                                    std::lock_guard<std::mutex> lock(g_stateMtx);
                                    st.cfg.tray_on_close = on;
                                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                    app::requestUpdate();
                                },
                                "开启后点「X」缩进托盘驻留，仅托盘右键「退出」才退出；开关在下次启动时生效。");
                        });

                        // AI 识别卡：始终显示（不再以「URL 已配置」为显示前提）。
                        // 旧逻辑用 engineAvailable(AI)（即 ai_api_url 非空）做门槛，会形成死循环：
                        // URL 为空 → 卡片隐藏 → 没地方填 URL → AI 永远不可用。
                        // 改为常显，默认空值，用户可主动配置；配好 URL 后 AI 引擎才进入识别页引擎列表。
                        addCard("card_ai", "AI 识别", [&]() {
                            auto segAi = components::segmented(ui2, "seg_ai_provider");
                            // 5 个分段，长标签（OpenAiCompatible）在大字号下会互相重叠：
                            // 用简短名 "OpenAI" 并把字号基数降到 11，保证大字号下不溢出。
                            segAi.items({"OpenAI", "Doubao", "Kimi", "Zhipu", "Ollama"})
                                  .selected(static_cast<int>(st.cfg.ai_provider))
                                  .size(inW, 38.0f).fontSize(font(11.0f)).theme(th);
                            segAi.onChange([&st](int idx) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.ai_provider = static_cast<ocr_qf::AiProvider>(idx);
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            segAi.build();
                            addInput("set_ai_url", "AI API URL", st.cfg.ai_api_url,
                                    "OpenAI 兼容 vision 接口地址（如 http://127.0.0.1:11434/v1/chat/completions）。填写后 AI 引擎才会出现在识别页引擎列表。");
                            addInput("set_ai_key", "AI API Key", st.cfg.ai_api_key,
                                    "可选。本地服务（如 Ollama）通常留空；云端 API 填对应的密钥。");
                            addInput("set_ai_model", "AI 模型名", st.cfg.ai_model,
                                    "视觉模型名称（如 qwen2.5-vl、gpt-4o、glm-4v 等）。");
                        });

                        // 引擎路径卡：只列出「已安装引擎」的路径项。
                        // 主 zip 仅自带 onnx → 只剩 2 个输入框（onnx 模型目录 + onnxruntime.dll），
                        // 未下载的 tiny/paddle 路径不再显示。
                        // 用局部计数判断是否至少有一个引擎可用，避免空卡片。
                        const bool anyEngine = engineAvailable(rs.cfg, ocr_qf::EngineType::Tiny)
                                            || engineAvailable(rs.cfg, ocr_qf::EngineType::Paddle)
                                            || engineAvailable(rs.cfg, ocr_qf::EngineType::Onnx);
                        if (anyEngine) {
                            addCard("card_paths", "引擎路径", [&]() {
                                if (engineAvailable(rs.cfg, ocr_qf::EngineType::Tiny)) {
                                    addInput("set_venv", "Python 解释器 / 轻量运行时", st.cfg.venv_python);
                                    addInput("set_tiny_worker", "tiny worker 脚本", st.cfg.tiny_worker);
                                    addInput("set_tiny_model", "tiny 模型目录", st.cfg.tiny_model_dir);
                                }
                                if (engineAvailable(rs.cfg, ocr_qf::EngineType::Paddle)) {
                                    addInput("set_paddle_exe", "PaddleOCR-json.exe", st.cfg.paddle_exe);
                                    addInput("set_paddle_model", "PaddleOCR 模型目录", st.cfg.paddle_model_dir);
                                }
                                if (engineAvailable(rs.cfg, ocr_qf::EngineType::Onnx)) {
                                    addInput("set_onnx_model", "onnx 模型目录（det/rec）", st.cfg.onnx_model_dir);
                                    addInput("set_onnx_runtime", "onnxruntime.dll 路径", st.cfg.onnx_runtime,
                                            "留空则自动探测系统路径");

                                    // ── 分块检测（det tiling）──
                                    // 大图按块分别过 det 再跨块去重，绕开 960px 缩放上限，
                                    // 提升整屏/大图场景的小字检出率。默认关闭（0）。
                                    addCheckboxWithTip("chk_det_tile", "大图分块检测（onnx）",
                                        st.cfg.det_tile_size > 0,
                                        [&st](bool on) {
                                            std::lock_guard<std::mutex> lock(g_stateMtx);
                                            // 开 → 恢复推荐默认 512；关 → 0（整图检测）
                                            st.cfg.det_tile_size = on ? 512 : 0;
                                            ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                            app::requestUpdate();
                                        },
                                        "开启后，宽或高超过 1200px 的图按块分别检测再合并，"
                                        "小字更准但耗时增加；仅 onnx 引擎生效。");

                                    // 块大小输入：int 语义，手动构造输入框（addInput 绑定的是 string&）。
                                    // onChange 解析 + 钳制 64~4096 后写 st.cfg；非法输入不写入。
                                    // ⓘ 浮层必须包在列容器内（相对列原点定位），与 addInput 带 tip 的写法一致。
                                    ui2.column("set_det_tile_size.wrap").width(inW).gap(8.0f)
                                       .content([&] {
                                        ui2.text("set_det_tile_size.label")
                                           .text("分块块大小（px）").fontSize(font(12.0f))
                                           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                                           .color(components::theme::withOpacity(th.text, 0.72f))
                                           .horizontalAlign(core::HorizontalAlign::Left).build();
                                        auto tileIn = components::input(ui2, "set_det_tile_size");
                                        {
                                            char tileBuf[16];
                                            std::snprintf(tileBuf, sizeof(tileBuf), "%d", st.cfg.det_tile_size);
                                            tileIn.size(inW, 34.0f).fontSize(font(13.0f))
                                                  .value(tileBuf).placeholder("512").theme(th);
                                        }
                                        tileIn.onChange([&st](const std::string& v) {
                                            std::lock_guard<std::mutex> lock(g_stateMtx);
                                            try {
                                                int parsed = std::stoi(v);
                                                // 钳制到引擎支持的 64~4096（0 保留为「关闭」语义）
                                                if (parsed == 0) st.cfg.det_tile_size = 0;
                                                else st.cfg.det_tile_size = std::max(64, std::min(4096, parsed));
                                            } catch (...) {
                                                // 非法输入：不改动配置
                                            }
                                            ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                            app::requestUpdate();
                                        });
                                        tileIn.build();
                                        addInfo("set_det_tile_size",
                                                "推荐 512。范围 64~4096，超范围自动钳制；0 = 关闭分块。改动后下次识别生效。",
                                                16.0f, 16.0f);
                                       })
                                       .build();
                                }
                            });
                        }

                        addCard("card_translate", "翻译参数", [&]() {
                            addCheckboxWithTip("chk_auto_copy", "识别后自动复制", st.cfg.auto_copy,
                                [&st](bool on) {
                                    std::lock_guard<std::mutex> lock(g_stateMtx);
                                    st.cfg.auto_copy = on;
                                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                    app::requestUpdate();
                                },
                                "识别完成后自动复制到剪贴板：翻译有效则复制译文，否则复制原文。");
                            addCheckboxWithTip("chk_translate", "执行翻译", st.cfg.enable_translate,
                                [&st](bool on) {
                                    std::lock_guard<std::mutex> lock(g_stateMtx);
                                    st.cfg.enable_translate = on;
                                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                    app::requestUpdate();
                                },
                                "关闭后只输出识别结果，不进行翻译。");
                            // 翻译参数卡：只列出「当前翻译后端」相关字段，减少无关输入。
                            // 四个后端各自只暴露自己的必填项，避免一次性铺开 6 个字段。
                            switch (rs.cfg.translate_backend) {
                                case ocr_qf::TranslateBackend::MyMemory:
                                    addInput("set_myemail", "MyMemory 邮箱（可选）", st.cfg.mymemory_email);
                                    break;
                                case ocr_qf::TranslateBackend::OnlineApi:
                                    addInput("set_online_url", "在线 API URL", st.cfg.online_api_url);
                                    addInput("set_online_key", "在线 API Key", st.cfg.online_api_key);
                                    break;
                                case ocr_qf::TranslateBackend::LocalHttp:
                                    addInput("set_local_url", "本地 HTTP URL", st.cfg.local_http_url);
                                    addInput("set_local_model", "本地 HTTP 模型名", st.cfg.local_http_model);
                                    break;
                                case ocr_qf::TranslateBackend::LlamaCpp:
                                    addInput("set_llama_exe", "llama.cpp 可执行文件", st.cfg.llamacpp_exe);
                                    addInput("set_llama_model", "llama.cpp GGUF 模型", st.cfg.llamacpp_model);
                                    break;
                            }
                        });
                    } else {
                        // ══════ 外部入口页：CLI / HTTP / DLL 开关 + 服务地址 + 自动检测 ══════
                        hint("hint_external",
                             "三种外部集成的开启/关闭。开关写入 config.ini，统一入口 OCR_qf.exe 与 DLL 会读取并遵守；"
                             "状态为自动检测结果（产物是否存在、HTTP 服务是否在运行）。"
                             "HTTP 服务的端口与绑定地址可在此修改，避免端口冲突；修改后需重启 HTTP 服务生效。");

                        // 渲染时实时检测一次外部入口状态（进程枚举 + 文件存在性）
                        const ExternalStatus ext = detectExternal();

                        // 外部入口输入框：与设置页 addInput 相同，但额外 requestUpdate
                        // 让「当前地址」状态行立即刷新
                        auto extInput = [&](const char* id, const char* label, std::string& field, const char* tip = "") {
                            auto buildPair = [&]() {
                                ui2.text(std::string(id) + ".label")
                                    .text(label).fontSize(font(12.0f))
                                    .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                                    .color(components::theme::withOpacity(th.text, 0.72f))
                                    .horizontalAlign(core::HorizontalAlign::Left).build();
                                auto in = components::input(ui2, id);
                                in.size(inW, 34.0f).fontSize(font(13.0f))
                                  .value(field).placeholder(label).theme(th);
                                in.onChange([&st, &field](const std::string& v) {
                                    {
                                        std::lock_guard<std::mutex> lock(g_stateMtx);
                                        field = v;
                                        ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                    }
                                    app::requestUpdate();
                                });
                                in.build();
                            };
                            if (tip && tip[0]) {
                                ui2.column(std::string(id) + ".wrap").width(inW).gap(8.0f)
                                    .content([&] {
                                        buildPair();
                                        addInfo(id, tip, 16.0f, 16.0f);
                                    })
                                    .build();
                            } else {
                                buildPair();
                            }
                        };

                        auto extCard = [&](const char* id, const char* title,
                                           bool enabled, const std::string& statusText,
                                           std::function<void(bool)> onToggle,
                                           std::function<void()> extra) {
                            addCard(id, title, [&]() {
                                ui2.text(std::string(id) + ".status")
                                   .text(statusText).fontSize(font(12.0f))
                                   .width(core::SizeValue::fill()).wrap(true)
                                   .color(components::theme::withOpacity(th.text, 0.78f)).build();
                                auto chk = components::checkbox(ui2, std::string(id) + ".chk");
                                chk.text(enabled ? "已开启（点击关闭）" : "已关闭（点击开启）")
                                   .checked(enabled)
                                   .size(inW, 32.0f).fontSize(font(13.0f)).theme(th);
                                chk.onChange([&st, onToggle](bool on) {
                                    {
                                        std::lock_guard<std::mutex> lock(g_stateMtx);
                                        onToggle(on);
                                        ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                    }
                                    app::requestUpdate();
                                });
                                chk.build();
                                extra();
                            });
                        };

                        extCard("ext_cli", "CLI 命令行工具",
                                st.cfg.external_cli,
                                std::string("产物 ocr_qf_cli.exe：")
                                    + (ext.cliFile ? "已就绪" : "缺失（先编译 ocr_qf_cli）")
                                    + "  |  开关：" + (st.cfg.external_cli ? "开启" : "关闭"),
                                [&st](bool on) { st.cfg.external_cli = on; },
                                []() {});

                        extCard("ext_http", "HTTP API 服务",
                                st.cfg.external_http,
                                std::string("产物 ocr_qf_http.exe：")
                                    + (ext.httpFile ? "已就绪" : "缺失（先编译 ocr_qf_http）")
                                    + "  |  服务：" + (ext.httpRunning ? "运行中" : "未运行")
                                    + "  |  当前地址：http://" + st.cfg.external_http_bind
                                    + ":" + st.cfg.external_http_port
                                    + "  |  开关：" + (st.cfg.external_http ? "开启" : "关闭"),
                                [&st](bool on) { st.cfg.external_http = on; },
                                [&st, &extInput]() {
                                    extInput("ext_http_port", "监听端口",
                                              st.cfg.external_http_port,
                                              "范围 1-65535，默认 8080；修改后需重启 HTTP 服务生效");
                                    extInput("ext_http_bind", "绑定地址",
                                              st.cfg.external_http_bind,
                                              "默认 127.0.0.1（仅本机）；修改后需重启 HTTP 服务生效");
                                });

                        extCard("ext_dll", "DLL 动态链接库",
                                st.cfg.external_dll,
                                std::string("产物 ocr_qf_api.dll：")
                                    + (ext.dllFile ? "已就绪" : "缺失（先编译 ocr_qf_api）")
                                    + "  |  开关：" + (st.cfg.external_dll ? "开启" : "关闭"),
                                [&st](bool on) { st.cfg.external_dll = on; },
                                []() {});
                    }
                });
                scroll.build();

                ui.text("status_line")
                   .text(rs.status)
                   .fontSize(font(13.0f))
                   .color(components::theme::withOpacity(th.text, 0.85f))
                   .overflow(core::overflow::Ellipsis)
                   .align(core::Align::CENTER, core::Align::CENTER)
                   .build();
            });
        });
    });
    root.build();
}

} // namespace app
