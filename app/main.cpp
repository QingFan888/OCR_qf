#include "eui_neo.h"
#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "core/types.hpp"
#include "screen_capture.hpp"
#include "diag_log.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

namespace app {

struct AppState {
    std::string status;
    std::string originalText;
    std::string translatedText;
    bool busy = false;
    int inputSource = 0;
    int currentTab = 0; // 0=识别, 1=设置（侧边栏导航选中项）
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
    bool translationOk = false; // 本次运行翻译是否成功（用于「识别后自动复制」选择复制内容）
};

namespace {

const char* kEngineNames[] = {"tiny", "paddle", "ai"};
const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};
const char* kSourceNames[] = {"截图", "剪贴板图", "剪贴板文字"};
const char* kAiProviderNames[] = {"OpenAiCompatible", "Doubao", "Kimi", "Zhipu", "Ollama"};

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

void loadConfig(AppState& st) {
    const std::string base = exeDir();
    ocr_qf::AppConfig cfg;
    if (!ocr_qf::loadConfig(base + "config.ini", cfg)) {
        cfg = ocr_qf::defaultConfig();
        cfg.tiny_worker = "engines/tiny_worker/worker.py";
        cfg.tiny_model_dir = "assets/models/PP-OCRv6_tiny";
        cfg.paddle_exe = "engines/paddle/PaddleOCR-json.exe";
        cfg.paddle_model_dir = "engines/paddle/models";
        cfg.venv_python = "runtime/python/Scripts/python.exe";
    }

    // 内置轻量运行时优先，外部 3GB venv 作为兼容回退。
    const std::string bundledPython = base + "runtime/python/Scripts/python.exe";
    cfg.venv_python = exists(bundledPython)
        ? bundledPython
        : "E:/Functional/ppocr_venv/Scripts/python.exe";

    cfg.venv_python = resolvePath(base, cfg.venv_python);
    cfg.tiny_worker = resolvePath(base, cfg.tiny_worker);
    cfg.tiny_model_dir = resolvePath(base, cfg.tiny_model_dir);
    cfg.paddle_exe = resolvePath(base, cfg.paddle_exe);
    cfg.paddle_model_dir = resolvePath(base, cfg.paddle_model_dir);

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
                    diag::log("doWork: shot EMPTY -> 截图被取消/未选中区域");
                    status = "错误：截图被取消或未选中区域";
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
            const int idx = static_cast<int>(cfg.engine);
            const std::string modelPath =
                (idx == static_cast<int>(ocr_qf::EngineType::Tiny)) ? cfg.tiny_model_dir
                                                                     : cfg.paddle_model_dir;
            const std::string pythonPath = cfg.venv_python;
            const bool sameEngine = (g_engine != nullptr) && (g_engineIdx == idx)
                                    && (g_engineModel == modelPath) && (g_enginePython == pythonPath);

            diag::log("doWork: sameEngine=" + std::to_string(sameEngine ? 1 : 0) + " engineIdx=" + std::to_string(idx));
            if (!sameEngine) {
                // 引擎类型/模型/解释器变化：先关闭旧引擎（计时），再创建并启动新引擎
                if (g_engine) {
                    const auto tStop0 = std::chrono::steady_clock::now();
                    g_engine->stop();
                    engineStopMs += std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - tStop0).count();
                }
                g_engine = ocr_qf::createOcrEngine(cfg);
                const auto tStart = std::chrono::steady_clock::now();
                if (!g_engine->start(cfg)) {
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
            originalText = r.fullText();
            blocks = r.blocks;
            // 可信度：各识别块置信度的算术平均
            if (!r.blocks.empty()) {
                double sum = 0.0;
                for (const auto& b : r.blocks) sum += b.confidence;
                confidence = sum / static_cast<double>(r.blocks.size());
                hasConfidence = true;
            }
        } else {
            originalText = txt;
            // 剪贴板文字输入无识别块，无可信度
            hasConfidence = false;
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
        if (cfg.auto_copy && !originalText.empty()) {
            const bool useTranslation = cfg.enable_translate && translationOk;
            const std::string& copyText = useTranslation ? translatedText : originalText;
            setClipboardText(copyText);
            status += std::string(" | 已自动复制") + (useTranslation ? "（译文）" : "（原文）");
            diag::log(std::string("auto_copy: copied ") + (useTranslation ? "translation" : "original") + " len=" + std::to_string(copyText.size()));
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
    static DslAppConfig cfg;
    cfg.title("OCR QF");
    cfg.windowSize(900, 640);
    cfg.centerWindow();
    cfg.fonts("assets/YouSheBiaoTiHei-2.ttf", "assets/Font Awesome 7 Free-Solid-900.otf");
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
                           .icon(0xF002).fontSize(font(18.0f)).color(th.primary).build();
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
                });
            });

            // ══════ 右侧内容区 ══════
            ui.column("main")
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .padding(MAIN_PAD).gap(12.0f)
               .content([&] {
                const char* pageTitle = rs.currentTab == 0 ? "识别工作台" : "设置";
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
                                    .color(th.primary)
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
                    auto addInput = [&](const char* id, const char* label, std::string& field) {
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

                    if (rs.currentTab == 0) {
                        // ── 卡片 1：识别配置 ──
                        addCard("card_config", "识别配置", [&]() {
                            auto segEngine = components::segmented(ui2, "seg_engine");
                            segEngine.items({"tiny", "paddle", "ai"})
                                      .selected(static_cast<int>(st.cfg.engine))
                                      .size(inW, 38.0f).fontSize(font(13.0f)).theme(th);
                            segEngine.onChange([&st](int idx) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.engine = static_cast<ocr_qf::EngineType>(idx);
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            segEngine.build();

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

                            addInput("input_src_lang", "源语言（auto 表示自动检测）", st.cfg.source_lang);
                            addInput("input_target_lang", "目标语言（如 zh-CN）", st.cfg.target_lang);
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

                        // ── 卡片 3：结果 ──
                        addCard("card_result", "识别结果", [&]() {
                            // 复制按钮放在卡片最上方，避免 OCR/译文很长时按钮被推到底部、需要滚动很久才能点到。
                            // 拆分为两个按钮：复制 OCR 原文 / 复制译文。
                            // 用主题强调色（primary，蓝色）区别于「截图选项」的中性输入按钮。
                            auto btnCopyOcr = components::button(ui2, "btn_copy_ocr");
                            btnCopyOcr.icon(0xF0C5).text("复制OCR内容")
                                   .size(inW, 38.0f).fontSize(font(14.0f)).theme(th, true);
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
                                   .size(inW, 38.0f).fontSize(font(14.0f)).theme(th, true);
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

                            ui2.text("lbl_orig").text("── 原文 ──").fontSize(font(12.0f))
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            ui2.text("txt_orig")
                               .text(rs.originalText.empty() ? "(无)" : rs.originalText)
                               .fontSize(font(13.0f)).width(core::SizeValue::fill())
                               .maxLines(0).wrap(true).color(th.text).build();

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
                            auto tile = [&](const std::string& id, const char* label,
                                            const std::string& value, bool emphasize) {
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
                                        ui2.text(id + ".value")
                                           .text(value).fontSize(font(15.0f)).fontWeight(700)
                                           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                                           .color(emphasize ? th.text : th.primary)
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
                    } else {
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
                        });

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
                            addInput("set_ai_url", "AI API URL", st.cfg.ai_api_url);
                            addInput("set_ai_key", "AI API Key", st.cfg.ai_api_key);
                            addInput("set_ai_model", "AI 模型名", st.cfg.ai_model);
                        });

                        addCard("card_paths", "引擎路径", [&]() {
                            addInput("set_venv", "Python 解释器 / 轻量运行时", st.cfg.venv_python);
                            addInput("set_tiny_worker", "tiny worker 脚本", st.cfg.tiny_worker);
                            addInput("set_tiny_model", "tiny 模型目录", st.cfg.tiny_model_dir);
                            addInput("set_paddle_exe", "PaddleOCR-json.exe", st.cfg.paddle_exe);
                            addInput("set_paddle_model", "PaddleOCR 模型目录", st.cfg.paddle_model_dir);
                        });

                        addCard("card_translate", "翻译参数", [&]() {
                            auto chkAutoCopy = components::checkbox(ui2, "chk_auto_copy");
                            chkAutoCopy.text("识别后自动复制（翻译有效则复制译文，否则复制原文）")
                                .checked(st.cfg.auto_copy)
                                .size(inW, 32.0f).fontSize(font(13.0f)).theme(th);
                            chkAutoCopy.onChange([&st](bool on) {
                                std::lock_guard<std::mutex> lock(g_stateMtx);
                                st.cfg.auto_copy = on;
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            chkAutoCopy.build();
                            auto chkTranslate = components::checkbox(ui2, "chk_translate");
                            chkTranslate.text("执行翻译（关闭后只出识别结果）")
                                .checked(st.cfg.enable_translate)
                                .size(inW, 32.0f).fontSize(font(13.0f)).theme(th);
                            chkTranslate.onChange([&st](bool on) {
                                st.cfg.enable_translate = on;
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            chkTranslate.build();
                            addInput("set_myemail", "MyMemory 邮箱（可选）", st.cfg.mymemory_email);
                            addInput("set_online_url", "在线 API URL", st.cfg.online_api_url);
                            addInput("set_online_key", "在线 API Key", st.cfg.online_api_key);
                            addInput("set_local_url", "本地 HTTP URL", st.cfg.local_http_url);
                            addInput("set_local_model", "本地 HTTP 模型名", st.cfg.local_http_model);
                            addInput("set_llama_exe", "llama.cpp 可执行文件", st.cfg.llamacpp_exe);
                            addInput("set_llama_model", "llama.cpp GGUF 模型", st.cfg.llamacpp_model);
                        });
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
