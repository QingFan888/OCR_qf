// dll/ocr_qf_dll.cpp
// OCR_qf DLL 实现（ocr_qf_api.dll）。
//
// 独立于 GUI（不链接 EUI-NEO），复用 core / engines 的 OCR + 翻译能力。
// 导出纯 C ABI（见 ocr_qf_api.hpp），引擎常驻、互斥保护、线程安全。
//
// 路径约定：相对路径按 **DLL 所在目录** 解析（与 CLI 的 exe 目录约定一致），
// 因此 DLL 与 runtime/python、engines、assets/models 需位于同一 build 目录。
#include <windows.h>

#include <chrono>
#include <mutex>
#include <string>
#include <vector>

#include "ocr_qf_api.hpp"
#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "core/types.hpp"
#include "core/cli_utils.hpp"

namespace {

// ── 全局状态（引擎常驻 + 互斥保护）──
std::mutex g_mutex;
bool g_initialized = false;
ocr_qf::AppConfig g_cfg;
std::unique_ptr<ocr_qf::IOcrEngine> g_engine;

const char* kEngineNames[] = {"tiny", "paddle", "ai"};
const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};

// ── DLL 目录（相对路径解析基准）──
// 注意：GetModuleHandleA(nullptr) 返回的是**宿主 exe** 句柄，DLL 模块句柄
// 必须在 DllMain 中捕获（hModule 参数）。
HMODULE g_hModule = nullptr;
std::string dllDir() {
    char buf[MAX_PATH] = {};
    GetModuleFileNameA(g_hModule ? g_hModule : GetModuleHandleA(nullptr), buf, MAX_PATH);
    std::string s(buf);
    auto p = s.find_last_of("\\/");
    return (p != std::string::npos) ? s.substr(0, p + 1) : std::string();
}

// ── 最近错误 ──
std::string g_lastError;
std::mutex g_errMutex;

void setError(const std::string& msg) {
    std::lock_guard<std::mutex> lk(g_errMutex);
    g_lastError = msg;
}

// ── 引擎懒加载（与 HTTP 服务同一模式）──
bool ensureEngine() {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (!g_engine) g_engine = ocr_qf::createOcrEngine(g_cfg);
    if (!g_engine) return false;
    return g_engine->start(g_cfg);
}

// ── 时间戳（ISO 8601，本地）──
std::string nowIso() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// ── JSON 组装（字段与 CLI / HTTP 一致）──
std::string blocksToJson(const std::vector<ocr_qf::OcrBlock>& blocks) {
    std::string items;
    for (const auto& b : blocks) {
        char num[32], box[64];
        std::snprintf(num, sizeof(num), "%.4f", b.confidence);
        std::snprintf(box, sizeof(box), "[%d,%d,%d,%d]", b.x, b.y, b.w, b.h);
        items += "{\"text\":" + ocr_qf::cli::jsonStr(b.text) + ","
                 "\"confidence\":" + num + ","
                 "\"box\":" + box + "}";
        if (&b != &blocks.back()) items += ",";
    }
    return ocr_qf::cli::jsonArr(items);
}

// 把 JSON 写入 out 缓冲区；返回实际长度（可能超过 out_size，截断写入）。
void writeOut(const std::string& json, char* out, size_t out_size, size_t* out_len) {
    if (out_len) *out_len = json.size();
    if (out && out_size > 0) {
        const size_t n = json.size() < out_size ? json.size() : out_size;
        memcpy(out, json.data(), n);
    }
}

