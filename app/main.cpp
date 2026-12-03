#include "eui_neo.h"
#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "core/types.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <string>
#include <vector>

#include <windows.h>

namespace app {

struct AppState {
    std::string status;
    std::string originalText;
    std::string translatedText;
    bool busy;
    int inputSource;
    std::vector<ocr_qf::OcrBlock> blocks;
    ocr_qf::AppConfig cfg;
};

static std::atomic<bool> g_busy{false};
static bool g_configLoaded = false;
static bool g_refreshStarted = false;

static std::string exeDir() {
    char buf[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf);
    auto p = s.find_last_of('\\');
    return (p != std::string::npos) ? s.substr(0, p + 1) : std::string();
}

static void loadConfig(AppState& st) {
    std::string path = exeDir() + "config.ini";
    ocr_qf::AppConfig cfg;
    if (!ocr_qf::loadConfig(path, cfg)) {
        cfg = ocr_qf::defaultConfig();
        cfg.venv_python   = "E:/Functional/ppocr_venv/Scripts/python.exe";
        cfg.tiny_worker   = "engines/tiny_worker/worker.py";
        cfg.paddle_exe    = "engines/paddle/PaddleOCR-json.exe";
        cfg.paddle_model_dir = "engines/paddle/models";
    }
    st.cfg = cfg;
    st.busy = false;
    st.inputSource = 0;
    st.status = "就绪 | 引擎:tiny | 后端:mymemory | 源:截图";
}

static void startRefreshThread() {
    if (g_refreshStarted) return;
    g_refreshStarted = true;
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (g_busy.load(std::memory_order_relaxed)) {
                app::requestUpdate();
            }
        }
    }).detach();
}

static std::vector<unsigned char> clipBmp() {
    if (!IsClipboardFormatAvailable(CF_DIB)) return {};
    HANDLE h = GetClipboardData(CF_DIB);
    if (!h) return {};
    const unsigned char* p = static_cast<const unsigned char*>(GlobalLock(h));
    if (!p) { GlobalUnlock(h); return {}; }
    size_t n = GlobalSize(h);
    GlobalUnlock(h);
    std::vector<unsigned char> bmp;
    bmp.reserve(n + 14);
    unsigned int total = static_cast<unsigned int>(n + 14);
    bmp.push_back('B'); bmp.push_back('M');
    bmp.push_back(total & 0xFF);
    bmp.push_back((total >> 8) & 0xFF);
    bmp.push_back((total >> 16) & 0xFF);
    bmp.push_back((total >> 24) & 0xFF);
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);
    bmp.push_back(14); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);
    bmp.insert(bmp.end(), p, p + n);
    return bmp;
}

static std::string clipText() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (!h) return {};
    const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
    if (!p) { GlobalUnlock(h); return {}; }
    size_t len = GlobalSize(h) / sizeof(wchar_t);
    std::wstring w(p, len);
    GlobalUnlock(h);
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                        &utf8[0], n, nullptr, nullptr);
    return utf8;
}

