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
    std::string source_lang = "auto";
    std::string target_lang = "zh-CN";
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
