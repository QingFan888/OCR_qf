#pragma once
#include <string>

namespace ocr_qf {

enum class EngineType { Tiny, Paddle, AI, Onnx };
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
    // 识别成功提示弹窗：持续时长（秒，最小单位 0.5 秒），0 表示不弹
    float toast_duration_sec = 3.0f;
    // 识别成功提示弹窗：第一行（"已复制到剪贴板 时间"）字号
    float toast_font_size_line1 = 11.0f;
    // 识别成功提示弹窗：第二行（识别文本）字号
    float toast_font_size = 12.0f;
    std::string source_lang = "auto";
    std::string target_lang = "zh-CN";
    // 结果文本字号（逻辑像素），可在「设置」页用滑块调整，自动保存到 config.ini
    float font_size = 13.0f;
    // 关闭时最小化到系统托盘（而非退出）。开启后点窗口「X」缩进托盘，
    // 仅托盘右键「退出」才真正退出；关闭则点「X」直接退出。默认开启。
    bool tray_on_close = true;
    std::string venv_python, tiny_worker, tiny_model_dir;
    std::string paddle_exe, paddle_model_dir;
    // OnnxEngine（原生 C++ ORT）：模型目录与 onnxruntime.dll 路径
    std::string onnx_model_dir;   // 默认 assets/models/PP-OCRv6_tiny（含 det/det.onnx, rec/rec.onnx）
    std::string onnx_runtime;     // onnxruntime.dll 路径（空则按 runtime/onnxruntime.dll 探测）
    // onnx 分块检测（det tiling）块大小（像素边长）。
    // 0 = 关闭（整图检测，原有行为）；>0 时大图按该边长切带重叠（重叠=块/4）的块
    // 分别过 det 再跨块去重合并，绕开 det 960px 缩放上限导致的小字漏检。
    // 推荐默认 512。仅 onnx 引擎生效，其他引擎忽略。
    int det_tile_size = 0;
    // ── 二次识别（rec refine，仅 onnx 引擎生效）──
    // 开启后：首次识别中置信度低于 refine_threshold 的块，用放大后的 crop
    // 再识别一次；二次结果更可信才替换原块。高置信块直通、零额外开销；
    // 全部低置信块合并为一次 rec 调用（总识别调用 ≤2 次）。
    bool rec_refine = false;
    // 置信度阈值（0.1~0.99，默认 0.75）。低于该值的块触发二次识别。
    double rec_refine_threshold = 0.75;
    std::string mymemory_email, online_api_url, online_api_key;
    std::string local_http_url, local_http_model;
    std::string llamacpp_exe, llamacpp_model;
    std::string ai_api_url, ai_api_key, ai_model;
    // ── 外部入口开关（由 UI「外部入口」设置页控制）──
    // 关闭后：统一入口 OCR_qf.exe 拒绝分发到对应形态；DLL 的 ocr_qf_init 拒绝初始化。
    // 默认全部开启，保证旧 config.ini（无这些键）行为不变。
    bool external_cli = true;
    bool external_http = true;
    bool external_dll = true;
    // ── HTTP 服务地址（由 UI「外部入口」设置页控制，可修改以避免端口冲突）──
    // external.http.port 为字符串（UI 输入框绑定）；HTTP 服务解析为整数，
    // 命令行 --port/--bind 优先级高于配置值。
    std::string external_http_port = "8080";
    std::string external_http_bind = "127.0.0.1";
};

AppConfig defaultConfig();
bool loadConfig(const std::string& path, AppConfig& cfg);
bool saveConfig(const std::string& path, const AppConfig& cfg);

} // namespace ocr_qf
