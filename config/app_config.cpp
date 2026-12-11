#include "app_config.hpp"
#include <fstream>
#include <sstream>
#include <string>
#include <map>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>        // std::isfinite：validateConfig 的 NaN 防护（C1）
#include <condition_variable>
#include <cstdio>
#include <filesystem>   // 2026-12-11：saveConfig 原子替换用 std::filesystem::rename（零 Win32 依赖）
#include <mutex>
#include <thread>

namespace ocr_qf {

// 去除行首尾空白
static std::string trim(const std::string& s) {
    auto start = s.find_first_not_of(" \t");
    if (start == std::string::npos) return "";
    auto end = s.find_last_not_of(" \t");
    return s.substr(start, end - start + 1);
}

// ---- 枚举 <-> 字符串 ----
// 新增引擎时在此补映射（与 EngineType 枚举、kEngineNames 名字表保持同步，
// session_json_test 用例 6 校验三者一致性）。
static bool strToEngine(const std::string& s, EngineType& out) {
    if (s == "AI")     { out = EngineType::AI;     return true; }
    if (s == "Onnx")   { out = EngineType::Onnx;   return true; }
    return false;
}
static std::string engineToStr(EngineType e) {
    switch (e) {
        case EngineType::AI:     return "AI";
        case EngineType::Onnx:   return "Onnx";
    }
    return "Onnx";
}

// ⚠ 2026-12-10：strToAiProvider / aiProviderToStr 已删除（AiProvider 枚举移除）。
// 5 家服务商全走 OpenAI 兼容接口，ai.provider 无任何消费点，属死配置。
// 旧 config.ini 里残留的 ai.provider=xxx 行会落到 loadConfig 的「无匹配键」
// 路径（逐键 if-else 链尾无 else，不匹配即跳过），静默忽略、不报错。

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
    // 0 = 自动（不设置，ORT 默认=逻辑核数）；负值回落 0；正数钳 1~256。
    if (v <= 0) return 0;
    return std::max(kClampThreadsMin, std::min(kClampThreadsMax, v));
}

int clampAiRefineMaxBlocks(int v) {
    // 低置信块 AI 复核的块数上限（2026-12-10）：钳 1~20。
    // 0/负值无意义（关闭复核用开关 ai.refine_enabled，不是块数），回落默认 5。
    if (v <= 0) return 5;
    return std::max(kClampAiRefineMaxMin, std::min(kClampAiRefineMaxMax, v));
}

// 「自动」线程数归一（2026-12-10，方案 A）。
// 背景：rec.intra_threads=0 时 ORT 按**逻辑核数**建 intra-op 线程池，且该
// 线程池随 CreateSession 创建后**进程生命周期常驻**（idle 也占调度配额与
// 内存带宽）。核多的机器上表现为「GUI 卡顿、其他程序抢不到核」。
// 归一规则：
//   · v > 0  → 原样返回（用户显式配置的值一律尊重，不被上限覆盖）；
//   · v == 0 → min(逻辑核数, kAutoIntraThreadsCap)。
// 逻辑核数用 std::thread::hardware_concurrency()（C++11 标准接口，Windows 上
// 即 GetLogicalProcessorInformation 的口径，与 ORT 默认线程数一致）；取不到
// （返回 0，极端情况）时回落 cap 本身——cap 是保守值，宁可少铺线程也不铺满。
int resolveIntraThreads(int v) {
    if (v > 0) return v;
    int logical = static_cast<int>(std::thread::hardware_concurrency());
    if (logical <= 0) logical = kAutoIntraThreadsCap;   // 取不到 → 直接用 cap
    return std::min(logical, kAutoIntraThreadsCap);
}

int clampGraphOpt(int v) {
    // 图优化等级仅接受 0（ORT_ALL）/1（ORT_EXTENDED），其余回落 0。
    return (v == 1) ? 1 : 0;
}

int clampArenaLimitMb(int v) {
    // ORT 内存 arena 上限（MB）：0=关闭上界（保持 arena 无限扩容的旧行为）；
    // 负值回落 0；正数钳 kClampArenaMin~kClampArenaMax（256~16384）。
    if (v <= 0) return 0;
    return std::max(kClampArenaMin, std::min(kClampArenaMax, v));
}

