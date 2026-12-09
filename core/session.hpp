#pragma once

#include <string>
#include <vector>
#include <chrono>
#include <mutex>
#include <memory>
#include <ctime>
#include <cstdio>
#include <windows.h>

#include "core/types.hpp"
#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/translator.hpp"
#include "core/cli_utils.hpp"

namespace ocr_qf {

// ─── 共享名称表（原三处重复，统一移入此处） ───
// 2026-12-09：tiny/paddle 路线移除。新增引擎时在末尾追加名字，
// 并保持与 EngineType 枚举顺序一致（session_json_test 用例 6 校验）。
inline constexpr const char* kEngineNames[] = {"ai", "onnx"};
inline constexpr const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};

inline std::string engineName(const AppConfig& cfg) { return kEngineNames[static_cast<int>(cfg.engine)]; }
inline std::string backendName(const AppConfig& cfg) { return kBackendNames[static_cast<int>(cfg.translate_backend)]; }

// ─── 时间戳 ───
inline std::string nowIso() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// ─── 结果结构体：承载统一 JSON 契约的所有字段 ───
struct SessionResult {
    bool ok = false;
    std::string input;
    std::string engine;
    std::string translate_backend;
    std::string original_text;
    std::vector<OcrBlock> blocks;
    bool has_confidence = false;
    double confidence = 0.0;
    std::string translated_text;
    bool translation_ok = false;
    std::string translation_error;
    std::string source_lang;   // 翻译语种（供 /translate 路由 JSON 用）
    std::string target_lang;
    double engine_start_ms = 0.0;
    double ocr_ms = 0.0;
    double translate_ms = 0.0;
    double total_ms = 0.0;
    std::string timestamp;
    int error_code = 0;
    std::string error;
};

// ─── 配置加载：封装 loadConfig 失败回退 + 相对路径解析 ───
AppConfig loadRuntimeConfig(const std::string& baseDir, const std::string& configPath);

// ─── 门面函数（一次性使用，CLI 友好） ───
SessionResult runOcr(const AppConfig& cfg, const std::vector<unsigned char>& img);
// doTranslate: 调用方是否要求翻译（CLI 已结合 enable_translate 判断）
SessionResult runTranslate(const AppConfig& cfg, const std::string& text, bool doTranslate);
SessionResult runOcrAndTranslate(const AppConfig& cfg, const std::vector<unsigned char>& img, bool doTranslate);

// ─── JSON 序列化（字段顺序与现有输出一致） ───
// blocks 数组序列化，供 HTTP / DLL 复用（字段与 CLI 一致）。
std::string blocksToJson(const std::vector<OcrBlock>& blocks);
std::string toJson(const SessionResult& r);
// 纯翻译结果 JSON（HTTP /translate 与 DLL ocr_qf_translate 共用）
std::string toTranslateJson(const SessionResult& r);

// ─── 常驻会话：HTTP / DLL 复用，避免反复启停引擎 ───
//
// 配置分层（2026-12-08，P0-ARCH1 修复）：
//  · cfg_ 是「基线配置」：启动时 setConfig 一次（或显式更新）。
//  · 请求级覆盖（engine / backend / 语种）不再经 setConfig 写入 cfg_，
//    而是作为参数传给 recognize/translate——旧实现每个请求都
//    setConfig(请求副本)，并发时后到请求的全量覆盖会串扰先到请求，
//    且 translate 里「写 cfg_ 再还原」在异常/并发下会污染基线。
//  · 实例常驻性：engine 按「引擎名」缓存，translate_backend 变化时
//    重建翻译器（翻译器轻量，HTTP 每请求一次开销可忽略）。
class OcrSession {
    std::unique_ptr<IOcrEngine> engine_;
    std::unique_ptr<ITranslator> translator_;
    std::string engineName_;      // 已创建引擎的名字（判重建）
    std::string translatorName_; // 已创建翻译器的名字（判重建）
    std::mutex mtx_;
    AppConfig cfg_;

public:
    OcrSession() = default;
    ~OcrSession() = default;
    // 设置基线配置（仅启动时调用一次；请求级覆盖走 recognize/translate 参数）
    void setConfig(const AppConfig& cfg);
    const AppConfig& config() const { return cfg_; }
    bool ensureEngine();
    bool ensureTranslator();
    // 常驻引擎：不 stop，识别/翻译时复用（HTTP / DLL 用）。
    // cfgOverride：请求级配置覆盖（引擎/语种等）；为空则用基线 cfg_。
    SessionResult recognize(const std::vector<unsigned char>& img,
                            const AppConfig* cfgOverride = nullptr);
    SessionResult translate(const std::string& text, const std::string& src, const std::string& tgt,
                            const AppConfig* cfgOverride = nullptr);
    void shutdown();  // stop + reset 引擎与翻译器
};

} // namespace ocr_qf
