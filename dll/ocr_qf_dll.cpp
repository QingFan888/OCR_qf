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
#include "core/session.hpp"
#include "core/cli_utils.hpp"

// 注：kAppVersion（config/app_config.hpp）为版本号单一来源，
// ocr_qf_version 不再硬编码 "1.0.0"（P2-MAINT5）。

namespace {

// ── 全局状态（会话常驻，OCR / 翻译逻辑收敛到 core/session.cpp）──
std::mutex g_mutex;
bool g_initialized = false;
ocr_qf::AppConfig g_cfg;
ocr_qf::OcrSession g_session;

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

// 把 JSON 写入 out 缓冲区；返回实际长度（可能超过 out_size，截断写入）。
void writeOut(const std::string& json, char* out, size_t out_size, size_t* out_len) {
    if (out_len) *out_len = json.size();
    if (out && out_size > 0) {
        const size_t n = json.size() < out_size ? json.size() : out_size;
        memcpy(out, json.data(), n);
    }
}

// 识别 + 翻译共用主体。逻辑收敛到 OcrSession，此处只做错误码映射与缓冲写入。
int runOcr(const ocr_qf::AppConfig& cfg, const std::vector<unsigned char>& img,
           int do_translate,
           char* out, size_t out_size, size_t* out_len) {
    if (img.empty()) {
        setError("图片数据为空");
        return OQR_ERR_INPUT;
    }

    // 请求级配置经参数传入会话（P0-ARCH1：不写全局基线，并发隔离）
    std::lock_guard<std::mutex> lk(g_mutex);
    ocr_qf::SessionResult r = g_session.recognize(img, &cfg);

    if (!r.ok) {
        setError(r.error);
        return r.error_code == 4 ? OQR_ERR_ENGINE : OQR_ERR_OCR;
    }

    // 翻译：失败不覆盖识别结果，但按契约返回 6
    if (do_translate && !r.original_text.empty()) {
        ocr_qf::SessionResult t = g_session.translate(r.original_text, "", "", &cfg);
        r.translate_backend = t.translate_backend;
        r.translated_text = t.translated_text;
        r.translation_ok = t.translation_ok;
        r.translation_error = t.translation_error;
        r.translate_ms = t.translate_ms;
    }

    writeOut(ocr_qf::toJson(r), out, out_size, out_len);

    if (do_translate && !r.translation_ok) {
        setError(r.translation_error.empty() ? "翻译失败" : r.translation_error);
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

    // 配置加载统一由门面处理（base = DLL 目录）
    ocr_qf::AppConfig cfg = ocr_qf::loadRuntimeConfig(base, cfgPath);

    // 外部入口开关：DLL 被禁用时拒绝初始化（与 UI「外部入口」页一致）
    if (!cfg.external_dll) {
        setError("DLL 外部入口已在设置中关闭");
        return OQR_ERR_PARAM;
    }

    std::lock_guard<std::mutex> lk(g_mutex);
    g_cfg = cfg;
    g_session.setConfig(cfg);
    g_initialized = true;
    g_lastError.clear();
    return OQR_OK;
}

OQR_API void ocr_qf_shutdown(void) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_session.shutdown();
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

    // 请求级配置经参数传入会话（P0-ARCH1：不写全局基线，并发隔离）
    std::lock_guard<std::mutex> lk(g_mutex);
    ocr_qf::SessionResult r = g_session.translate(text, "", "", &cfg);
    if (!r.translation_ok) {
        setError(r.error.empty() ? "翻译失败" : r.error);
        return OQR_ERR_TRANSLATE;
    }

    ocr_qf::SessionResult translated;
    translated.ok = true;
    translated.translate_backend = ocr_qf::backendName(cfg);
    translated.original_text = text;
    translated.translated_text = r.translated_text;
    translated.source_lang = cfg.source_lang;
    translated.target_lang = cfg.target_lang;
    translated.translate_ms = r.translate_ms;
    writeOut(ocr_qf::toTranslateJson(translated), out, out_size, out_len);
    setError("");
    return OQR_OK;
}

OQR_API int ocr_qf_version(char* out, size_t out_size) {
    // 版本号引用 kAppVersion（与 GUI 水印/CHANGELOG 同源，P2-MAINT5）
    const std::string j = "{\"tool\":\"ocr_qf_dll\",\"version\":\""
        + std::string(ocr_qf::kAppVersion) + "\"}";
    writeOut(j, out, out_size, nullptr);
    return OQR_OK;
}

OQR_API const char* ocr_qf_last_error(void) {
    static thread_local std::string snap;
    std::lock_guard<std::mutex> lk(g_errMutex);
    snap = g_lastError;
    return snap.c_str();
}
