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

// ════════════════════ 配置校验（步骤 G：钳制/回落规则集中化）════════════════════
// 设计原则：
//   1. 数值型键的统一规则——非法/负值回落「关闭/默认」语义（0 / 默认值），
//      正数钳制到文档声明范围；枚举/字符串/开关字段不校验（解析失败已回落）。
//   2. loadConfig 与 saveConfig 双入口都跑一遍 validateConfig：
//      手改 config.ini 的越界值在 loadConfig 末尾被钳制；代码（含 GUI onChange）
//      写入的非法值在 saveConfig 入口被兜底，落盘文件永远合法。
//   3. GUI 设置页 onChange 复用同一批 clamp 函数与 kClamp* 常量，
//      「UI 钳制 / 文档声明 / loadConfig 回落」三处永远一致，改范围只改一处。

int clampTileSize(int v) {
    // 0 = 关闭（整图检测）保留语义；负值回落 0；正数钳 64~4096。
    if (v <= 0) return 0;
    return std::max(kClampTileMin, std::min(kClampTileMax, v));
}

double clampRefineThreshold(double v) {
    // 二次识别阈值：钳 0.1~0.99（误设 0/1 会失去触发意义）。
    return std::max(kClampRefineThrMin, std::min(kClampRefineThrMax, v));
}

int clampIntraThreads(int v) {
    // 0 = 自动（不设置，ORT 默认=物理核数）；负值回落 0；正数钳 1~256。
    if (v <= 0) return 0;
    return std::max(kClampThreadsMin, std::min(kClampThreadsMax, v));
}

int clampGraphOpt(int v) {
    // 图优化等级仅接受 0（ORT_ALL）/1（ORT_EXTENDED），其余回落 0。
    return (v == 1) ? 1 : 0;
}

void validateConfig(AppConfig& cfg) {
    // 数值字段（其余字段无合法域概念，不做处理）：
    cfg.det_tile_size        = clampTileSize(cfg.det_tile_size);
    cfg.rec_refine_threshold = clampRefineThreshold(cfg.rec_refine_threshold);
    cfg.rec_intra_threads    = clampIntraThreads(cfg.rec_intra_threads);
    cfg.rec_graph_opt        = clampGraphOpt(cfg.rec_graph_opt);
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
        } else if (key == "ui.toast_enabled") {
            // 识别成功提示弹窗总开关。旧配置无此键时保持默认开启（true），
            // 行为与升级前一致；显式写 0 才关闭。
            cfg.toast_enabled = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "ui.font_size") {
            try { cfg.font_size = std::stof(val); } catch (...) {}
        } else if (key == "ui.theme") {
            // 界面主题名称。非法值保持默认（Blue），不中断配置加载。
            // 枚举解析在 app/ui/ui_theme.* 的 uiThemeNameFromStr 中完成，
            // 此处只做字符串透传（config 层不依赖 UI 层）。
            cfg.ui_theme = val;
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
            // 钳制规则集中于 clampTileSize（64~4096，0=关闭）。
            try { cfg.det_tile_size = clampTileSize(std::stoi(val)); }
            catch (...) { cfg.det_tile_size = 0; }
        } else if (key == "rec.refine") {
            cfg.rec_refine = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "rec.refine_threshold") {
            // 二次识别置信度阈值。非法值回落默认 0.75；合法范围钳制 0.1~0.99
            //（规则集中于 clampRefineThreshold）。
            try { cfg.rec_refine_threshold = clampRefineThreshold(std::stod(val)); }
            catch (...) { cfg.rec_refine_threshold = 0.75; }
        } else if (key == "rec.enhance") {
            // 低置信块定向增强预处理开关（灰度化 + CLAHE）。
            cfg.rec_enhance = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "rec.intra_threads") {
            // ORT intra-op 线程数。非法/负值回落 0（ORT 默认=物理核数）。
            // 钳制规则集中于 clampIntraThreads（1~256，0=自动）。
            try { cfg.rec_intra_threads = clampIntraThreads(std::stoi(val)); }
            catch (...) { cfg.rec_intra_threads = 0; }
        } else if (key == "rec.graph_opt") {
            // 图优化等级：仅接受 0（ORT_ALL）/1（ORT_EXTENDED），其余回落 0
            //（规则集中于 clampGraphOpt）。
            try { cfg.rec_graph_opt = clampGraphOpt(std::stoi(val)); }
            catch (...) { cfg.rec_graph_opt = 0; }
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
    // 步骤 G：整体校验兜底——无论哪个键、以何种路径进入 cfg，
    // 数值字段最终都收敛到合法域（手改 config.ini 的越界值在此被钳制）。
    validateConfig(cfg);
    return true;
}

