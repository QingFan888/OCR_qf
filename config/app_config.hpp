#pragma once
#include <string>

namespace ocr_qf {

enum class EngineType { Tiny, Paddle, AI };
enum class AiProvider { OpenAiCompatible, Doubao, Kimi, Zhipu, Ollama };
enum class TranslateBackend { MyMemory, OnlineApi, LocalHttp, LlamaCpp };

struct AppConfig {
    EngineType engine = EngineType::Tiny;
    AiProvider ai_provider = AiProvider::Ollama;
    TranslateBackend translate_backend = TranslateBackend::MyMemory;
    // 是否执行翻译；关闭后只出识别结果，跳过翻译步骤
    bool enable_translate = true;
    // 识别后自动复制：开启后 OCR 完成时自动把结果写入剪贴板
    //（翻译有效则复制译文，否则复制原始识别文本）；关闭则不复制。
    bool auto_copy = false;
    std::string source_lang = "auto";
    std::string target_lang = "zh-CN";
    // 结果文本字号（逻辑像素），可在「设置」页用滑块调整，自动保存到 config.ini
    float font_size = 13.0f;
    std::string venv_python, tiny_worker, tiny_model_dir;
    std::string paddle_exe, paddle_model_dir;
    std::string mymemory_email, online_api_url, online_api_key;
    std::string local_http_url, local_http_model;
    std::string llamacpp_exe, llamacpp_model;
    std::string ai_api_url, ai_api_key, ai_model;
};

AppConfig defaultConfig();
bool loadConfig(const std::string& path, AppConfig& cfg);
bool saveConfig(const std::string& path, const AppConfig& cfg);

} // namespace ocr_qf
