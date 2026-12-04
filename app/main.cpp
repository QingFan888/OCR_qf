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
    int currentTab = 0; // 0=识别, 1=设置
    std::vector<ocr_qf::OcrBlock> blocks;
    ocr_qf::AppConfig cfg;
    // 上一次运行的耗时与可信度（毫秒 / [0,1]）
    double ocrMs = 0.0;
    double translateMs = 0.0;
    double totalMs = 0.0;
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
    st.ocrMs = 0.0;
    st.translateMs = 0.0;
    st.totalMs = 0.0;
    st.confidence = 0.0;
    st.hasConfidence = false;
    st.status = "处理中...";
    app::requestUpdate();

    const auto tStart = std::chrono::steady_clock::now();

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

        if (!img.empty()) {
            auto engine = createOcrEngine(st.cfg);
            if (!engine->start(st.cfg)) {
                st.status = "错误：OCR 引擎启动失败 (" + engine->name() + ")";
                finish();
                return;
            }
            const auto tOcr = std::chrono::steady_clock::now();
            ocr_qf::OcrResult r = engine->recognize(img);
            const auto tOcrEnd = std::chrono::steady_clock::now();
            st.ocrMs = std::chrono::duration<double, std::milli>(tOcrEnd - tOcr).count();
            engine->stop();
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
    const float viewW = std::max(320.0f, screen.width - 24.0f);
    const float viewH = std::max(240.0f, screen.height - 100.0f);

    auto root = ui.column("root")
                  .size(screen.width, screen.height)
                  .padding(12.0f)
                  .gap(8.0f)
                  .content([&] {
        // ── 全局基准字号：所有文本按 13.0 为基准等比缩放 ──
        const float fs = st.cfg.font_size;      // 用户可调基准字号
        const float scale = fs / 13.0f;         // 相对默认基准 13px 的缩放比例
        auto font = [scale](float base) { return base * scale; }; // 缩放某个基准字号

        // ── 顶部标签导航：把「识别」与「设置」拆到两个页面 ──
        auto tabs = components::tabs(ui, "tabs");
        tabs.items({"识别", "设置"})
             .selected(st.currentTab)
             .size(viewW, 44.0f).fontSize(font(14.0f)).theme(th);
        tabs.onChange([&st](int idx) {
            st.currentTab = idx;
            app::requestUpdate();
        });
        tabs.build();

        auto scroll = components::scrollView(ui, "main_scroll");
        scroll.size(viewW, viewH)
              .gap(10.0f)
              .theme(th)
              .content([&](eui::Ui& ui2, float contentW, float) {
            const float w = std::max(200.0f, contentW - 28.0f);
            // fs / scale / font 来自 root content，作用于全界面文本

            auto header = [&](const char* id, const char* text) {
                ui2.text(id).text(text).fontSize(font(16.0f))
                   .fontWeight(700).color(th.primary).build();
            };
            auto hint = [&](const char* id, const char* text) {
                ui2.text(id).text(text).fontSize(font(12.0f))
                   .color(components::theme::withOpacity(th.text, 0.62f)).build();
            };
            auto addInput = [&](const char* id, const char* label, std::string& field) {
                ui2.text(std::string(id) + ".label")
                    .text(label).fontSize(font(12.0f))
                    .color(components::theme::withOpacity(th.text, 0.72f)).build();
                auto in = components::input(ui2, id);
                in.size(w, 32.0f).fontSize(font(13.0f)).value(field).placeholder(label).theme(th);
                in.onChange([&st, &field](const std::string& v) {
                    field = v;
                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                });
                in.build();
            };

            if (st.currentTab == 0) {
                // ══════ 识别页 ══════
                header("hdr_engine", "OCR 引擎");
                auto segEngine = components::segmented(ui2, "seg_engine");
                segEngine.items({"tiny", "paddle", "ai"})
                          .selected(static_cast<int>(st.cfg.engine))
                          .size(w, 36.0f).fontSize(font(13.0f)).theme(th);
                segEngine.onChange([&st](int idx) {
                    st.cfg.engine = static_cast<ocr_qf::EngineType>(idx);
                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                    app::requestUpdate();
                });
                segEngine.build();

                header("hdr_backend", "翻译后端");
                auto segTrans = components::segmented(ui2, "seg_trans");
                segTrans.items({"mymemory", "onlineapi", "localhttp", "llamacpp"})
                         .selected(static_cast<int>(st.cfg.translate_backend))
                         .size(w, 36.0f).fontSize(font(13.0f)).theme(th);
                segTrans.onChange([&st](int idx) {
                    st.cfg.translate_backend = static_cast<ocr_qf::TranslateBackend>(idx);
                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                    app::requestUpdate();
                });
                segTrans.build();

                header("hdr_source", "输入源");
                auto segInput = components::segmented(ui2, "seg_input");
                segInput.items({"截图", "剪贴板图", "剪贴板文字"})
                         .selected(st.inputSource)
                         .size(w, 36.0f).fontSize(font(13.0f)).theme(th);
                segInput.onChange([&st](int idx) {
                    st.inputSource = idx;
                    app::requestUpdate();
                });
                segInput.build();

                addInput("input_src_lang", "源语言（auto 表示自动检测）", st.cfg.source_lang);
                addInput("input_target_lang", "目标语言（如 zh-CN）", st.cfg.target_lang);

                auto btnShot = components::button(ui2, "btn_shot");
                btnShot.text("① 截图到剪贴板（Win+Shift+S）")
                       .size(w, 38.0f).fontSize(font(17.0f)).theme(th, false);
                btnShot.onClick([&st]() {
                    sendScreenshotHotkey();
                    st.status = "已发送截图快捷键，框选后点「开始识别并翻译」";
                    app::requestUpdate();
                });
                btnShot.build();

                auto btnStart = components::button(ui2, "btn_start");
                btnStart.text("② 开始识别并翻译")
                        .size(w, 44.0f).fontSize(font(19.0f)).theme(th, true);
                btnStart.onClick([&st]() {
                    if (g_busy.exchange(true, std::memory_order_relaxed)) return;
                    std::thread([](AppState* s) { doWork(*s); }, &st).detach();
                });
                btnStart.build();

                header("hdr_result", "结果");
                ui2.text("lbl_orig").text("── 原文 ──").fontSize(font(13.0f))
                   .color(th.text).build();
                ui2.text("txt_orig")
                   .text(st.originalText.empty() ? "(无)" : st.originalText)
                   .fontSize(font(13.0f)).width(w).maxLines(0).wrap(true)
                   .color(th.text).build();

                ui2.text("lbl_trans").text("── 译文 ──").fontSize(font(13.0f))
                   .color(th.text).build();
                ui2.text("txt_trans")
                   .text(st.translatedText.empty() ? "(无)" : st.translatedText)
                   .fontSize(font(13.0f)).width(w).maxLines(0).wrap(true)
                   .color(th.text).build();

                auto btnCopy = components::button(ui2, "btn_copy");
                btnCopy.text("复制译文到剪贴板")
                       .size(w, 36.0f).theme(th, false);
                btnCopy.onClick([&st]() {
                    if (!st.translatedText.empty()) {
                        setClipboardText(st.translatedText);
                        st.status = "译文已复制到剪贴板";
                        app::requestUpdate();
                    }
                });
                btnCopy.build();

                // ── 性能指标：OCR/翻译耗时、可信度、总耗时 ──
                header("hdr_metrics", "性能指标");
                ui2.text("m_ocr")
                   .text("OCR 耗时：" + fmtMs(st.ocrMs)).fontSize(font(13.0f))
                   .color(th.text).build();
                ui2.text("m_trans")
                   .text("翻译耗时：" + fmtMs(st.translateMs)).fontSize(font(13.0f))
                   .color(th.text).build();
                ui2.text("m_conf")
                   .text("可信度：" + fmtConfidence(st)).fontSize(font(13.0f))
                   .color(th.text).build();
                ui2.text("m_total")
                   .text("总耗时：" + fmtMs(st.totalMs)).fontSize(font(14.0f))
                   .fontWeight(700).color(th.primary).build();

                hint("hint_rec", "提示：截图模式会发送 Win+Shift+S；框选完成后再点开始按钮。");
            } else {
                // ══════ 设置页 ══════
                header("hdr_settings", "设置（修改后自动保存到 config.ini）");
                hint("hint_settings", "tiny 引擎使用内置轻量运行时；如未生成，回退到外部 venv。");

                header("hdr_fontsize", "界面字体大小");
                char fsLabel[48];
                std::snprintf(fsLabel, sizeof(fsLabel), "当前字号：%g px（应用于全界面文本）",
                              st.cfg.font_size);
                ui2.text("fontsize_label").text(fsLabel).fontSize(font(12.0f))
                   .color(components::theme::withOpacity(th.text, 0.72f)).build();
                auto fsSlider = components::slider(ui2, "slider_fontsize");
                fsSlider.value(st.cfg.font_size)
                        .range(10.0f, 40.0f)
                        .step(1.0f)
                        .size(w, 28.0f).theme(th);
                fsSlider.onChange([&st](float v) {
                    st.cfg.font_size = v;
                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                    app::requestUpdate();
                });
                fsSlider.build();

                header("hdr_ai_provider", "AI 识别服务商");
                auto segAi = components::segmented(ui2, "seg_ai_provider");
                segAi.items({"OpenAiCompatible", "Doubao", "Kimi", "Zhipu", "Ollama"})
                      .selected(static_cast<int>(st.cfg.ai_provider))
                      .size(w, 36.0f).fontSize(font(13.0f)).theme(th);
                segAi.onChange([&st](int idx) {
                    st.cfg.ai_provider = static_cast<ocr_qf::AiProvider>(idx);
                    ocr_qf::saveConfig(exeDir() + "config.ini", st.cfg);
                    app::requestUpdate();
                });
                segAi.build();

                header("hdr_paths", "引擎路径");
                addInput("set_venv", "Python 解释器 / 轻量运行时", st.cfg.venv_python);
                addInput("set_tiny_worker", "tiny worker 脚本", st.cfg.tiny_worker);
                addInput("set_tiny_model", "tiny 模型目录", st.cfg.tiny_model_dir);
                addInput("set_paddle_exe", "PaddleOCR-json.exe", st.cfg.paddle_exe);
                addInput("set_paddle_model", "PaddleOCR 模型目录", st.cfg.paddle_model_dir);

                header("hdr_translate_settings", "翻译参数");
                auto chkTranslate = components::checkbox(ui2, "chk_translate");
                chkTranslate.text("执行翻译（关闭后只出识别结果）")
                    .checked(st.cfg.enable_translate)
                    .size(w, 30.0f).fontSize(font(13.0f)).theme(th);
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

                header("hdr_ai_settings", "AI 识别参数");
                addInput("set_ai_url", "AI API URL", st.cfg.ai_api_url);
                addInput("set_ai_key", "AI API Key", st.cfg.ai_api_key);
                addInput("set_ai_model", "AI 模型名", st.cfg.ai_model);

                hint("hint_tail", "所有设置修改后自动写入 config.ini，下次启动自动恢复。");
            }
        });
        scroll.build();

        ui.text("status_line")
           .text(st.status)
           .fontSize(font(13.0f))
           .color(components::theme::withOpacity(th.text, 0.85f))
           .overflow(core::overflow::Ellipsis)
           .align(eui::Align::CENTER, eui::Align::CENTER)
           .build();
    });
    root.build();
}

} // namespace app