static void doWork(AppState& st) {
    st.busy = true;
    st.status = "处理中...";
    app::requestUpdate();

    try {
        std::vector<unsigned char> img;
        std::string txt;

        switch (st.inputSource) {
            case 0: {
                st.status = "截图模式：请确保剪贴板中已有图片（Win+Shift+S）";
                app::requestUpdate();
                img = clipBmp();
                if (img.empty()) {
                    st.status = "错误：剪贴板中无图片 (CF_DIB)";
                    st.busy = false;
                    app::requestUpdate();
                    return;
                }
                break;
            }
            case 1: {
                img = clipBmp();
                if (img.empty()) {
                    st.status = "错误：剪贴板中无图片 (CF_DIB)";
                    st.busy = false;
                    app::requestUpdate();
                    return;
                }
                break;
            }
            case 2: {
                txt = clipText();
                if (txt.empty()) {
                    st.status = "错误：剪贴板中无文字 (CF_UNICODETEXT)";
                    st.busy = false;
                    app::requestUpdate();
                    return;
                }
                break;
            }
        }

        if (!img.empty()) {
            auto engine = createOcrEngine(st.cfg);
            if (!engine->start(st.cfg)) {
                st.status = "错误：OCR 引擎启动失败 (" + engine->name() + ")";
                st.busy = false;
                app::requestUpdate();
                return;
            }
            ocr_qf::OcrResult r = engine->recognize(img);
            engine->stop();
            if (!r.ok) {
                st.status = "OCR 失败: " + r.error;
                st.busy = false;
                app::requestUpdate();
                return;
            }
            st.originalText = r.fullText();
            st.blocks = r.blocks;
        } else {
            st.originalText = txt;
            st.blocks.clear();
        }

        if (!st.originalText.empty() && !st.cfg.target_lang.empty()) {
            auto tr = createTranslator(st.cfg);
            if (tr->start(st.cfg)) {
                ocr_qf::TranslateResult trRes =
                    tr->translate(st.originalText, st.cfg.source_lang, st.cfg.target_lang);
                tr->stop();
                st.translatedText = trRes.ok ? trRes.text : ("翻译失败: " + trRes.error);
            } else {
                st.translatedText = "翻译器启动失败";
            }
        } else {
            st.translatedText = (st.originalText.empty())
                ? "(无输入)" : "(目标语言为空，跳过翻译)";
        }

        const char* srcNames[] = {"截图", "剪贴板图", "剪贴板文字"};
        st.status = std::string("完成 | ")
                   + std::to_string(static_cast<int>(st.cfg.engine))
                   + " | 后端:" + std::to_string(static_cast<int>(st.cfg.translate_backend))
                   + " | 源:" + srcNames[st.inputSource];
    } catch (const std::exception& e) {
        st.status = std::string("异常: ") + e.what();
    }

    st.busy = false;
    app::requestUpdate();
}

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


    auto root = ui.column().gap(10.0f).padding(16.0f);

    // ── Row 1: OCR engine ──
    auto segEngine = components::segmented(ui, "seg_engine");
    segEngine.items({"tiny", "paddle", "ai"});
    segEngine.selected(static_cast<int>(st.cfg.engine));
    segEngine.onChange([&](int idx) {
        st.cfg.engine = static_cast<ocr_qf::EngineType>(idx);
        ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
        app::requestUpdate();
    });

    // ── Row 2: Translate backend ──
    auto segTrans = components::segmented(ui, "seg_trans");
    segTrans.items({"mymemory", "onlineapi", "localhttp", "llamacpp"});
    segTrans.selected(static_cast<int>(st.cfg.translate_backend));
    segTrans.onChange([&](int idx) {
        st.cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(idx);
        ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
        app::requestUpdate();
    });

    // ── Row 3: Input source ──
    auto segInput = components::segmented(ui, "seg_input");
    segInput.items({"截图", "剪贴板图", "剪贴板文字"});
    segInput.selected(st.inputSource);
    segInput.onChange([&](int idx) {
        st.inputSource = idx;
        app::requestUpdate();
    });

    // ── Target language ──
    auto inTarget = components::input(ui, "input_target");
    inTarget.placeholder("目标语言 (如 zh-CN)");
    inTarget.value(st.cfg.target_lang);
    inTarget.onChange([&](const std::string& v) {
        st.cfg.target_lang = v;
        ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
    });

    // ── Action button ──
    auto btn = components::button(ui, "btn_start");
    btn.text("开始识别并翻译");
    btn.size(screen.width - 32.0f, 44.0f);
    btn.onClick([&]() {
        if (g_busy.exchange(true, std::memory_order_relaxed)) return;
        std::thread([](AppState* s) {
            doWork(*s);
        }, &st).detach();
    });

    // ── Result area (scrollView) ──
    auto scroll = components::scrollView(ui, "scroll_result");
    scroll.size(screen.width - 32.0f, 260.0f);
    scroll.content([&](eui::Ui& ui2, float contentWidth, float) {
        auto col = ui2.column("result_col").gap(8.0f).padding(8.0f).width(contentWidth);
        ui2.text("lbl_orig").text("── 原文 ──").fontSize(15.0f);
        ui2.text("txt_orig").text(st.originalText.empty() ? "(无)" : st.originalText)
            .fontSize(14.0f).maxLines(0).wrap(true);
        ui2.text("lbl_trans").text("── 译文 ──").fontSize(15.0f);
        ui2.text("txt_trans").text(st.translatedText.empty() ? "(无)" : st.translatedText)
            .fontSize(14.0f).maxLines(0).wrap(true);
    });

    // ── Status line ──
    auto status = ui.text("status_line").text(st.status);
    status.overflow(core::overflow::Ellipsis);
    status.align(eui::Align::CENTER, eui::Align::CENTER);
}

} // namespace app