float clampFontSize(float v) {
    // 界面基准字号：钳 10~40（与设置页 slider .range(10,40) 一致）。
    // 越界值（如手改 config.ini 写 1000）会导致全界面字号异常，必须收敛。
    return std::max(kClampFontSizeMin, std::min(kClampFontSizeMax, v));
}

float clampToastDuration(float v) {
    // 提示弹窗时长：0=不弹（保留语义）；负值回落 0；正数钳 0~10 秒。
    if (v <= 0.0f) return 0.0f;
    return std::min(kClampToastDurMax, v);
}

float clampToastFontSize(float v) {
    // 提示弹窗字号：钳 8~48（与设置页 slider .range(8,48) 一致）。
    return std::max(kClampToastFsMin, std::min(kClampToastFsMax, v));
}

int clampCaptureTimeout(int v) {
    // HTTP 交互式截图超时（2026-12-09）：非正值回落默认 60 秒
    // （语义同 clampTileSize 的「0=关闭→回落默认」：负值/零都是无意义输入）；
    // 正数钳 10~300。下限 10 秒保证用户来得及看清覆盖层并开始框选，
    // 上限 300 秒避免 HTTP 连接线程被长期占用。
    if (v <= 0) return kClampCaptureTimeoutDefault;
    return std::max(kClampCaptureTimeoutMin, std::min(kClampCaptureTimeoutMax, v));
}

// ── external.http.port 格式校验（2026-12-08，C2）──
bool validHttpPort(const std::string& portStr) {
    // 规则：纯数字（无前导零/空白/符号）、1~65535。
    // 与 core/url_utils.hpp 的 parseUrlPort 同源：越界/前导零/非数字判非法。
    if (portStr.empty()) return false;
    if (portStr.size() > 1 && portStr[0] == '0') return false;  // 前导零
    long v = 0;
    for (char c : portStr) {
        if (c < '0' || c > '9') return false;  // 非数字（含负号/空格/字母）
        v = v * 10 + (c - '0');
        if (v > kHttpPortMax) return false;    // 提前防溢出
    }
    return v >= kHttpPortMin && v <= kHttpPortMax;
}