// 识别 + 翻译共用主体。cfg 为调用方传入的本地配置副本（线程安全）。
int runOcr(const ocr_qf::AppConfig& cfg, const std::vector<unsigned char>& img,
           int do_translate,
           char* out, size_t out_size, size_t* out_len) {
    const auto t0 = std::chrono::steady_clock::now();

    if (img.empty()) {
        setError("图片数据为空");
        return OQR_ERR_INPUT;
    }
    if (!ensureEngine()) {
        setError("OCR 引擎启动失败 (" + std::string(kEngineNames[static_cast<int>(cfg.engine)]) + ")");
        g_engine.reset();
        return OQR_ERR_ENGINE;
    }

    std::lock_guard<std::mutex> lk(g_mutex);
    const auto tOcr = std::chrono::steady_clock::now();
    ocr_qf::OcrResult r = g_engine->recognize(img);
    const auto t1 = std::chrono::steady_clock::now();
    double ocrMs = std::chrono::duration<double, std::milli>(t1 - tOcr).count();

    if (!r.ok) {
        setError("OCR 失败: " + r.error);
        return OQR_ERR_OCR;
    }

    std::string fullText = r.fullText();
    double confidence = 0.0;
    bool hasConf = !r.blocks.empty();
    if (hasConf) {
        double sum = 0.0;
        for (const auto& b : r.blocks) sum += b.confidence;
        confidence = sum / static_cast<double>(r.blocks.size());
    }

    std::string translated;
    bool translationOk = false;
    std::string translationError;
    double translateMs = 0.0;
    if (do_translate && !fullText.empty()) {
        auto trt = ocr_qf::createTranslator(cfg);
        if (trt->start(cfg)) {
            const auto t2 = std::chrono::steady_clock::now();
            ocr_qf::TranslateResult trRes = trt->translate(fullText, cfg.source_lang, cfg.target_lang);
            translateMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t2).count();
            trt->stop();
            if (trRes.ok) { translated = trRes.text; translationOk = true; }
            else translationError = trRes.error;
        } else {
            translationError = "翻译器启动失败";
        }
    }

    const auto tEnd = std::chrono::steady_clock::now();
    double totalMs = std::chrono::duration<double, std::milli>(tEnd - t0).count();

    char confNum[32];
    std::snprintf(confNum, sizeof(confNum), "%.4f", confidence);
    std::string j = "{"
        "\"ok\":true,"
        "\"engine\":" + ocr_qf::cli::jsonStr(kEngineNames[static_cast<int>(cfg.engine)]) + ","
        "\"translate_backend\":" + ocr_qf::cli::jsonStr(kBackendNames[static_cast<int>(cfg.translate_backend)]) + ","
        "\"original_text\":" + ocr_qf::cli::jsonStr(fullText) + ","
        "\"blocks\":" + blocksToJson(r.blocks) + ","
        "\"has_confidence\":" + std::string(hasConf ? "true" : "false") + ","
        "\"confidence\":" + confNum + ","
        "\"translated_text\":" + ocr_qf::cli::jsonStr(translated) + ","
        "\"translation_ok\":" + std::string(translationOk ? "true" : "false") + ","
        "\"translation_error\":" + ocr_qf::cli::jsonStr(translationError) + ","
        "\"ocr_ms\":" + std::to_string(ocrMs) + ","
        "\"translate_ms\":" + std::to_string(translateMs) + ","
        "\"total_ms\":" + std::to_string(totalMs) + ","
        "\"timestamp\":" + ocr_qf::cli::jsonStr(nowIso()) + "}";
    writeOut(j, out, out_size, out_len);

    // 识别成功但翻译失败：JSON 仍完整返回，错误码 6（与 CLI 一致）。
    if (do_translate && !translationOk) {
        setError(translationError.empty() ? "翻译失败" : translationError);
        return OQR_ERR_TRANSLATE;
    }
    setError("");
    return OQR_OK;
}

} // namespace

// ════════════════════════ 导出实现 ════════════════════════

// 捕获 DLL 模块句柄（DllMain 的 hModule 是 DLL 自身，非宿主 exe）。
BOOL WINAPI DllMain(HINSTANCE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) g_hModule = hModule;
    return TRUE;
}

OQR_API int ocr_qf_init(const char* config_path) {
    const std::string base = dllDir();
    std::string cfgPath = (config_path && config_path[0])
        ? std::string(config_path)
        : base + "config.ini";

    ocr_qf::AppConfig cfg;
    if (!ocr_qf::loadConfig(cfgPath, cfg)) {
        // config.ini 缺失时用内置默认路径（相对 DLL 目录），与 CLI 一致。
        cfg = ocr_qf::defaultConfig();
        cfg.tiny_worker = "engines/tiny_worker/worker.py";
        cfg.tiny_model_dir = "assets/models/PP-OCRv6_tiny";
        cfg.paddle_exe = "engines/paddle/PaddleOCR-json.exe";
        cfg.paddle_model_dir = "engines/paddle/models";
        cfg.venv_python = "runtime/python/Scripts/python.exe";
    }

    // 内置轻量运行时优先；外部 venv 作为回退（与 CLI / HTTP 一致）。
    const std::string bundledPython = base + "runtime/python/Scripts/python.exe";
    cfg.venv_python = ocr_qf::cli::fileExists(bundledPython)
        ? bundledPython : "E:/Functional/ppocr_venv/Scripts/python.exe";
    cfg.venv_python = ocr_qf::cli::resolvePath(base, cfg.venv_python);
    cfg.tiny_worker = ocr_qf::cli::resolvePath(base, cfg.tiny_worker);
    cfg.tiny_model_dir = ocr_qf::cli::resolvePath(base, cfg.tiny_model_dir);
    cfg.paddle_exe = ocr_qf::cli::resolvePath(base, cfg.paddle_exe);
    cfg.paddle_model_dir = ocr_qf::cli::resolvePath(base, cfg.paddle_model_dir);

    std::lock_guard<std::mutex> lk(g_mutex);
    g_cfg = cfg;
    g_initialized = true;
    g_lastError.clear();
    return OQR_OK;
}

