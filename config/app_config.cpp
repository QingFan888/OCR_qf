#include "app_config.hpp"
#include <fstream>
#include <sstream>
#include <string>
#include <map>
#include <algorithm>

namespace ocr_qf {

// 去除行首尾空白
static std::string trim(const std::string& s) {
    auto start = s.find_first_not_of(" \t");
    if (start == std::string::npos) return "";
    auto end = s.find_last_not_of(" \t");
    return s.substr(start, end - start + 1);
}

// ---- 枚举 <-> 字符串 ----
static bool strToEngine(const std::string& s, EngineType& out) {
    if (s == "Tiny")   { out = EngineType::Tiny;   return true; }
    if (s == "Paddle") { out = EngineType::Paddle; return true; }
    if (s == "AI")     { out = EngineType::AI;     return true; }
    if (s == "Onnx")   { out = EngineType::Onnx;   return true; }
    return false;
}
static std::string engineToStr(EngineType e) {
    switch (e) {
        case EngineType::Tiny:   return "Tiny";
        case EngineType::Paddle: return "Paddle";
        case EngineType::AI:     return "AI";
        case EngineType::Onnx:   return "Onnx";
    }
    return "Tiny";
}

static bool strToAiProvider(const std::string& s, AiProvider& out) {
    if (s == "OpenAiCompatible") { out = AiProvider::OpenAiCompatible; return true; }
    if (s == "Doubao")           { out = AiProvider::Doubao;           return true; }
    if (s == "Kimi")             { out = AiProvider::Kimi;             return true; }
    if (s == "Zhipu")            { out = AiProvider::Zhipu;            return true; }
    if (s == "Ollama")           { out = AiProvider::Ollama;           return true; }
    return false;
}
static std::string aiProviderToStr(AiProvider p) {
    switch (p) {
        case AiProvider::OpenAiCompatible: return "OpenAiCompatible";
        case AiProvider::Doubao:           return "Doubao";
        case AiProvider::Kimi:             return "Kimi";
        case AiProvider::Zhipu:            return "Zhipu";
        case AiProvider::Ollama:           return "Ollama";
    }
    return "Ollama";
}

static bool strToTranslateBackend(const std::string& s, TranslateBackend& out) {
    if (s == "MyMemory")  { out = TranslateBackend::MyMemory;  return true; }
    if (s == "OnlineApi") { out = TranslateBackend::OnlineApi; return true; }
    if (s == "LocalHttp") { out = TranslateBackend::LocalHttp; return true; }
    if (s == "LlamaCpp")  { out = TranslateBackend::LlamaCpp;  return true; }
    return false;
}
static std::string translateBackendToStr(TranslateBackend b) {
    switch (b) {
        case TranslateBackend::MyMemory:  return "MyMemory";
        case TranslateBackend::OnlineApi: return "OnlineApi";
        case TranslateBackend::LocalHttp: return "LocalHttp";
        case TranslateBackend::LlamaCpp:  return "LlamaCpp";
    }
    return "MyMemory";
}

// ---- 公共接口 ----

// 返回默认配置
AppConfig defaultConfig() {
    return AppConfig{};
}

// 从 key=value 文本文件加载配置
bool loadConfig(const std::string& path, AppConfig& cfg) {
    std::ifstream fin(path);
    if (!fin) return false;

    std::string line;
    while (std::getline(fin, line)) {
        line = trim(line);
        // 跳过空行与注释
        if (line.empty() || line[0] == '#') continue;

        auto pos = line.find('=');
        if (pos == std::string::npos) return false;

        std::string key = trim(line.substr(0, pos));
        std::string val = trim(line.substr(pos + 1));

        if (key == "engine") {
            if (!strToEngine(val, cfg.engine)) return false;
        } else if (key == "ai.provider") {
            if (!strToAiProvider(val, cfg.ai_provider)) return false;
        } else if (key == "translate.backend") {
            if (!strToTranslateBackend(val, cfg.translate_backend)) return false;
        } else if (key == "translate.enabled") {
            cfg.enable_translate = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "translate.source_lang") {
            cfg.source_lang = val;
        } else if (key == "translate.target_lang") {
            cfg.target_lang = val;
        } else if (key == "ui.auto_copy") {
            cfg.auto_copy = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "ui.font_size") {
            try { cfg.font_size = std::stof(val); } catch (...) {}
        } else if (key == "ui.tray_on_close") {
            cfg.tray_on_close = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "ui.toast_duration_sec") {
            try { cfg.toast_duration_sec = std::stof(val); } catch (...) {}
        } else if (key == "ui.toast_font_size_line1") {
            try { cfg.toast_font_size_line1 = std::stof(val); } catch (...) {}
        } else if (key == "ui.toast_font_size") {
            try { cfg.toast_font_size = std::stof(val); } catch (...) {}
        } else if (key == "paths.venv_python") {
            cfg.venv_python = val;
        } else if (key == "paths.tiny_worker") {
            cfg.tiny_worker = val;
        } else if (key == "paths.tiny_model_dir") {
            cfg.tiny_model_dir = val;
        } else if (key == "paths.paddle_exe") {
            cfg.paddle_exe = val;
        } else if (key == "paths.paddle_model_dir") {
            cfg.paddle_model_dir = val;
        } else if (key == "paths.onnx_model_dir") {
            cfg.onnx_model_dir = val;
        } else if (key == "paths.onnx_runtime") {
            cfg.onnx_runtime = val;
        } else if (key == "det.tile_size") {
            // 分块检测块大小（像素）。非法/负值回落为 0（关闭），保持旧行为。
            try {
                int v = std::stoi(val);
                cfg.det_tile_size = (v > 0) ? v : 0;
            } catch (...) { cfg.det_tile_size = 0; }
        } else if (key == "rec.refine") {
            cfg.rec_refine = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "rec.refine_threshold") {
            // 二次识别置信度阈值。非法值回落默认 0.75；合法范围钳制 0.1~0.99。
            try {
                double v = std::stod(val);
                cfg.rec_refine_threshold = std::max(0.1, std::min(0.99, v));
            } catch (...) { cfg.rec_refine_threshold = 0.75; }
        } else if (key == "translate.mymemory_email") {
            cfg.mymemory_email = val;
        } else if (key == "translate.online_api_url") {
            cfg.online_api_url = val;
        } else if (key == "translate.online_api_key") {
            cfg.online_api_key = val;
        } else if (key == "translate.local_http_url") {
            cfg.local_http_url = val;
        } else if (key == "translate.local_http_model") {
            cfg.local_http_model = val;
        } else if (key == "translate.llamacpp_exe") {
            cfg.llamacpp_exe = val;
        } else if (key == "translate.llamacpp_model") {
            cfg.llamacpp_model = val;
        } else if (key == "ai.api_url") {
            cfg.ai_api_url = val;
        } else if (key == "ai.api_key") {
            cfg.ai_api_key = val;
        } else if (key == "ai.model") {
            cfg.ai_model = val;
        } else if (key == "external.cli.enabled") {
            cfg.external_cli = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "external.http.enabled") {
            cfg.external_http = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "external.dll.enabled") {
            cfg.external_dll = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "external.http.port") {
            cfg.external_http_port = val;
        } else if (key == "external.http.bind") {
            cfg.external_http_bind = val;
        }
    }
    return true;
}

// 将配置写入 key=value 文本文件（全部 37 个 key）
bool saveConfig(const std::string& path, const AppConfig& cfg) {
    std::ofstream fout(path);
    if (!fout) return false;

    fout << "engine=" << engineToStr(cfg.engine) << "\n";
    fout << "ai.provider=" << aiProviderToStr(cfg.ai_provider) << "\n";
    fout << "translate.backend=" << translateBackendToStr(cfg.translate_backend) << "\n";
    fout << "translate.enabled=" << (cfg.enable_translate ? "1" : "0") << "\n";
    fout << "translate.source_lang=" << cfg.source_lang << "\n";
    fout << "translate.target_lang=" << cfg.target_lang << "\n";
    fout << "ui.auto_copy=" << (cfg.auto_copy ? "1" : "0") << "\n";
    fout << "ui.font_size=" << cfg.font_size << "\n";
    fout << "ui.tray_on_close=" << (cfg.tray_on_close ? "1" : "0") << "\n";
    fout << "ui.toast_duration_sec=" << cfg.toast_duration_sec << "\n";
    fout << "ui.toast_font_size_line1=" << cfg.toast_font_size_line1 << "\n";
    fout << "ui.toast_font_size=" << cfg.toast_font_size << "\n";
    fout << "paths.venv_python=" << cfg.venv_python << "\n";
    fout << "paths.tiny_worker=" << cfg.tiny_worker << "\n";
    fout << "paths.tiny_model_dir=" << cfg.tiny_model_dir << "\n";
    fout << "paths.paddle_exe=" << cfg.paddle_exe << "\n";
    fout << "paths.paddle_model_dir=" << cfg.paddle_model_dir << "\n";
    fout << "paths.onnx_model_dir=" << cfg.onnx_model_dir << "\n";
    fout << "paths.onnx_runtime=" << cfg.onnx_runtime << "\n";
    fout << "det.tile_size=" << cfg.det_tile_size << "\n";
    fout << "rec.refine=" << (cfg.rec_refine ? "1" : "0") << "\n";
    fout << "rec.refine_threshold=" << cfg.rec_refine_threshold << "\n";
    fout << "translate.mymemory_email=" << cfg.mymemory_email << "\n";
    fout << "translate.online_api_url=" << cfg.online_api_url << "\n";
    fout << "translate.online_api_key=" << cfg.online_api_key << "\n";
    fout << "translate.local_http_url=" << cfg.local_http_url << "\n";
    fout << "translate.local_http_model=" << cfg.local_http_model << "\n";
    fout << "translate.llamacpp_exe=" << cfg.llamacpp_exe << "\n";
    fout << "translate.llamacpp_model=" << cfg.llamacpp_model << "\n";
    fout << "ai.api_url=" << cfg.ai_api_url << "\n";
    fout << "ai.api_key=" << cfg.ai_api_key << "\n";
    fout << "ai.model=" << cfg.ai_model << "\n";
    fout << "external.cli.enabled=" << (cfg.external_cli ? "1" : "0") << "\n";
    fout << "external.http.enabled=" << (cfg.external_http ? "1" : "0") << "\n";
    fout << "external.dll.enabled=" << (cfg.external_dll ? "1" : "0") << "\n";
    fout << "external.http.port=" << cfg.external_http_port << "\n";
    fout << "external.http.bind=" << cfg.external_http_bind << "\n";

    return true;
}

} // namespace ocr_qf