void validateConfig(AppConfig& cfg) {
    // 数值字段（其余字段无合法域概念，不做处理）：
    cfg.det_tile_size        = clampTileSize(cfg.det_tile_size);
    cfg.rec_refine_threshold = clampRefineThreshold(cfg.rec_refine_threshold);
    cfg.rec_intra_threads    = clampIntraThreads(cfg.rec_intra_threads);
    cfg.rec_graph_opt        = clampGraphOpt(cfg.rec_graph_opt);
    cfg.rec_arena_limit_mb   = clampArenaLimitMb(cfg.rec_arena_limit_mb);
    // 低置信块 AI 复核（2026-12-10）：阈值复用 refine 的 0.1~0.99 钳制；
    // NaN 防护同 font_size 的处理（std::min/max 对 NaN 行为不确定）。
    if (std::isfinite(cfg.ai_refine_threshold)) cfg.ai_refine_threshold = clampRefineThreshold(cfg.ai_refine_threshold);
    else                                         cfg.ai_refine_threshold = 0.9;
    cfg.ai_refine_max_blocks = clampAiRefineMaxBlocks(cfg.ai_refine_max_blocks);
    // UI 字号/时长（2026-12-08，C1）：手改 config.ini 的越界值在此被钳制。
    // NaN 防护：std::min/max 对 NaN 的行为不确定（比较均为 false），
    // 先做一次区间判断，非有限值一律回落默认（13/3/11/12），与
    // loadConfig 的「stof 失败保持默认」语义一致。
    if (std::isfinite(cfg.font_size))            cfg.font_size = clampFontSize(cfg.font_size);
    else                                         cfg.font_size = 13.0f;
    if (std::isfinite(cfg.toast_duration_sec))   cfg.toast_duration_sec = clampToastDuration(cfg.toast_duration_sec);
    else                                         cfg.toast_duration_sec = 3.0f;
    if (std::isfinite(cfg.toast_font_size_line1)) cfg.toast_font_size_line1 = clampToastFontSize(cfg.toast_font_size_line1);
    else                                         cfg.toast_font_size_line1 = 11.0f;
    if (std::isfinite(cfg.toast_font_size))      cfg.toast_font_size = clampToastFontSize(cfg.toast_font_size);
    else                                         cfg.toast_font_size = 12.0f;
    // external.http.port（2026-12-08，C2）：字符串字段，非法（非数字/越界）
    // 回落默认 8080。该字段存为字符串供 UI 输入框绑定，但落盘/消费前
    // 必须保证合法——否则 HTTP 服务 atoi 后静默回落，用户无感知。
    if (!validHttpPort(cfg.external_http_port)) cfg.external_http_port = std::to_string(kHttpPortDefault);
    // external.http.capture_timeout_sec（2026-12-09）：交互式截图超时，
    // 钳 10~300（手改 config.ini 的越界值在此被收敛）。
    cfg.external_http_capture_timeout_sec = clampCaptureTimeout(cfg.external_http_capture_timeout_sec);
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
        // 2026-12-11 设置界面重构：坏行容错——无 '=' 的行静默跳过，
        // 不再让整份配置作废。旧实现 `return false` 的后果：进程异常退出
        // （或 saveConfig 非原子写被截断）留下的半截/畸形 config.ini 会让
        // 全部设置回退默认值，用户感知即「设置项无法正确读取」。
        // 现在单行坏数据只影响该行，其余键照常解析。
        if (pos == std::string::npos) continue;

        std::string key = trim(line.substr(0, pos));
        std::string val = trim(line.substr(pos + 1));

        if (key == "engine") {
            // 2026-12-09：已移除的引擎名（Tiny/Paddle）不再让整份配置加载失败，
            // 而是静默回落默认值 Onnx——旧 config.ini 升级后照常启动。
            // 2026-12-11：拼写错误同样静默回落默认引擎（不再 return false），
            // 与「坏行容错」语义一致：单键非法只影响该键。
            if (!strToEngine(val, cfg.engine)) {
                cfg.engine = EngineType::Onnx;  // 历史引擎名/非法值 → 默认引擎
            }
        // ⚠ 2026-12-10：原 "ai.provider" 分支已删除（AiProvider 枚举移除，
        // 5 家服务商全走 OpenAI 兼容接口，该键无任何消费点）。旧 config.ini 里
        // 残留的 ai.provider=xxx 行现在落到链尾的「无匹配」路径——与任何其他
        // 废弃键（如历史上的 tiny/paddle 路径键）行为一致：静默忽略、不报错、
        // 不影响其余键解析。**不要**为它单加一个空分支：那会传递「此键仍受支持」
        // 的错误信号，且 config/ 是底层库（CLI/HTTP/DLL 都链接），打不了
        // app/ 层的 diag::log（反向依赖破坏分层，且 diag 开关此时尚未启用）。
        } else if (key == "translate.backend") {
            // 2026-12-11：非法后端名静默保持默认（MyMemory），不再让整份配置作废。
            if (!strToTranslateBackend(val, cfg.translate_backend)) {
                cfg.translate_backend = TranslateBackend::MyMemory;
            }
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
            // 界面基准字号。非法文本（stof 抛异常）保持默认 13；
            // 越界值（含 NaN）由末尾 validateConfig 钳制（C1）。
            try { cfg.font_size = std::stof(val); } catch (...) {}
        } else if (key == "ui.theme") {
            // 界面主题名称。非法值保持默认（Blue），不中断配置加载。
            // 枚举解析在 app/ui/ui_theme.* 的 uiThemeNameFromStr 中完成，
            // 此处只做字符串透传（config 层不依赖 UI 层）。
            cfg.ui_theme = val;
        } else if (key == "ui.tray_on_close") {
            cfg.tray_on_close = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "ui.toast_duration_sec") {
            // 提示弹窗时长（秒）。非法文本保持默认 3；越界/NaN 由
            // validateConfig 钳制（0=不弹保留；正数钳 0~10，C1）。
            try { cfg.toast_duration_sec = std::stof(val); } catch (...) {}
        } else if (key == "ui.toast_font_size_line1") {
            // 弹窗第一行字号。非法文本保持默认 11；越界/NaN 由
            // validateConfig 钳制到 8~48（C1）。
            try { cfg.toast_font_size_line1 = std::stof(val); } catch (...) {}
        } else if (key == "ui.toast_font_size") {
            // 弹窗第二行字号。非法文本保持默认 12；越界/NaN 由
            // validateConfig 钳制到 8~48（C1）。
            try { cfg.toast_font_size = std::stof(val); } catch (...) {}
        } else if (key == "paths.venv_python" || key == "paths.tiny_worker" ||
                   key == "paths.tiny_model_dir" || key == "paths.paddle_exe" ||
                   key == "paths.paddle_model_dir") {
            // 2026-12-09：tiny/paddle 路线移除，旧配置残留键静默忽略
            //（不报错、不写回，保证旧 config.ini 升级后照常启动）。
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
            // ORT intra-op 线程数。非法/负值回落 0（自动：引擎 start 时经
            // resolveIntraThreads 归一到 min(逻辑核数, kAutoIntraThreadsCap=8)）。
            // 钳制规则集中于 clampIntraThreads（1~256，0=自动）。
            try { cfg.rec_intra_threads = clampIntraThreads(std::stoi(val)); }
            catch (...) { cfg.rec_intra_threads = 0; }
        } else if (key == "rec.graph_opt") {
            // 图优化等级：仅接受 0（ORT_ALL）/1（ORT_EXTENDED），其余回落 0
            //（规则集中于 clampGraphOpt）。
            try { cfg.rec_graph_opt = clampGraphOpt(std::stoi(val)); }
            catch (...) { cfg.rec_graph_opt = 0; }
        } else if (key == "rec.arena_limit_mb") {
            // ORT 内存 arena 上限（MB）：0=关闭上界（旧行为）；正数钳 256~16384。
            // 非法/负值回落 0。钳制规则集中于 clampArenaLimitMb。
            try { cfg.rec_arena_limit_mb = clampArenaLimitMb(std::stoi(val)); }
            catch (...) { cfg.rec_arena_limit_mb = 0; }
        } else if (key == "translate.mymemory_email") {
            cfg.mymemory_email = val;
        } else if (key == "translate.online_api_url") {
            cfg.online_api_url = val;
        } else if (key == "translate.online_api_key") {
            cfg.online_api_key = val;
        } else if (key == "translate.online_api_model") {
            // 翻译「在线 API」后端的模型名（2026-12-10 新增）。此前
            // OnlineApiTranslator 借用 cfg_.ai_model，但翻译卡没有模型名输入框，
            // 用户拿 AI 卡的视觉模型名（qwen2.5-vl 等）去翻译文本会失败/乱码。
            // 旧配置无此键时保持空串，翻译层回落到「借 ai_model」的旧行为。
            cfg.online_api_model = val;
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
        } else if (key == "ai.refine_enabled") {
            // 低置信块 AI 复核开关（2026-12-10 新增，默认关）：
            // onnx 识别 + refine 后仍低的块裁小图交 AI 视觉模型重读。
            cfg.ai_refine_enabled = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "ai.refine_threshold") {
            // 触发阈值：钳 0.1~0.99（复用 clampRefineThreshold）；非法回落默认 0.9。
            try { cfg.ai_refine_threshold = clampRefineThreshold(std::stod(val)); }
            catch (...) { cfg.ai_refine_threshold = 0.9; }
        } else if (key == "ai.refine_max_blocks") {
            // 单次最多复核块数：钳 1~20；非法/0 回落默认 5。
            try { cfg.ai_refine_max_blocks = clampAiRefineMaxBlocks(std::stoi(val)); }
            catch (...) { cfg.ai_refine_max_blocks = 5; }
        } else if (key == "security.allow_invalid_cert") {
            // TLS 证书校验放宽开关（P0-SEC1）。默认 false=严格校验；
            // 仅企业代理/自签场景显式写 1 才放宽（只影响 HTTPS 请求）。
            cfg.allow_invalid_cert = (val == "1" || val == "true" || val == "True" || val == "yes");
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
        } else if (key == "external.http.token") {
            // HTTP 服务访问令牌（P0-1）。非回环 bind 时必填，
            // 由 http/main.cpp 启动时强制校验（fail-closed）。
            cfg.external_http_token = val;
        } else if (key == "external.http.interactive_capture") {
            // HTTP 交互式截图开关（2026-12-09）。默认 false；
            // 旧配置无此键保持默认（关闭），行为与旧版一致。
            cfg.external_http_interactive_capture =
                (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "external.http.capture_timeout_sec") {
            // 交互式截图超时秒数（2026-12-09）。非法文本（atoi→0）交给
            // clampCaptureTimeout 回落默认 60——「abc」与「99999」走同一条
            // 钳制路径，语义恰好都对（0 视为无意义输入），不必引入额外校验函数。
            cfg.external_http_capture_timeout_sec = atoi(val.c_str());
        } else if (key == "external.http.no_window") {
            // HTTP 服务控制台窗口隐藏（2026-12-09）。**默认 true=隐藏**
            //（2026-12-10 起）；旧配置显式写 0 时仍显示窗口（尊重用户选择）。
            cfg.external_http_no_window = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "external.http.follow_ui") {
            // HTTP 服务跟随 UI 同开同关（2026-12-10）。默认 false=不跟随；
            // 旧配置无此键保持默认（不跟随），行为与旧版一致。
            cfg.external_http_follow_ui = (val == "1" || val == "true" || val == "True" || val == "yes");
        } else if (key == "diag.enabled") {
            // 诊断日志开关（P2-5）。默认 false；旧配置无此键保持默认。
            cfg.diag_enabled = (val == "1" || val == "true" || val == "True" || val == "yes");
        }
    }
    // 步骤 G：整体校验兜底——无论哪个键、以何种路径进入 cfg，
    // 数值字段最终都收敛到合法域（手改 config.ini 的越界值在此被钳制）。
    validateConfig(cfg);
    return true;
}