OQR_API void ocr_qf_shutdown(void) {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_engine) {
        g_engine->stop();
        g_engine.reset();
    }
    g_initialized = false;
}

OQR_API int ocr_qf_ocr_image(const unsigned char* data, size_t data_len,
                             int do_translate, const char* target_lang,
                             char* out, size_t out_size, size_t* out_len) {
    if (!g_initialized) { setError("未调用 ocr_qf_init"); return OQR_ERR_PARAM; }
    if (!data || data_len == 0) { setError("图片数据为空"); return OQR_ERR_PARAM; }
    if (out_len) *out_len = 0;
    if (!out || out_size == 0) { setError("输出缓冲区为空"); return OQR_ERR_PARAM; }

    std::vector<unsigned char> img(data, data + data_len);
    ocr_qf::AppConfig cfg = g_cfg;  // 本地副本，避免并发修改全局配置
    if (target_lang && target_lang[0]) cfg.target_lang = target_lang;
    return runOcr(cfg, img, do_translate, out, out_size, out_len);
}

OQR_API int ocr_qf_ocr_file(const char* path,
                            int do_translate, const char* target_lang,
                            char* out, size_t out_size, size_t* out_len) {
    if (!g_initialized) { setError("未调用 ocr_qf_init"); return OQR_ERR_PARAM; }
    if (!path || !path[0]) { setError("路径为空"); return OQR_ERR_PARAM; }
    if (out_len) *out_len = 0;
    if (!out || out_size == 0) { setError("输出缓冲区为空"); return OQR_ERR_PARAM; }

    const std::string p = ocr_qf::cli::resolvePath(dllDir(), path);
    std::vector<unsigned char> img;
    if (!ocr_qf::cli::readFileBytes(p, img)) {
        setError("无法读取图片文件 '" + p + "'");
        return OQR_ERR_INPUT;
    }
    ocr_qf::AppConfig cfg = g_cfg;
    if (target_lang && target_lang[0]) cfg.target_lang = target_lang;
    return runOcr(cfg, img, do_translate, out, out_size, out_len);
}

OQR_API int ocr_qf_translate(const char* text, const char* src_lang,
                             const char* tgt_lang,
                             char* out, size_t out_size, size_t* out_len) {
    if (!g_initialized) { setError("未调用 ocr_qf_init"); return OQR_ERR_PARAM; }
    if (!text || !text[0]) { setError("待翻译文本为空"); return OQR_ERR_PARAM; }
    if (out_len) *out_len = 0;
    if (!out || out_size == 0) { setError("输出缓冲区为空"); return OQR_ERR_PARAM; }

    ocr_qf::AppConfig cfg = g_cfg;
    if (src_lang && src_lang[0]) cfg.source_lang = src_lang;
    if (tgt_lang && tgt_lang[0]) cfg.target_lang = tgt_lang;

    auto trt = ocr_qf::createTranslator(cfg);
    if (!trt->start(cfg)) {
        setError("翻译器启动失败");
        return OQR_ERR_TRANSLATE;
    }
    const auto t0 = std::chrono::steady_clock::now();
    ocr_qf::TranslateResult trRes = trt->translate(text, cfg.source_lang, cfg.target_lang);
    const auto t1 = std::chrono::steady_clock::now();
    trt->stop();
    double translateMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!trRes.ok) {
        setError(trRes.error);
        return OQR_ERR_TRANSLATE;
    }

    char msNum[32];
    std::snprintf(msNum, sizeof(msNum), "%.3f", translateMs);
    std::string j = "{"
        "\"ok\":true,"
        "\"backend\":" + ocr_qf::cli::jsonStr(kBackendNames[static_cast<int>(cfg.translate_backend)]) + ","
        "\"original_text\":" + ocr_qf::cli::jsonStr(text) + ","
        "\"translated_text\":" + ocr_qf::cli::jsonStr(trRes.text) + ","
        "\"source_lang\":" + ocr_qf::cli::jsonStr(cfg.source_lang) + ","
        "\"target_lang\":" + ocr_qf::cli::jsonStr(cfg.target_lang) + ","
        "\"translate_ms\":" + msNum + "}";
    writeOut(j, out, out_size, out_len);
    setError("");
    return OQR_OK;
}

OQR_API int ocr_qf_version(char* out, size_t out_size) {
    const std::string j = "{\"tool\":\"ocr_qf_dll\",\"version\":\"1.0.0\"}";
    writeOut(j, out, out_size, nullptr);
    return OQR_OK;
}

OQR_API const char* ocr_qf_last_error(void) {
    static thread_local std::string snap;
    std::lock_guard<std::mutex> lk(g_errMutex);
    snap = g_lastError;
    return snap.c_str();
}
