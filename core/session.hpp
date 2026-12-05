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
inline constexpr const char* kEngineNames[] = {"tiny", "paddle", "ai", "onnx"};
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
class OcrSession {
    std::unique_ptr<IOcrEngine> engine_;
    std::unique_ptr<ITranslator> translator_;
    std::mutex mtx_;
    AppConfig cfg_;

public:
    OcrSession() = default;
    ~OcrSession() = default;
    void setConfig(const AppConfig& cfg);
    const AppConfig& config() const { return cfg_; }
    bool ensureEngine();
    bool ensureTranslator();
    // 常驻引擎：不 stop，识别/翻译时复用（HTTP / DLL 用）。
    SessionResult recognize(const std::vector<unsigned char>& img);
    SessionResult translate(const std::string& text, const std::string& src, const std::string& tgt);
    void shutdown();  // stop + reset 引擎与翻译器
};

} // namespace ocr_qf