// 将配置写入 key=value 文本文件（全部 42 个 key）
bool saveConfig(const std::string& path, const AppConfig& cfg) {
    std::ofstream fout(path);
    if (!fout) return false;

    // 步骤 G：落盘前兜底校验——代码（含 GUI onChange 路径）写入的非法值
    // 在此被钳制，保证 config.ini 永远合法。cfg 为 const 引用，
    // 用局部副本 safe 校验后写出（saveConfig 幂等：合法值不受影响）。
    AppConfig safe = cfg;
    validateConfig(safe);

    fout << "engine=" << engineToStr(safe.engine) << "\n";
    fout << "ai.provider=" << aiProviderToStr(safe.ai_provider) << "\n";
    fout << "translate.backend=" << translateBackendToStr(safe.translate_backend) << "\n";
    fout << "translate.enabled=" << (safe.enable_translate ? "1" : "0") << "\n";
    fout << "translate.source_lang=" << safe.source_lang << "\n";
    fout << "translate.target_lang=" << safe.target_lang << "\n";
    fout << "ui.auto_copy=" << (safe.auto_copy ? "1" : "0") << "\n";
    fout << "ui.toast_enabled=" << (safe.toast_enabled ? "1" : "0") << "\n";
    fout << "ui.font_size=" << safe.font_size << "\n";
    fout << "ui.theme=" << safe.ui_theme << "\n";
    fout << "ui.tray_on_close=" << (safe.tray_on_close ? "1" : "0") << "\n";
    fout << "ui.toast_duration_sec=" << safe.toast_duration_sec << "\n";
    fout << "ui.toast_font_size_line1=" << safe.toast_font_size_line1 << "\n";
    fout << "ui.toast_font_size=" << safe.toast_font_size << "\n";
    fout << "paths.venv_python=" << safe.venv_python << "\n";
    fout << "paths.tiny_worker=" << safe.tiny_worker << "\n";
    fout << "paths.tiny_model_dir=" << safe.tiny_model_dir << "\n";
    fout << "paths.paddle_exe=" << safe.paddle_exe << "\n";
    fout << "paths.paddle_model_dir=" << safe.paddle_model_dir << "\n";
    fout << "paths.onnx_model_dir=" << safe.onnx_model_dir << "\n";
    fout << "paths.onnx_runtime=" << safe.onnx_runtime << "\n";
    fout << "det.tile_size=" << safe.det_tile_size << "\n";
    fout << "rec.refine=" << (safe.rec_refine ? "1" : "0") << "\n";
    fout << "rec.refine_threshold=" << safe.rec_refine_threshold << "\n";
    fout << "rec.enhance=" << (safe.rec_enhance ? "1" : "0") << "\n";
    fout << "rec.intra_threads=" << safe.rec_intra_threads << "\n";
    fout << "rec.graph_opt=" << safe.rec_graph_opt << "\n";
    fout << "translate.mymemory_email=" << safe.mymemory_email << "\n";
    fout << "translate.online_api_url=" << safe.online_api_url << "\n";
    fout << "translate.online_api_key=" << safe.online_api_key << "\n";
    fout << "translate.local_http_url=" << safe.local_http_url << "\n";
    fout << "translate.local_http_model=" << safe.local_http_model << "\n";
    fout << "translate.llamacpp_exe=" << safe.llamacpp_exe << "\n";
    fout << "translate.llamacpp_model=" << safe.llamacpp_model << "\n";
    fout << "ai.api_url=" << safe.ai_api_url << "\n";
    fout << "ai.api_key=" << safe.ai_api_key << "\n";
    fout << "ai.model=" << safe.ai_model << "\n";
    fout << "external.cli.enabled=" << (safe.external_cli ? "1" : "0") << "\n";
    fout << "external.http.enabled=" << (safe.external_http ? "1" : "0") << "\n";
    fout << "external.dll.enabled=" << (safe.external_dll ? "1" : "0") << "\n";
    fout << "external.http.port=" << safe.external_http_port << "\n";
    fout << "external.http.bind=" << safe.external_http_bind << "\n";

    return true;
}

} // namespace ocr_qf
