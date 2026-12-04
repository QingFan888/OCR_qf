#include "eui_neo.h"
#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "core/types.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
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
};

namespace {

const char* kEngineNames[] = {"tiny", "paddle", "ai"};
const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};
const char* kSourceNames[] = {"截图", "剪贴板图", "剪贴板文字"};
const char* kAiProviderNames[] = {"OpenAiCompatible", "Doubao", "Kimi", "Zhipu", "Ollama"};

std::atomic<bool> g_busy{false};
bool g_configLoaded = false;
bool g_refreshStarted = false;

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

std::vector<unsigned char> waitClipBmp(DWORD timeoutMs) {
    const DWORD t0 = GetTickCount();
    for (;;) {
        std::vector<unsigned char> bmp = clipBmp();
        if (!bmp.empty()) return bmp;
        if (GetTickCount() - t0 > timeoutMs) return {};
        Sleep(200);
    }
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

// 可信度 [0,1] -> 百分比文本
std::string fmtConfidence(const AppState& st) {
    if (!st.hasConfidence) return "—";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%%", st.confidence * 100.0);
    return buf;
}

// 调用系统截图快捷键 Win+Shift+S，用户框选后图片进入剪贴板。
void sendScreenshotHotkey() {
    keybd_event(VK_LWIN, 0, 0, 0);
    keybd_event(VK_SHIFT, 0, 0, 0);
    keybd_event('S', 0, 0, 0);
    keybd_event('S', 0, KEYEVENTF_KEYUP, 0);
    keybd_event(VK_SHIFT, 0, KEYEVENTF_KEYUP, 0);
    keybd_event(VK_LWIN, 0, KEYEVENTF_KEYUP, 0);
}

void doWork(AppState& st) {
    // 把「忙碌标志复位 + 刷新界面」收口，避免任何提前返回把按钮永久锁死。
    auto finish = [&]() {
        g_busy.store(false, std::memory_order_relaxed);
        st.busy = false;
        app::requestUpdate();
    };

    st.busy = true;
    st.originalText.clear();
    st.translatedText.clear();
    st.blocks.clear();
    st.engineStartMs = 0.0;
    st.ocrMs = 0.0;
    st.engineStopMs = 0.0;
    st.translateMs = 0.0;
    st.totalMs = 0.0;
    st.confidence = 0.0;
    st.hasConfidence = false;
    st.status = "处理中...";
    app::requestUpdate();

    try {
        std::vector<unsigned char> img;
        std::string txt;

        switch (st.inputSource) {
            case 0: {
                st.status = "已发送截图快捷键，请在 15 秒内完成框选...";
                app::requestUpdate();
                sendScreenshotHotkey();
                img = waitClipBmp(15000);
                if (img.empty()) {
                    st.status = "错误：未检测到截图，或剪贴板中无图片";
                    finish();
                    return;
                }
                break;
            }
            case 1: {
                img = clipBmp();
                if (img.empty()) {
                    st.status = "错误：剪贴板中无图片 (CF_DIB)";
                    finish();
                    return;
                }
                break;
            }
            case 2: {
                txt = clipText();
                if (txt.empty()) {
                    st.status = "错误：剪贴板中无文字 (CF_UNICODETEXT)";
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
            const int idx = static_cast<int>(st.cfg.engine);
            const std::string modelPath =
                (idx == static_cast<int>(ocr_qf::EngineType::Tiny)) ? st.cfg.tiny_model_dir
                                                                     : st.cfg.paddle_model_dir;
            const std::string pythonPath = st.cfg.venv_python;
            const bool sameEngine = (g_engine != nullptr) && (g_engineIdx == idx)
                                    && (g_engineModel == modelPath) && (g_enginePython == pythonPath);

            if (!sameEngine) {
                // 引擎类型/模型/解释器变化：先关闭旧引擎（计时），再创建并启动新引擎
                if (g_engine) {
                    const auto tStop0 = std::chrono::steady_clock::now();
                    g_engine->stop();
                    st.engineStopMs += std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - tStop0).count();
                }
                g_engine = ocr_qf::createOcrEngine(st.cfg);
                const auto tStart = std::chrono::steady_clock::now();
                if (!g_engine->start(st.cfg)) {
                    st.status = "错误：OCR 引擎启动失败 (" + g_engine->name() + ")";
                    g_engine.reset();
                    g_engineIdx = -1;
                    finish();
                    return;
                }
                st.engineStartMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - tStart).count();
                g_engineIdx = idx;
                g_engineModel = modelPath;
                g_enginePython = pythonPath;
            }

            const auto tOcr = std::chrono::steady_clock::now();
            ocr_qf::OcrResult r = g_engine->recognize(img);
            const auto tOcrEnd = std::chrono::steady_clock::now();
            st.ocrMs = std::chrono::duration<double, std::milli>(tOcrEnd - tOcr).count();
            // 识别完成后不 stop，引擎常驻供下次复用（第二次起引擎启动≈0）。
            if (!r.ok) {
                st.status = "OCR 失败: " + r.error;
                finish();
                return;
            }
            st.originalText = r.fullText();
            st.blocks = r.blocks;
            // 可信度：各识别块置信度的算术平均
            if (!r.blocks.empty()) {
                double sum = 0.0;
                for (const auto& b : r.blocks) sum += b.confidence;
                st.confidence = sum / static_cast<double>(r.blocks.size());
                st.hasConfidence = true;
            }
        } else {
            st.originalText = txt;
            // 剪贴板文字输入无识别块，无可信度
            st.hasConfidence = false;
        }

        if (!st.originalText.empty() && !st.cfg.target_lang.empty() && st.cfg.enable_translate) {
            auto tr = createTranslator(st.cfg);
            if (tr->start(st.cfg)) {
                const auto tTr = std::chrono::steady_clock::now();
                ocr_qf::TranslateResult trRes =
                    tr->translate(st.originalText, st.cfg.source_lang, st.cfg.target_lang);
                const auto tTrEnd = std::chrono::steady_clock::now();
                st.translateMs = std::chrono::duration<double, std::milli>(tTrEnd - tTr).count();
                tr->stop();
                st.translatedText = trRes.ok ? trRes.text : ("翻译失败: " + trRes.error);
            } else {
                st.translatedText = "翻译器启动失败";
            }
        } else if (st.originalText.empty()) {
            st.translatedText = "(无输入)";
        } else if (!st.cfg.enable_translate) {
            st.translatedText = "(已禁用翻译)";
        } else {
            st.translatedText = "(目标语言为空，跳过翻译)";
        }

        const auto tEnd = std::chrono::steady_clock::now();
        st.totalMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

        st.status = std::string("完成 | 引擎:") + kEngineNames[static_cast<int>(st.cfg.engine)]
                  + " | 后端:" + kBackendNames[static_cast<int>(st.cfg.translate_backend)]
                  + " | 源:" + kSourceNames[st.inputSource];
    } catch (const std::exception& e) {
        st.status = std::string("异常: ") + e.what();
    }

    finish();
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
        loadConfig(st);
        g_configLoaded = true;
        startRefreshThread();
    }

    const auto th = components::theme::dark();

    // ── 全局基准字号：所有文本按 13.0 为基准等比缩放 ──
    const float fs = st.cfg.font_size;          // 用户可调基准字号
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
                          .fontSize(font(14.0f)).theme(th, st.currentTab == 0);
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
                const char* pageTitle = st.currentTab == 0 ? "识别工作台" : "设置";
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
                           .color(components::theme::withOpacity(th.text, 0.62f)).build();
                    };
                    auto addInput = [&](const char* id, const char* label, std::string& field) {
                        ui2.text(std::string(id) + ".label")
                            .text(label).fontSize(font(12.0f))
                            .color(components::theme::withOpacity(th.text, 0.72f))
                            .horizontalAlign(core::HorizontalAlign::Left).build();
                        auto in = components::input(ui2, id);
                        in.size(inW, 34.0f).fontSize(font(13.0f))
                          .value(field).placeholder(label).theme(th);
                        in.onChange([&st, &field](const std::string& v) {
                            field = v;
                            ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                        });
                        in.build();
                    };

                    if (st.currentTab == 0) {
                        // ── 卡片 1：识别配置 ──
                        addCard("card_config", "识别配置", [&]() {
                            auto segEngine = components::segmented(ui2, "seg_engine");
                            segEngine.items({"tiny", "paddle", "ai"})
                                      .selected(static_cast<int>(st.cfg.engine))
                                      .size(inW, 38.0f).fontSize(font(13.0f)).theme(th);
                            segEngine.onChange([&st](int idx) {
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
                                st.cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(idx);
                                ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                                app::requestUpdate();
                            });
                            segTrans.build();

                            auto segInput = components::segmented(ui2, "seg_input");
                            segInput.items({"截图", "剪贴板图", "剪贴板文字"})
                                     .selected(st.inputSource)
                                     .size(inW, 38.0f).fontSize(font(13.0f)).theme(th);
                            segInput.onChange([&st](int idx) {
                                st.inputSource = idx;
                                app::requestUpdate();
                            });
                            segInput.build();

                            addInput("input_src_lang", "源语言（auto 表示自动检测）", st.cfg.source_lang);
                            addInput("input_target_lang", "目标语言（如 zh-CN）", st.cfg.target_lang);
                        });

                        // ── 卡片 2：执行 ──
                        addCard("card_run", "执行", [&]() {
                            auto btnShot = components::button(ui2, "btn_shot");
                            btnShot.icon(0xF08E).text("① 截图到剪贴板（Win+Shift+S）")
                                   .size(inW, 40.0f).fontSize(font(15.0f)).theme(th, false);
                            btnShot.onClick([&st]() {
                                sendScreenshotHotkey();
                                st.status = "已发送截图快捷键，框选后点「开始识别并翻译」";
                                app::requestUpdate();
                            });
                            btnShot.build();

                            auto btnStart = components::button(ui2, "btn_start");
                            btnStart.icon(0xF061).text("② 开始识别并翻译")
                                    .size(inW, 48.0f).fontSize(font(16.0f)).theme(th, true);
                            btnStart.onClick([&st]() {
                                if (g_busy.exchange(true, std::memory_order_relaxed)) return;
                                std::thread([](AppState* s) { doWork(*s); }, &st).detach();
                            });
                            btnStart.build();

                            hint("hint_rec", "提示：截图模式会发送 Win+Shift+S；框选完成后再点开始按钮。");
                        });

                        // ── 卡片 3：结果 ──
                        addCard("card_result", "识别结果", [&]() {
                            // 复制按钮放在卡片最上方，避免 OCR/译文很长时按钮被推到底部、需要滚动很久才能点到。
                            // 根据「执行翻译」开关决定复制内容：开启 → 译文，关闭 → 识别原文。
                            auto btnCopy = components::button(ui2, "btn_copy");
                            btnCopy.icon(0xF0C5)
                                   .text(st.cfg.enable_translate ? "复制译文到剪贴板" : "复制识别结果到剪贴板")
                                   .size(inW, 38.0f).fontSize(font(14.0f)).theme(th, false);
                            btnCopy.onClick([&st]() {
                                const std::string& content = st.cfg.enable_translate ? st.translatedText : st.originalText;
                                if (!content.empty()) {
                                    setClipboardText(content);
                                    st.status = st.cfg.enable_translate ? "译文已复制到剪贴板" : "识别结果已复制到剪贴板";
                                    app::requestUpdate();
                                }
                            });
                            btnCopy.build();

                            ui2.text("lbl_orig").text("── 原文 ──").fontSize(font(12.0f))
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            ui2.text("txt_orig")
                               .text(st.originalText.empty() ? "(无)" : st.originalText)
                               .fontSize(font(13.0f)).width(core::SizeValue::fill())
                               .maxLines(0).wrap(true).color(th.text).build();

                            ui2.text("lbl_trans").text("── 译文 ──").fontSize(font(12.0f))
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            ui2.text("txt_trans")
                               .text(st.translatedText.empty() ? "(无)" : st.translatedText)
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
                                           .color(components::theme::withOpacity(th.text, 0.72f))
                                           .horizontalAlign(core::HorizontalAlign::Center).build();
                                        ui2.text(id + ".value")
                                           .text(value).fontSize(font(15.0f)).fontWeight(700)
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
                                        tile("m_start", "引擎启动", fmtMs(st.engineStartMs), false);
                                        tile("m_conf", "可信度", fmtConfidence(st), false);
                                    });
                                ui2.column("mcol_2").width(third).gap(gap)
                                   .alignItems(core::Align::CENTER).content([&] {
                                        tile("m_ocr", "OCR 耗时", fmtMs(st.ocrMs), false);
                                        tile("m_trans", "翻译耗时", fmtMs(st.translateMs), false);
                                    });
                                ui2.column("mcol_3").width(third).gap(gap)
                                   .alignItems(core::Align::CENTER).content([&] {
                                        tile("m_stop", "引擎关闭", fmtMs(st.engineStopMs), false);
                                        tile("m_total", "总耗时", fmtMs(st.totalMs), true);
                                    });
                            });
                        });
                    } else {
                        // ── 设置页：按界面 / AI / 路径 / 翻译分组 ──
                        hint("hint_settings", "所有修改自动保存到 config.ini，下次启动自动恢复。");

                        addCard("card_ui", "界面", [&]() {
                            char fsLabel[48];
                            std::snprintf(fsLabel, sizeof(fsLabel), "当前字号：%g px（应用于全界面文本）",
                                          st.cfg.font_size);
                            ui2.text("fontsize_label").text(fsLabel).fontSize(font(12.0f))
                               .color(components::theme::withOpacity(th.text, 0.72f))
                               .horizontalAlign(core::HorizontalAlign::Left).build();
                            auto fsSlider = components::slider(ui2, "slider_fontsize");
                            fsSlider.value(st.cfg.font_size)
                                    .range(10.0f, 40.0f)
                                    .step(1.0f)
                                    .size(inW, 28.0f).theme(th);
                            fsSlider.onChange([&st](float v) {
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
                   .text(st.status)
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