// 将配置写入 key=value 文本文件（全部 43 个 key，含 security.allow_invalid_cert、
// external.http.token 与 diag.enabled）
//
// 2026-12-11 设置界面重构：原子写——先写临时文件 path+".tmp"，全部键写成功
// （检查流状态）后再 MoveFileEx(MOVEFILE_REPLACE_EXISTING) 替换正式文件。
// 旧实现直接ofstream截断写正式文件：进程在写入中途退出/崩溃会留下半截
// config.ini，配合 loadConfig 的坏行容错（见上）以前是「整份回退默认」，
// 现在是「半截文件至少能读出已写部分」。原子写从源头消灭半截文件。
bool saveConfig(const std::string& path, const AppConfig& cfg) {
    const std::string tmpPath = path + ".tmp";
    std::ofstream fout(tmpPath, std::ios::binary | std::ios::trunc);
    if (!fout) return false;

    // 步骤 G：落盘前兜底校验——代码（含 GUI onChange 路径）写入的非法值
    // 在此被钳制，保证 config.ini 永远合法。cfg 为 const 引用，
    // 用局部副本 safe 校验后写出（saveConfig 幂等：合法值不受影响）。
    AppConfig safe = cfg;
    validateConfig(safe);

    fout << "engine=" << engineToStr(safe.engine) << "\n";
    // ⚠ 2026-12-10：不再落盘 ai.provider（AiProvider 枚举已删除，该键无消费点）。
    // 旧 config.ini 里的残留行在下次 saveConfig 时被自然抹掉（整份重写），
    // 无需迁移代码。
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
    fout << "paths.onnx_model_dir=" << safe.onnx_model_dir << "\n";
    fout << "paths.onnx_runtime=" << safe.onnx_runtime << "\n";
    fout << "det.tile_size=" << safe.det_tile_size << "\n";
    fout << "rec.refine=" << (safe.rec_refine ? "1" : "0") << "\n";
    fout << "rec.refine_threshold=" << safe.rec_refine_threshold << "\n";
    fout << "rec.enhance=" << (safe.rec_enhance ? "1" : "0") << "\n";
    fout << "rec.intra_threads=" << safe.rec_intra_threads << "\n";
    fout << "rec.graph_opt=" << safe.rec_graph_opt << "\n";
    fout << "rec.arena_limit_mb=" << safe.rec_arena_limit_mb << "\n";
    fout << "translate.mymemory_email=" << safe.mymemory_email << "\n";
    fout << "translate.online_api_url=" << safe.online_api_url << "\n";
    fout << "translate.online_api_key=" << safe.online_api_key << "\n";
    // 翻译「在线 API」后端的模型名（2026-12-10 新增，与 local_http_model /
    // llamacpp_model 对称）。空串也照写——loadConfig 读到空串即保持空，
    // 翻译层据此回落「借 ai_model」的旧行为，round-trip 一致。
    fout << "translate.online_api_model=" << safe.online_api_model << "\n";
    fout << "translate.local_http_url=" << safe.local_http_url << "\n";
    fout << "translate.local_http_model=" << safe.local_http_model << "\n";
    fout << "translate.llamacpp_exe=" << safe.llamacpp_exe << "\n";
    fout << "translate.llamacpp_model=" << safe.llamacpp_model << "\n";
    fout << "ai.api_url=" << safe.ai_api_url << "\n";
    fout << "ai.api_key=" << safe.ai_api_key << "\n";
    fout << "ai.model=" << safe.ai_model << "\n";
    // 低置信块 AI 复核（2026-12-10 新增）：开关 + 阈值 + 块数上限。
    fout << "ai.refine_enabled=" << (safe.ai_refine_enabled ? "1" : "0") << "\n";
    fout << "ai.refine_threshold=" << safe.ai_refine_threshold << "\n";
    fout << "ai.refine_max_blocks=" << safe.ai_refine_max_blocks << "\n";
    fout << "security.allow_invalid_cert=" << (safe.allow_invalid_cert ? "1" : "0") << "\n";
    fout << "external.cli.enabled=" << (safe.external_cli ? "1" : "0") << "\n";
    fout << "external.http.enabled=" << (safe.external_http ? "1" : "0") << "\n";
    fout << "external.dll.enabled=" << (safe.external_dll ? "1" : "0") << "\n";
    fout << "external.http.port=" << safe.external_http_port << "\n";
    fout << "external.http.bind=" << safe.external_http_bind << "\n";
    fout << "external.http.token=" << safe.external_http_token << "\n";
    // HTTP 交互式截图（2026-12-09）：开关 + 超时秒数。
    // 超时值已由 validateConfig 钳制到 10~300，落盘必合法。
    fout << "external.http.interactive_capture="
         << (safe.external_http_interactive_capture ? "1" : "0") << "\n";
    fout << "external.http.capture_timeout_sec="
         << safe.external_http_capture_timeout_sec << "\n";
    // HTTP 服务控制台窗口隐藏（2026-12-09）：默认 true=隐藏（2026-12-10 起）。
    fout << "external.http.no_window="
         << (safe.external_http_no_window ? "1" : "0") << "\n";
    // HTTP 服务跟随 UI 同开同关（2026-12-10）：默认 false=不跟随。
    fout << "external.http.follow_ui="
         << (safe.external_http_follow_ui ? "1" : "0") << "\n";
    fout << "diag.enabled=" << (safe.diag_enabled ? "1" : "0") << "\n";

    // 2026-12-11：全部键写完后检查流状态，失败则清理临时文件、放弃替换
    //（正式文件保持旧内容，绝不会出现半截替换）。
    fout.flush();
    if (!fout.good()) {
        fout.close();
        std::remove(tmpPath.c_str());
        return false;
    }
    fout.close();

    // 原子替换：同目录 rename 在 Windows 上对「已存在目标」即原子覆盖
    //（底层 MoveFileEx + REPLACE_EXISTING），POSIX 上 rename 天然原子。
    // 选 std::filesystem::rename 而非直接 MoveFileExA：config/app_config.cpp
    // 被 GUI/CLI/HTTP/DLL/测试 8 个目标共用，属跨平台底层库，不应引入
    // <windows.h> 依赖（分层原则，与「config 层不打 app 层 diag::log」一致）。
    // 失败时（如目标被占用）保留临时文件供下次重试，正式文件不受损。
    std::error_code ec;
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        return false;
    }
    return true;
}

