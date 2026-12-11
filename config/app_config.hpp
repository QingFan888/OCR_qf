#pragma once
#include <string>

namespace ocr_qf {

// 应用版本号（2026-12-08，P2：单一来源）。
// 侧边栏水印、关于页等所有展示版本号的地方必须引用本常量，
// 禁止再手写字符串——旧代码 main.cpp 水印硬编码 "v1.0.3"，
// 与 CHANGELOG 发布版本无单一来源，易漂移。
// 发版时只改这里（并同步 CHANGELOG.md 标题）。
inline constexpr const char* kAppVersion = "v1.0.5";

// OCR 引擎枚举（2026-12-09：tiny/paddle 两条路线移除）。
// 新增引擎：在末尾追加枚举值（保持与 kEngineNames 名字表顺序一致，
// session_json_test 用例 6 会校验「名字表项数 == 枚举项数」），
// 并在 config/app_config.cpp 的 strToEngine/engineToStr 补映射、
// core/ocr_engine.cpp 的 registerBuiltinEngines 登记工厂。
enum class EngineType { AI, Onnx };
// ⚠ 2026-12-10：原 enum class AiProvider { OpenAiCompatible, Doubao, Kimi,
// Zhipu, Ollama } 已删除。这 5 家服务商全部提供 OpenAI 兼容接口，而
// engines/ai/ai_engine.cpp 构造的请求体就是标准 OpenAI chat completions 格式，
// 全项目没有任何消费点读 ai_provider——「选 Doubao」与「选 OpenAI」运行时行为
// 完全一致，厂商差异早已被 ai_api_url / ai_api_key / ai_model 三件套吸收。
// 保留枚举只会给用户「要为不同厂商做适配」的错误暗示。将来若真要做厂商专属
// 适配（私有参数/响应格式差异），再按当时的实际需求重新设计。
enum class TranslateBackend { MyMemory, OnlineApi, LocalHttp, LlamaCpp };

struct AppConfig {
    EngineType engine = EngineType::Onnx;
    TranslateBackend translate_backend = TranslateBackend::MyMemory;
    // 是否执行翻译；关闭后只出识别结果，跳过翻译步骤。
    // 2026-12-10 默认改为 false（关闭）：翻译走 MyMemory 免费接口（有每日配额
    // 且依赖外网），默认开启会让「只想要文字」的用户被动吃网络往返与失败提示；
    // 需要翻译时在「设置 → 翻译参数」卡勾选即可（写盘持久，无需每次设）。
    bool enable_translate = false;
    // 识别后自动复制：开启后 OCR 完成时自动把结果写入剪贴板
    //（翻译有效则复制译文，否则复制原始识别文本）；关闭则不复制。
    // 2026-12-10 默认改为 true（开启）：OCR_qf 的使用姿势是「截一块 → 拿去别处粘贴」，
    // 手动点复制是纯多余动作；关闭本开关即恢复「只识别不复制」。
    bool auto_copy = true;
    // 识别成功提示弹窗总开关（仅「识别后自动复制」开启且为 OCR 源时才有意义）：
    // 开启保持原有自动弹出逻辑；关闭则不再弹出提示框。默认开启。
    bool toast_enabled = true;
    // 识别成功提示弹窗：持续时长（秒，最小单位 0.5 秒），0 表示不弹。
    // 合法域 0~10 秒（clampToastDuration 钳制，手改 config.ini 越界值会被收敛）。
    float toast_duration_sec = 3.0f;
    // 识别成功提示弹窗：第一行（"已复制到剪贴板 时间"）字号。
    // 合法域 8~48 px（clampToastFontSize 钳制）。
    float toast_font_size_line1 = 11.0f;
    // 识别成功提示弹窗：第二行（识别文本）字号。
    // 合法域 8~48 px（clampToastFontSize 钳制）。
    float toast_font_size = 12.0f;
    std::string source_lang = "auto";
    std::string target_lang = "zh-CN";
    // 结果文本字号（逻辑像素），可在「设置」页用滑块调整，自动保存到 config.ini。
    // 合法域 10~40 px（clampFontSize 钳制，手改 config.ini 越界值会被收敛）。
    float font_size = 13.0f;
    // 界面主题（语义化主题系统，见 app/ui/ui_theme.*）：
    // "Blue" / "Green" / "Purple" / "Orange" / "Red" / "Dark"。
    // 默认 "Blue"（与原内置深色蓝主题观感一致）。旧配置无此键时保持默认。
    // 设置页「界面」卡可切换，切换即时生效（下一帧重绘）。
    std::string ui_theme = "Blue";
    // 关闭时最小化到系统托盘（而非退出）。开启后点窗口「X」缩进托盘，
    // 仅托盘右键「退出」才真正退出；关闭则点「X」直接退出。默认开启。
    bool tray_on_close = true;
    // 引擎专属路径字段：各引擎实现自行声明所需字段（如 onnx 的模型目录/运行时）。
    // 2026-12-09：tiny/paddle 路线移除，其 venv_python / tiny_worker /
    // tiny_model_dir / paddle_exe / paddle_model_dir 字段一并下线；
    // 旧 config.ini 里的 paths.venv_python / paths.tiny_* / paths.paddle_* 键
    // 在 loadConfig 中被静默忽略（不再写回 saveConfig），不影响启动。
    // OnnxEngine（原生 C++ ORT）：模型目录与 onnxruntime.dll 路径
    std::string onnx_model_dir;   // 默认 assets/models/PP-OCRv6_tiny（含 det/det.onnx, rec/rec.onnx）
    std::string onnx_runtime;     // onnxruntime.dll 路径（空则按 runtime/onnxruntime.dll 探测）
    // onnx 分块检测（det tiling）块大小（像素边长）。
    // 0 = 关闭（整图检测）；>0 时大图按该边长切带重叠（重叠=块/4）的块
    // 分别过 det 再跨块去重合并，绕开 det 960px 缩放上限导致的小字漏检。
    // 2026-12-10 默认 512（开启）：分块是「准确率优先」的取舍，代价是大图 det
    // 调用次数变多（宽/高 > 1200px 才触发，小图零开销）。需要极致速度时
    // 在设置页取消勾选（写 0）即回到整图检测。仅 onnx 引擎生效。
    // 2026-12-10 傍晚默认 512→384：bench 实测大图（2559x1425）瞬时峰值
    // 1.5GB→928MB（-38%），耗时反而快 ~20%（单块推理耗时降幅超过块数增幅）；
    // 检出块 116→109（-6%，分块边界去重差异），准确率影响需评测集确认。
    int det_tile_size = 384;
    // ── 二次识别（rec refine，仅 onnx 引擎生效）──
    // 开启后：首次识别中置信度低于 refine_threshold 的块，用放大后的 crop
    // 再识别一次；二次结果更可信才替换原块。高置信块直通、零额外开销；
    // 全部低置信块合并为一次 rec 调用（总识别调用 ≤2 次）。
    // 2026-12-10 默认改为 true（开启）：只对低置信块生效，高置信块直通，
    // 是「几乎不亏速度、专治模糊字」的开关。
    bool rec_refine = true;
    // 置信度阈值（0.1~0.99，默认 0.75）。低于该值的块触发二次识别。
    double rec_refine_threshold = 0.75;
    // 低置信块定向增强预处理（仅 onnx 引擎，需配合 rec.refine 使用）：
    // 开启后，二次识别的低置信块 crop 先做「灰度化 + CLAHE 对比度增强」
    // 再进 rec，提升模糊/低对比度/光照不均场景的识别准确率；
    // 高置信块不受影响（不走二次识别路径）。
    // 2026-12-10 默认改为 true（开启）：与 rec.refine 同属准确率优先路径，
    // 只作用于低置信块（ CLAHE 是 CPU 上的小图操作，开销可忽略）。
    // GUI 设置页可开关（chk_rec_enhance）。
    bool rec_enhance = true;
    // ── ORT 会话选项（仅 onnx 引擎生效）──
    // det/rec 单次推理的 intra-op 线程数。0 = 自动（**默认**）：引擎 start() 时
    // 经 resolveIntraThreads 归一到 min(逻辑核数, kAutoIntraThreadsCap=8)，不再
    // 交给 ORT 按全部逻辑核铺满常驻线程池（高核机器上是卡顿源，见 §6.4）。
    // 显式值 1~256 原样使用、不受上限覆盖。GUI 设置页可调（set_intra_threads）。
    int rec_intra_threads = 0;
    // 图优化等级：0=ORT_ALL（基础算子融合/常量折叠）；
    // 1=ORT_EXTENDED（启用图分割等高级优化，编译期开销略增、推理更快）。
    // 2026-12-10 默认改为 1（开启扩展图优化）。非法值回落 0。
    // GUI 设置页可调（chk_ort_extended）。
    int rec_graph_opt = 1;
    // ── ORT 内存 arena 上限（仅 onnx 引擎生效，2026-12-10 新增）──
    // 背景：EnableMemPattern 的 arena 按「历史最大输入形状」扩容并驻留——单次
    //   超大截图（分块以原分辨率进 det）可把私有字节撑到数 GB 且不再回落
    //   （实测 2559x1393 截图 → 15GB）。本配置给 arena 设一个内存上界，
    //   超过后 ORT 回落按需分配，用「偶发的分配开销」换「内存有界」。
    // 语义（单位 MB）：
    //   · 0   = 关闭上界（旧行为：arena 无限扩容驻留，大截图可冲到数 GB）；
    //   · >0 = arena 上限（钳制范围见 kClampArenaMin/Max）。
    //   改配置需重启引擎（会话选项只在 CreateSession 时生效）。
    // 2026-12-10 默认改为 2048（原 0）：limit=0 时用户拿到的是「单次大截图
    //   撑到数 GB 且不回落」的旧行为，实测 2048 上限下引擎常驻仅 ~35MB 私有
    //   字节、识别峰值受控，2GB 对正常截图场景足够宽松、不影响性能。
    int rec_arena_limit_mb = 2048;
    std::string mymemory_email, online_api_url, online_api_key;
    // 翻译「在线 API」后端的模型名（2026-12-10 新增，键 online_api_model）。
    // 此前 OnlineApiTranslator::translate 借用 cfg_.ai_model 当模型名，但翻译卡
    // 的 OnlineApi 分支并没有模型名输入框——用户在 AI 卡填的视觉模型名（如
    // qwen2.5-vl）会被悄悄拿去翻译文本，且无处可改。现独立成键，与
    // LocalHttp（local_http_model）、LlamaCpp（llamacpp_model）对称。
    // 默认空：为空时回落到旧行为（借 ai_model），保证旧 config.ini 不炸。
    std::string online_api_model;
    std::string local_http_url, local_http_model;
    std::string llamacpp_exe, llamacpp_model;
    // AI 引擎三件套：URL 同时充当「AI 引擎是否可用」的门槛（ui_state.cpp:85）。
    std::string ai_api_url, ai_api_key, ai_model;
    // ── 低置信块 AI 复核（2026-12-10 新增，默认关）──
    // onnx 主识别 + refine 二次识别后，仍低于 ai_refine_threshold 的块
    // 裁成小图交给 AI 视觉模型重读（一次请求合并全部低置信块），
    // 结果替换原块文本并标记「AI 复核过」。
    // 默认 false：AI 复核是网络往返（秒级）且结果可能被幻觉改错，
    // 必须用户显式开启；开启前提是 ai_api_url 已配置。
    bool ai_refine_enabled = false;
    // 触发阈值（0.1~0.99，默认 0.9）：低于该值的块才送 AI。
    // 刻意高于 rec.refine_threshold（0.75）：实测（2026-12-10）onnx 对糊图
    // 「自信地错」——字符级错误（O→0、Q→0）的块置信度仍 >0.88，0.5 阈值
    // 零触发。0.9 才能覆盖「高置信但错」的硬块；代价是正常图也可能触发
    // （复核块会标记 reviewedByAI + 横幅提示，用户可核对，安全网兜底）。
    double ai_refine_threshold = 0.9;
    // 单次最多复核块数（1~20，默认 5）：防止糊图一次送几十块，
    // 请求体与延迟失控。超出时按置信度升序取最低的 N 块。
    int ai_refine_max_blocks = 5;
    // ── TLS 证书校验开关（2026-12-08，P0-SEC1）──
    // 旧代码对所有 HTTPS 请求无条件设置 SECURITY_FLAG_IGNORE_UNKNOWN_CA|
    // CERT_DATE_INVALID|CERT_CN_INVALID，等于全局禁用证书校验：
    // 中间人可伪造证书截获 api_key（翻译在线 API / AI OCR 均携带 Bearer key）。
    // 现在默认严格校验（false）；仅当用户明确配置 security.allow_invalid_cert=1
    //（企业代理/自签证书场景）才放宽，且只对 HTTPS 生效（http:// 无证书概念）。
    bool allow_invalid_cert = false;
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
    // ── HTTP 服务访问令牌（2026-12-08，P0-1）──
    // 服务本身无用户体系，令牌是唯一的访问控制手段。
    // 策略（fail-closed）：bind 为回环地址（127.0.0.1/localhost/::1）时
    // 令牌可选；bind 为非回环地址（0.0.0.0 或局域网 IP）时**必须**配置令牌，
    // 否则 HTTP 服务拒绝启动——避免「配置写错就把识别能力与在线 API 额度
    // 暴露给局域网」。命令行 --token 优先级高于本配置值。
    std::string external_http_token;
    // ── HTTP 交互式截图（2026-12-09，docs/decisions-capture-capability.md §5.5）──
    // external_http_interactive_capture：是否允许 HTTP 客户端触发服务器屏幕
    // 框选截图（POST /capture-interactive）。默认 false（关闭）。
    // 开启后服务注册该路由：客户端发请求 → 服务器屏幕弹全屏框选层 → 等人框选
    // → 返回截图并识别。需要有人**物理在服务器前**操作。
    // 命令行 --enable-interactive-capture 优先级高于本配置（临时开而不改配置）。
    // 安全：与非回环 bind 同开时，局域网内持令牌者可触发服务器截屏；
    // http/main.cpp 启动时打警告（不拒绝启动——至少还有「人得在机器前」这道门槛）。
    bool external_http_interactive_capture = false;
    // external_http_capture_timeout_sec：交互式截图等待用户框选的超时秒数。
    // 合法域 10~300（clampCaptureTimeout 钳制），默认 60。超时返回 HTTP 408。
    // 下限 10 的理由：覆盖层出现→看清暗化范围→拖拽→松开约需 3~8 秒，
    // 低于 10 秒会「还没开始拖就超时」，比超时本身更让人困惑。
    // 上限 300 的理由：HTTP 连接线程挂着等人，上限越高越容易占满；
    // 5 分钟是「人离开一下再回来」的边界，再长应改用异步任务+轮询。
    // 仅 external_http_interactive_capture=true 时有意义。
    int external_http_capture_timeout_sec = 60;
    // ── HTTP 服务控制台窗口隐藏（2026-12-09）──
    // external_http_no_window：true 时启动 ocr_qf_http.exe 不显示黑色控制台窗口
    //（CreateProcessW 加 CREATE_NO_WINDOW）。**默认 true=隐藏**（2026-12-10 起）：
    // 服务后台运行无需看窗口，排查问题时临时关闭本开关看窗口，或开
    // diag.enabled=1 写日志文件。旧配置显式写 0 时仍显示窗口（尊重用户选择）。
    // 生效时机：仅影响「下一次启动的服务进程」——GUI「启动服务」按钮与
    // 统一入口 OCR_qf.exe --http 转发都读此键；已运行中的服务不受影响。
    bool external_http_no_window = true;
    // ── HTTP 服务跟随 UI 同开同关（2026-12-10）──
    // external_http_follow_ui：true 时 HTTP 服务随 UI 启动而自动启动
    //（dslAppConfig().onStart 钩子）、随 UI 关闭而停止（onShutdown 钩子）。
    // 默认 false=不跟随（保持现状：服务需手动点「启动服务」，GUI 退出后存活）。
    // 语义约束：受 external_http（授权开关）约束——授权关闭时不自动起服务。
    // 自动启动同样走端口预检 + processRunning 去重，失败静默（不打扰用户）。
    bool external_http_follow_ui = false;
    // ── 诊断日志开关（2026-12-08，P2-5）──
    // 关闭（默认）：diag::log / refineDiagLog 直接返回，不写盘。
    // 开启：追加写 exe 同目录 OCR_qf_diagnose.log；文件超过 2MB 时
    // 自动轮转（旧文件改名为 .log.1，最多保留 1 份），避免无限增长。
    // 旧配置无此键时保持默认（关闭），行为与旧版「始终开启」不同——
    // 诊断日志属排障辅助，正式版默认不写盘更稳妥。
    bool diag_enabled = false;
};

AppConfig defaultConfig();
bool loadConfig(const std::string& path, AppConfig& cfg);
bool saveConfig(const std::string& path, const AppConfig& cfg);

// ── 早期布尔开关读取（2026-12-08，P1-C2 抽取）──
// 供「配置加载完成前」就需要读取 config.ini 的场景使用：
//   · GUI 的 dslAppConfig()（早于 compose 里的 loadConfig）读 ui.tray_on_close；
//   · launcher 的 externalEnabled() 读 external.*.enabled。
// 语义：值 0/false/False/no → false；其余非空值或键缺失 → true（默认开启，
// 兼容旧配置）。与 AppConfig 的 bool 字段解析规则一致。
bool readIniBoolEarly(const std::string& path, const std::string& key);

// ── 早期布尔开关读取（带显式默认值，2026-12-10）──
// 与 readIniBoolEarly 同源解析，但**键缺失/文件不存在时返回调用方给的默认值**，
// 而非一律 true。用于默认关闭的开关（如 external.http.follow_ui）——这类键
// 在旧配置里不存在，若用 readIniBoolEarly 会被误判为开启。
// 值解析规则与 readIniBoolEarly 完全一致（0/false/False/no → false，其余 → true）。
bool readIniBoolEarlyDefault(const std::string& path, const std::string& key, bool defaultVal);

// ── 早期字符串读取（2026-12-10）──
// 读 config.ini 中某个键的原始字符串值（trim 后）；键缺失/文件不存在时返回
// fallback。用于 onStart/onShutdown 这类「配置加载前」需要读非布尔值的场景
//（如 external.http.port / external.http.bind 做端口预检）。
std::string readIniStringEarly(const std::string& path, const std::string& key,
                               const std::string& fallback);

// ── 配置写盘防抖（2026-12-08，P1-I4）──
// 滑块拖动/连续输入时每次 onChange 都同步写 config.ini 会产生密集磁盘 IO。
// requestConfigSave(path, cfg) 只记录「最新配置 + 路径」并唤醒后台 worker，
// worker 等待 300ms 静默期（期间无新请求）后一次性落盘——拖动全程只写一次。
// 语义保证：
//   · 最后一次请求必落盘（worker 在退出前/进程结束前 flush）；
//   · 与 saveConfig 共用 validateConfig 校验，落盘文件永远合法；
//   · saveConfig 仍保留供 restartApp 等需要「立即落盘」的路径使用。
void requestConfigSave(const std::string& path, const AppConfig& cfg);
// 立即落盘所有挂起的防抖请求（幂等；进程退出/重启前调用兜底）。
void flushConfigSave();

// ── 配置校验（步骤 G：钳制/回落规则集中化，单一事实来源）──
// loadConfig 与 saveConfig 都会先对 cfg 执行一遍校验：
//   · loadConfig 末尾 → 手改 config.ini 的越界值落盘前即被钳制；
//   · saveConfig 入口 → 代码写入的非法值（含 GUI onChange 路径）落盘前被兜底。
// 数值型键统一规则：非法/负值回落「关闭/默认」语义，正数钳制到文档声明范围。
// 枚举/字符串/开关字段不做校验（解析失败已在 loadConfig 内回落）。
// GUI 设置页的 onChange 复用同一批 clamp 函数（kClamp* 常量），
// 保证「UI 钳制」「文档声明」「loadConfig 回落」三处永远一致。

// 数值钳制常量（与 config.ini 注释、文档表格声明的范围一致）
inline constexpr int    kClampTileMin   = 64;    // det.tile_size 下限（>0 时）
inline constexpr int    kClampTileMax   = 4096;  // det.tile_size 上限
inline constexpr double kClampRefineThrMin = 0.1; // rec.refine_threshold 下限
inline constexpr double kClampRefineThrMax = 0.99; // rec.refine_threshold 上限
inline constexpr int    kClampThreadsMin  = 1;   // rec.intra_threads 下限（>0 时）
inline constexpr int    kClampThreadsMax  = 256; // rec.intra_threads 上限
// ORT 内存 arena 上限钳制常量（2026-12-10）：
// 下限 256MB（低于此 arena 无法承载 det/rec 的中间张量，会退化成逐次分配）；
// 上限 16384MB（16GB，再大失去「限内存」意义）。0=关闭上界单独处理。
inline constexpr int    kClampArenaMin    = 256;   // rec.arena_limit_mb 下限（>0 时）
inline constexpr int    kClampArenaMax    = 16384; // rec.arena_limit_mb 上限
// 低置信块 AI 复核钳制常量（2026-12-10）：
// 阈值复用 kClampRefineThrMin/Max（0.1~0.99，与 rec.refine_threshold 同范围）；
// 块数上限 1~20（0 无意义——关闭复核用开关，不是块数）。
inline constexpr int    kClampAiRefineMaxMin = 1;   // ai.refine_max_blocks 下限
inline constexpr int    kClampAiRefineMaxMax = 20;  // ai.refine_max_blocks 上限

// ── UI 字号/时长钳制常量（2026-12-08，C1）──
// 与「设置」页 slider 的 .range() 一一对应（ui_settings_page.cpp）：
//   · font_size：slider 10~40（界面基准字号，全界面文本）
//   · toast_duration_sec：slider 0~10（0=不弹窗，保留语义）
//   · toast_font_size_line1 / toast_font_size：slider 8~48（弹窗两行字号）
// 手改 config.ini 的越界值（如 font_size=1000）在 validateConfig 被钳制，
// 避免 UI 布局溢出/字号异常。非法文本（stof 抛异常）的回落值见 loadConfig。
inline constexpr float kClampFontSizeMin      = 10.0f;  // ui.font_size 下限
inline constexpr float kClampFontSizeMax      = 40.0f;  // ui.font_size 上限
inline constexpr float kClampToastDurMin      = 0.0f;   // ui.toast_duration_sec 下限（0=不弹）
inline constexpr float kClampToastDurMax      = 10.0f;  // ui.toast_duration_sec 上限
inline constexpr float kClampToastFsMin       = 8.0f;   // 弹窗字号下限
inline constexpr float kClampToastFsMax       = 48.0f;  // 弹窗字号上限

// ── HTTP 交互式截图超时钳制常量（2026-12-09）──
// 与 GUI「外部入口」页 slider 的 .range(10, 300) 一一对应（ui_external_page.cpp），
// 也与 config.example.ini 的注释声明一致。手改 config.ini 的越界值
// （如 capture_timeout_sec=99999）在 validateConfig 被钳制。
inline constexpr int kClampCaptureTimeoutMin     = 10;  // 秒，下限
inline constexpr int kClampCaptureTimeoutMax     = 300; // 秒，上限
inline constexpr int kClampCaptureTimeoutDefault = 60;  // 缺省值

// ── ORT「自动」线程数上限（2026-12-10，方案 A）──
// rec.intra_threads = 0（自动）时，ORT 按**逻辑核数**建 intra-op 线程池，
// 且该线程池随 CreateSession 创建后**进程生命周期常驻**——idle 也占满调度
// 配额与内存带宽，核多的机器上表现为「GUI 卡顿、其他程序抢不到核」。
// 本常量为自动模式的硬上限：引擎启动时若 intra_op_num_threads 仍为 0，
// 就按 min(逻辑核数, kAutoIntraThreadsCap) 显式设置（见 resolveIntraThreads）；
// 用户显式配置的值（>0）一律尊重，不被本上限覆盖。
// 取值依据：4~8 是 ORT 在「小模型 + 中等 batch」OCR 上的甜点区（实测 32 核
// 机器 4 线程比默认 32 线程快约 8 倍，见 docs/ARCHITECTURE.md §6.4）；
// 上限取 8 → 高核机器不再无谓铺线程，≤8 核机器行为完全不变。
inline constexpr int kAutoIntraThreadsCap = 8;

// 单个字段的钳制（供 GUI onChange 直接调用，与 loadConfig 共用实现）
int    clampTileSize(int v);                       // 0=关闭；正数钳 64~4096
double clampRefineThreshold(double v);            // 钳 0.1~0.99
int    clampIntraThreads(int v);                  // 0=自动；正数钳 1~256
// ── 「自动」线程数归一（2026-12-10，方案 A）──
// resolveIntraThreads(v)：把 0（自动）归一到 min(逻辑核数, kAutoIntraThreadsCap)，
// 正数原样返回（尊重用户显式配置）。供引擎 CreateSession 前调用——
// 0 会让 ORT 按逻辑核数铺满常驻线程池（GUI 卡顿根因），归一后线程数可控。
// 纯函数（只读 CPU 核数），可在单测中断言「0 → ≤8」「正数不变」。
int    resolveIntraThreads(int v);
int    clampGraphOpt(int v);                      // 仅 0/1，其余回落 0
// ORT 内存 arena 上限（MB，2026-12-10）：0=关闭上界；正数钳 256~16384。
int    clampArenaLimitMb(int v);
// 低置信块 AI 复核块数上限（2026-12-10）：钳 1~20，0/负值回落默认 5。
int    clampAiRefineMaxBlocks(int v);
float  clampFontSize(float v);                    // 钳 10~40
float  clampToastDuration(float v);               // 0=不弹；正数钳 0~10
float  clampToastFontSize(float v);               // 钳 8~48
// HTTP 交互式截图超时（2026-12-09）：非正值回落默认 60；正数钳 10~300。
int    clampCaptureTimeout(int v);

// ── external.http.port 格式校验（2026-12-08，C2）──
// 该字段存为字符串（UI 输入框绑定），HTTP 服务用 atoi 解析：
// 用户写 external.http.port=abc 时 atoi 返回 0，静默回落默认 8080。
// 本函数校验「合法数字且 1~65535」，非法时调用方回落默认并提示；
// validateConfig 在 load/save 双入口自动调用（与 clamp* 同一兜底模式）。
inline constexpr int kHttpPortMin = 1;            // external.http.port 下限
inline constexpr int kHttpPortMax = 65535;        // external.http.port 上限
inline constexpr int kHttpPortDefault = 8080;     // 缺省端口（config.example.ini 同值）

// 校验端口字符串：返回 true 表示合法（1~65535 的纯数字）；
// false 表示非法（空/非数字/越界），调用方应回落 kHttpPortDefault。
bool validHttpPort(const std::string& portStr);

// 整体校验：把 cfg 的全部数值字段收敛到合法域（原地修改）。
// GUI/CLI/HTTP/DLL 共用；loadConfig / saveConfig 内部已自动调用，
// 仅在需要显式校验（如测试、外部注入配置）时直接调用。
void validateConfig(AppConfig& cfg);

} // namespace ocr_qf
