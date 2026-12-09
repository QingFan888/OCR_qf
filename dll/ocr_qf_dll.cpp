// dll/ocr_qf_dll.cpp
// OCR_qf DLL 实现（ocr_qf_api.dll）。
//
// 独立于 GUI（不链接 EUI-NEO），复用 core / engines 的 OCR + 翻译能力。
// 导出纯 C ABI（见 ocr_qf_api.hpp），引擎常驻、互斥保护、线程安全。
//
// 路径约定：相对路径按 **DLL 所在目录** 解析（与 CLI 的 exe 目录约定一致），
// 因此 DLL 与 engines、assets/models 需位于同一 build 目录。
#include <windows.h>

#include <chrono>
#include <mutex>
#include <string>
#include <vector>

#include "ocr_qf_api.hpp"
#include "config/app_config.hpp"
#include "core/session.hpp"
#include "core/cli_utils.hpp"
#include "core/screen_grab/screen_grab.hpp"   // 无头抓屏（2026-12-09）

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
// inputDesc：写入 SessionResult::input 的来源描述（默认 "image"）。
//   抓屏路径传 "capture:<source>"，便于宿主区分「抓屏识别」与「传图识别」。
int runOcr(const ocr_qf::AppConfig& cfg, const std::vector<unsigned char>& img,
           int do_translate,
           char* out, size_t out_size, size_t* out_len,
           const std::string& inputDesc = "image") {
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

    // 来源描述覆盖：recognize 内部固定写 "image"，抓屏路径需标注真实来源
    r.input = inputDesc;
    writeOut(ocr_qf::toJson(r), out, out_size, out_len);

    if (do_translate && !r.translation_ok) {
        setError(r.translation_error.empty() ? "翻译失败" : r.translation_error);
        return OQR_ERR_TRANSLATE;
    }
    setError("");
    return OQR_OK;
}

// ── C 结构体 → grab::Request 转换（2026-12-09）──
// 返回 false 表示 source 非法或 req 为空（调用方报 OQR_ERR_PARAM）。
// 用出参而非返回值：避免裸 new/delete（值语义，无泄漏风险）。
// 为什么显式做整数→枚举映射而不在头文件 static_assert 校验顺序：
// OqrCaptureRequest 的 source 是 int 常量（OQR_CAPTURE_*），与 grab::Source
// 的枚举顺序是**约定**而非类型绑定。显式 switch 映射后，将来枚举顺序变了
// 也会在此处编译期暴露（default 分支兜住未知值），不会静默错位。
bool toGrabRequest(const OqrCaptureRequest* req, ocr_qf::grab::Request& out) {
    if (!req) return false;
    switch (req->source) {
    case OQR_CAPTURE_FULL:    out.source = ocr_qf::grab::Source::Full;   break;
    case OQR_CAPTURE_WINDOW:  out.source = ocr_qf::grab::Source::Window; break;
    case OQR_CAPTURE_RECT:    out.source = ocr_qf::grab::Source::Rect;   break;
    case OQR_CAPTURE_MONITOR: out.source = ocr_qf::grab::Source::Monitor; break;
    default: return false;
    }
    if (req->window) out.windowTitle = req->window;
    out.x = req->x; out.y = req->y; out.w = req->w; out.h = req->h;
    out.monitorIndex = req->monitor;
    return true;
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

// ── 抓屏（2026-12-09，无头抓屏）──
// 注意：本函数**不要求** ocr_qf_init——抓屏与 OCR 引擎无关，
// 未初始化时也可调用（便于「只截图不识别」的轻量场景）。
OQR_API int ocr_qf_capture(const OqrCaptureRequest* req,
                           unsigned char* out, size_t out_size, size_t* out_len) {
    if (out_len) *out_len = 0;
    if (!req) { setError("抓屏请求为空"); return OQR_ERR_PARAM; }
    if (!out || out_size == 0) { setError("输出缓冲区为空"); return OQR_ERR_PARAM; }

    ocr_qf::grab::Request r;
    if (!toGrabRequest(req, r)) {
        setError("未知抓屏源 " + std::to_string(req->source)
                 + "（支持 FULL/WINDOW/RECT/MONITOR）");
        return OQR_ERR_PARAM;
    }

    const ocr_qf::grab::Shot shot = ocr_qf::grab::grabScreenRegion(r);
    if (!shot.ok) {
        // 抓屏失败统一映射为 OQR_ERR_CAPTURE(8)，细节进 last_error
        setError("抓屏失败: " + shot.error);
        return OQR_ERR_CAPTURE;
    }

    // 二进制写入：与 writeOut 同语义（可能截断，out_len 返回真实长度）
    if (out_len) *out_len = shot.bmp.size();
    const size_t n = shot.bmp.size() < out_size ? shot.bmp.size() : out_size;
    memcpy(out, shot.bmp.data(), n);
    setError("");
    return OQR_OK;
}

OQR_API int ocr_qf_capture_ocr(const OqrCaptureRequest* req,
                               int do_translate, const char* target_lang,
                               char* out, size_t out_size, size_t* out_len) {
    // 识别需要引擎，故本函数要求先 init（与 ocr_qf_ocr_image 一致）
    if (!g_initialized) { setError("未调用 ocr_qf_init"); return OQR_ERR_PARAM; }
    if (out_len) *out_len = 0;
    if (!out || out_size == 0) { setError("输出缓冲区为空"); return OQR_ERR_PARAM; }

    ocr_qf::grab::Request r;
    if (!toGrabRequest(req, r)) {
        setError("未知抓屏源 " + std::to_string(req ? req->source : -1)
                 + "（支持 FULL/WINDOW/RECT/MONITOR）");
        return OQR_ERR_PARAM;
    }

    const ocr_qf::grab::Shot shot = ocr_qf::grab::grabScreenRegion(r);
    if (!shot.ok) {
        setError("抓屏失败: " + shot.error);
        return OQR_ERR_CAPTURE;
    }

    ocr_qf::AppConfig cfg = g_cfg;   // 本地副本，避免并发修改全局配置
    if (target_lang && target_lang[0]) cfg.target_lang = target_lang;

    // 复用 runOcr（内部已做互斥 + 错误码映射 + 缓冲写入）。
    // inputDesc 标注抓屏来源，让宿主从 JSON 的 input 字段就能区分
    // 「抓屏识别」与「传图识别」——否则 recognize 内部固定写 "image"，
    // 宿主看不出这批结果是截屏来的还是用户传的文件。
    const std::string desc = "capture:" + std::to_string(req->source);
    return runOcr(cfg, shot.bmp, do_translate, out, out_size, out_len, desc);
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