// ════════════════════ 配置写盘防抖（2026-12-08，P1-I4）════════════════════
// 滑块拖动/连续输入时，每次 onChange 同步写 config.ini 会产生密集磁盘 IO。
// 本实现把「请求」与「落盘」解耦：requestConfigSave 只记录最新请求并设置
// 静默期截止时间（300ms），后台 worker 在静默期结束或 flush 时一次性落盘。
// 语义保证：
//   · 最后一次请求必落盘（静默期到/flushConfigSave 强制落盘）；
//   · 落盘前经 validateConfig 兜底（与 saveConfig 同一校验）；
//   · 单 worker 线程（进程级），线程安全由 mutex + condition_variable 保证。
//
// 状态机（worker 视角）：
//   idle ──request──> 等待静默期（deadline = now + 300ms）
//        ──新 request──> 重置 deadline（连续输入期间持续累积）
//        ──deadline 到 / flush──> 取走最新 cfg 落盘，pending_ 复位
//   flush()：置 flushNow_ 唤醒 worker 立即落盘，然后等待 doneSeq_ 追上。
namespace {

// 后台防抖 worker：静默期 300ms，最后一次请求必落盘。
class ConfigSaveDebouncer {
public:
    // 记录最新配置 + 路径，设置静默期截止时间（新请求重置截止时间）。
    // 历史踩坑：request() 在持锁期间调用 cv_.notify_one() 会造成
    // 「notify → worker 立即醒来抢同一把锁 → 主线程还没释放锁 →
    // worker 空转等待」的竞态，在短生命周期进程里表现为启动即挂起。
    // 正确顺序：持锁更新状态 → 释放锁 → 再 notify。
    void request(const std::string& path, const AppConfig& cfg) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            path_ = path;
            cfg_ = cfg;
            pending_ = true;
            ++requestSeq_;   // 递增请求序列（flush 等待以此为准）
            deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
        }
        cv_.notify_one();
        ensureWorker();
    }

    // 立即落盘所有挂起请求（幂等；进程退出/重启前调用兜底）。
    // 等待目标：doneSeq_ 追上发起 flush 时刻的 requestSeq_ 快照。
    // 历史踩坑 1：谓词若比较「实时的」requestSeq_，flush 落盘后主线程
    //   再发新 request 会使谓词再次变假 → 假死循环。必须快照。
    // 历史踩坑 2：worker 在锁内置 doneSeq_ 后、锁外 saveConfig 完成前
    //   notify，flush 被唤醒时磁盘上还没有文件 → loadConfig 读不到。
    //   因此 doneSeq_ 的推进（含 notify）必须放在 saveConfig **之后**，
    //   保证「flush 返回 = 数据已落盘」。
    void flush() {
        uint64_t targetSeq;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (!pending_) return;
            flushNow_ = true;
            targetSeq = requestSeq_;   // 快照：只等这次 flush 覆盖到的最新请求
        }
        cv_.notify_one();
        ensureWorker();
        std::unique_lock<std::mutex> lk(mtx_);
        cv_.wait(lk, [this, targetSeq] { return doneSeq_ >= targetSeq; });
    }

private:
    void ensureWorker() {
        std::lock_guard<std::mutex> lk(mtx_);
        if (running_) return;
        running_ = true;
        std::thread([this] { workerLoop(); }).detach();
    }

    void workerLoop() {
        for (;;) {
            std::string path;
            AppConfig cfg;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                // ① 等到「有挂起请求」或「flush 信号」。
                cv_.wait(lk, [this] { return pending_ || flushNow_; });
                // ② 静默期：等待到 deadline（期间新 request 会重置 deadline）。
                //    谓词只反映「状态变化」（deadline 被重置 / flush 到来），
                //    时间到期由 wait_until 返回 false 表达，二者分开处理，
                //    避免谓词恒真导致的忙等（历史踩坑：flushRequested_ 参与
                //    谓词导致 deadline 被无限重置）。
                while (true) {
                    if (flushNow_) break;                 // flush 立即落盘
                    if (std::chrono::steady_clock::now() >= deadline_) break;  // 静默期到
                    cv_.wait_until(lk, deadline_);        // 被唤醒（新请求重置了 deadline 或虚假唤醒）
                }
                if (!pending_ && !flushNow_) continue;    // 无请求（理论不发生）
                // ③ 取走最新请求，复位 pending（新请求可立即进入下一轮）。
                path = path_;
                cfg = cfg_;
                pending_ = false;
                flushNow_ = false;
            }
            // ④ 锁外落盘。saveConfig 可能抛异常（磁盘满/权限）：必须
            //    兜住，否则异常逃出线程边界 → worker 死亡 → doneSeq_ 永不
            //    推进 → flush() 死锁。落盘失败只影响本次写盘，worker 常驻。
            try {
                saveConfig(path, cfg);   // saveConfig 内部含 validateConfig 兜底
            } catch (...) {
                // 静默吞掉：GUI 场景下落盘失败不弹窗（避免打断用户），
                // 下一次 requestConfigSave 会再次尝试。
            }
            // ⑤ 落盘完成后再推进 doneSeq_ 并 notify（持锁）。
            //    顺序保证：flush 返回时数据一定已在磁盘上。
            //    doneSeq_ 直接对齐到当前最新 requestSeq_（而非 +1）：
            //    静默期内连续 N 次 request 会被合并为一次落盘，若只 +1
            //    则永远追不上 requestSeq_(=N) → flush 谓词恒假 → 死锁。
            //    合并落盘写入的就是最新 cfg，语义上已完成全部 N 次请求。
            //    持锁 notify 保证与「flush 进入 wait」的锁交接有序，
            //    避免锁外 notify 丢失导致永久挂起。
            {
                std::lock_guard<std::mutex> lk(mtx_);
                doneSeq_ = requestSeq_;
                cv_.notify_all();
            }
        }
    }

    std::mutex mtx_;
    std::condition_variable cv_;
    bool running_ = false;        // worker 线程是否在跑（常驻，不退出）
    bool pending_ = false;        // 是否有挂起请求
    bool flushNow_ = false;       // flush() 信号：立即落盘
    std::chrono::steady_clock::time_point deadline_;   // 静默期截止时间
    uint64_t requestSeq_ = 0;     // 请求序列号（每次 request 递增）
    uint64_t doneSeq_ = 0;        // 完成序列号（worker 落盘后递增）
    std::string path_;
    AppConfig cfg_;
};

ConfigSaveDebouncer& debouncer() {
    static ConfigSaveDebouncer d;
    return d;
}

} // namespace

void requestConfigSave(const std::string& path, const AppConfig& cfg) {
    debouncer().request(path, cfg);
}

void flushConfigSave() {
    debouncer().flush();
}

// ── 早期布尔开关读取（P1-C2 抽取，见 app_config.hpp 声明处说明）──
bool readIniBoolEarly(const std::string& path, const std::string& key) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        const auto p = line.find('=');
        if (p == std::string::npos) continue;
        std::string k = trim(line.substr(0, p));
        if (k != key) continue;
        const std::string v = trim(line.substr(p + 1));
        return !(v == "0" || v == "false" || v == "False" || v == "no");
    }
    return true;  // 未找到该键或文件不存在 → 默认开启（兼容旧配置）
}

// ── 早期布尔开关读取（带显式默认值，2026-12-10）──
// 值解析规则与 readIniBoolEarly 完全一致；唯一区别是键缺失/文件不存在时
// 返回 defaultVal 而非一律 true。用于默认关闭的开关（external.http.follow_ui）。
bool readIniBoolEarlyDefault(const std::string& path, const std::string& key, bool defaultVal) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        const auto p = line.find('=');
        if (p == std::string::npos) continue;
        std::string k = trim(line.substr(0, p));
        if (k != key) continue;
        const std::string v = trim(line.substr(p + 1));
        return !(v == "0" || v == "false" || v == "False" || v == "no");
    }
    return defaultVal;  // 未找到该键或文件不存在 → 返回调用方默认值
}

// ── 早期字符串读取（2026-12-10）──
// 读 config.ini 中某个键的原始字符串值（trim 后）；键缺失/文件不存在时返回
// fallback。用于 onStart/onShutdown 这类「配置加载前」需要读非布尔值的场景。
std::string readIniStringEarly(const std::string& path, const std::string& key,
                               const std::string& fallback) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        const auto p = line.find('=');
        if (p == std::string::npos) continue;
        std::string k = trim(line.substr(0, p));
        if (k != key) continue;
        return trim(line.substr(p + 1));
    }
    return fallback;  // 未找到该键或文件不存在 → 返回 fallback
}

} // namespace ocr_qf
