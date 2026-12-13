#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_state.hpp — GUI 全局状态：AppState / RenderState / 状态锁 / 引擎缓存 /
//                快照与配置加载、引擎可用性检测、低可信度阈值常量。
//
// 从原 app/main.cpp 拆出（2026-12-07 重构）。原文件 1900+ 行混杂了状态、
// 引擎缓存、截图辅助、结果卡片、设置页等职责，现按「状态 → 流程 → UI」分层：
//   · app/ui/ui_state.hpp/.cpp   —— 本文件：状态、锁、引擎缓存、配置加载
//   · app/ui/ui_flow.cpp         —— 输入源流程：runFlow / doWork / 剪贴板
//   · app/ui/ui_widgets.cpp      —— 通用 UI 构件：卡片/输入框/提示浮层等
//   · app/ui/ui_recognize_page.cpp —— 识别页（结果卡片、性能磁贴、警示横幅）
//   · app/ui/ui_settings_page.cpp —— 设置页
//   · app/ui/ui_external_page.cpp —— 外部入口页（CLI/HTTP/DLL 开关）
//   · app/main.cpp               —— 仅剩 compose 入口 + 侧边栏 + dslAppConfig
//
// 跨线程规则（与重构前完全一致）：
//   · 渲染：compose 开头用 snapshotState() 一次性快照易变字段；
//   · 写：worker 线程把结果累积到局部，finish() 里一次性加锁提交；
//   · 交互：onClick/onChange 内对 cfg/status/文本的写加 g_stateMtx；
//   · 绝不把锁跨 OCR/翻译等耗时调用持有。
// ─────────────────────────────────────────────────────────────────────────────

#include "config/app_config.hpp"
#include "core/ocr_engine.hpp"
#include "core/types.hpp"

#include <atomic>
#include <functional>   // 2026-12-11：mutateConfigNow/Defer 的 std::function 回调
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>

namespace app {

// GUI 全局状态：worker 线程（doWork）与主 UI 线程（compose/onClick）并发读写。
// 所有读/写都必须在 g_stateMtx 下进行（见下方规则说明）。
struct AppState {
    std::string status;
    std::string originalText;
    std::string translatedText;
    bool busy = false;
    int inputSource = 0;
    int currentTab = 0; // 0=识别, 1=设置, 2=外部入口（侧边栏导航选中项）
    std::vector<ocr_qf::OcrBlock> blocks;
    ocr_qf::AppConfig cfg;
    // 上一次运行的耗时与可信度（毫秒 / [0,1]）
    double engineStartMs = 0.0;  // 引擎启动（首次含模型加载，常驻后≈0）
    double ocrMs = 0.0;          // OCR 识别
    double engineStopMs = 0.0;   // 引擎关闭（常驻后通常为 0，仅切换引擎时出现）
    double translateMs = 0.0;    // 翻译
    double totalMs = 0.0;        // 拿到输入后的总耗时
    double confidence = 0.0;   // 块置信度均值
    bool hasConfidence = false; // 文字输入源无块，无可信度
    bool lowConfidence = false; // 本次 OCR 平均可信度低于阈值（结果需人工审核，UI 黄色高亮）
    bool lOneSuspect = false;   // 本次识别存在「疑似 l/1 混淆」块（字母间 1，如 fu1Text），需人工审核
    // 低置信块 AI 复核（2026-12-10 新增）：>0 表示本次有 N 个低置信块
    // 经 AI 视觉模型重读并替换文本（见 ui_flow_work.cpp 的 AI 复核段）。
    // 状态栏追加「AI 复核 N 块」提示；复核块本身带 reviewedByAI 标记。
    int aiReviewedCount = 0;
    // ── AI 耗时与复核统计（2026-12-10 L1 性能磁贴）──
    // aiRefineMs：低置信块 AI 复核段总耗时（裁块编码 + 一次 HTTP 请求 +
    // 解析替换）。仅 engine=onnx 且复核实际触发时 >0；复核段整体未进入
    //（开关关 / 无候选块 / 跳过）保持 0，性能卡据此条件显隐。
    // aiCandidateCount：本次筛出的低置信候选块数（裁块前的筛选结果，
    // 与 aiReviewedCount「实际替换数」分开：候选数决定请求规模）。
    double aiRefineMs = 0.0;
    int aiCandidateCount = 0;
    // ── L2 指标：二次识别耗时 + 内存峰值（2026-12-10 L2）──
    // refineMs：onnx 二次识别（rec.refine）耗时，从 ocrMs 里拆出——引擎在
    // recognize 内部完成 refine 后写入 lastRefineMs()，doWork 读回存这里。
    // 未启用 refine 或非 onnx 引擎时为 0，折叠区磁贴据此显示「—」。
    double refineMs = 0.0;
    // memPeakMb：识别阶段内存峰值（MB）。doWork 开头采样私有字节，识别后
    // 再采样取 max(峰值工作集, 开头私有字节 + (识别后私有字节 - 开头私有字节))
    // ——识别后采样只能看到「当前」峰值，若识别途中峰值出现又回落，需加上
    // 开头之前的存量才不漏。文本输入路径无识别阶段，恒 0（磁贴隐藏）。
    double memPeakMb = 0.0;
    // ── L3 指标：AI 复核明细（2026-12-10 L3）──
    // aiCropMs / aiHttpMs / aiParseMs：复核段三段计时（裁块编码 / HTTP 请求
    // 往返 / 响应解析替换），三者之和 ≤ aiRefineMs（筛块在计时起点前）。
    // aiReqCount：实际编码进请求的裁块数（≤ aiCandidateCount，裁块失败会少）。
    // aiCropsBytes：裁块 PNG 总字节（≈请求体大小，直接关联上传耗时与成本）。
    // aiChangedCount：替换块中 AI 文本与 onnx 原文不一致的块数——复核真实
    // 产出（若 AI 只是抄写原文，复核就是纯开销；替换但没改不算）。
    double aiCropMs = 0.0;
    double aiHttpMs = 0.0;
    double aiParseMs = 0.0;
    int aiReqCount = 0;
    double aiCropsBytes = 0.0;
    int aiChangedCount = 0;
    // 原文分段渲染：每段文本 + 对应块索引。UI 仅对「问题块」段（块级低置信度
    // 或 l/1 嫌疑）渲染警示黄，其余段保持正常色，便于快速定位问题位置。
    // 与 originalText 的文本拼接完全一致（buildSegmented 是 fullText 的内部实现）。
    std::vector<ocr_qf::SegmentedText::Seg> segs;
    bool translationOk = false; // 本次运行翻译是否成功（用于「识别后自动复制」选择复制内容）
    // 原文/译文区块折叠状态（UI 交互字段，worker 不写；清空结果时重置为展开）。
    bool collapseOrig = false;   // 原文区块是否折叠
    bool collapseTrans = false; // 译文区块是否折叠
    // 性能卡「详细指标」折叠区状态（2026-12-10 L2/L3）：默认折叠（false），
    // 用户点「展开」后显示 L2 引擎层 + L3 AI 明细。清空结果不重置它——
    // 折叠状态是用户的阅读偏好，与结果内容无关（区别于 collapseOrig/Trans
    // 的「结果清空即复位」语义）。
    bool collapseMetrics = true;
    // ── 图文对照预览（2026-12-10 方案 B）──
    // doWork 把本次识别的原图（BMP/剪贴板图）imencode 成 PNG 存临时目录，
    // shotPath 即该文件路径；shotW/shotH 是原图像素宽高（bbox 换算用）。
    // 无图（文本输入 / 取消 / 识别失败）时 shotPath 为空，预览区不渲染。
    std::string shotPath;
    int shotW = 0;
    int shotH = 0;
    // 预览缩放（1.0 = 适应容器宽度）。滚轮缩放、按钮缩放共用；持久到
    // config.ini（preview_scale），重启后保持用户习惯。
    float previewScale = 1.0f;
    // 缩放模式：0=适应宽度（默认，图宽 = 容器宽），1=手动缩放（滚轮/按钮）。
    int previewMode = 0;
    // 当前选中的块索引（图文联动高亮）：-1 = 无选中。点原文问题段或
    // 点图上 bbox 都会设置；清空/新识别复位为 -1。
    int selectedBlockIdx = -1;
    // ── 轻量编辑（2026-12-10 方案 C 吸收）──
    // editMode：原文区是否处于编辑态（显示 multiline 输入框而非只读文本）。
    // editedText：编辑缓冲（初始 = 识别原文）。hasEdits：editedText 与
    // 原文不一致（复制按钮变「复制修正版」、清空时提示有未保存修正）。
    // 清空结果时 editMode 复位 false、editedText 清空。
    bool editMode = false;
    std::string editedText;
    bool hasEdits = false;
    // 预览区折叠状态（2026-12-10 方案 B）：默认展开。清空结果不重置
    // （阅读偏好，同 collapseMetrics 语义）。
    bool collapsePreview = false;
    // 「AI 快捷配置」折叠状态（2026-12-10 方案 A）：默认展开。清空结果
    // 不重置（配置偏好，同 collapsePreview 语义）。
    bool collapseAiQuick = false;
    // 配置卡折叠（2026-12-13 mockup P1 ③）：默认折叠——首屏留给结果卡，
    // 卡头常显状态条（当前引擎 / 翻译 / AI 复核 chip + 展开按钮）；
    // 清空结果不重置（配置偏好，同 collapseAiQuick 语义）。
    bool collapseConfigCard = true;

    // ── HTTP 服务进程控制（2026-12-09，外部入口页「启动/停止服务」按钮）──
    // 与 external.http.enabled（授权开关，只管 OCR_qf.exe --http 转发路径）语义
    // 独立：本组字段管的是「实际拉起/关闭 ocr_qf_http.exe 进程」。
    // 三者均为 UI 交互字段，worker 不写；受 g_stateMtx 保护。
    bool httpSvcStarting = false;   // 正在启动（CreateProcess 后等待复查的窗口期），用于禁用按钮防连点
    std::string httpSvcMsg;         // 启停结果提示（端口冲突 / 启动失败 / 已停止等），空串表示无提示
    bool httpSvcMsgError = false;   // httpSvcMsg 是否为错误级（渲染成红色，否则普通色）

    // ── 设置页 UI 状态（2026-12-11 桌面端改版）──
    // settingsCat：当前选中的设置分类（0=外观与界面 1=识别引擎 2=AI 识别
    // 3=识别后行为 4=高级与数据）。放 AppState 而非设置窗口 ui.state 的原因：
    // 设置窗口关闭重开时保留用户上次的分类选择（跨窗口实例存活），与
    // currentTab 同语义。worker 不写；受 g_stateMtx 保护。
    int settingsCat = 0;
    // settingsQuery：侧栏搜索框的过滤关键字（空串 = 不过滤）。按值更新
    //（输入即生效），worker 不写；受 g_stateMtx 保护。
    std::string settingsQuery;
    // 恢复默认二次确认（2026-12-11）：false = 待确认（按钮显示「恢复默认…」
    // 警示色）；true = 已确认（按钮变「确认恢复？」）。点击确认后 4 秒内
    // 未点「确认恢复」则自动复位（见 ui_settings_page.cpp 的复位逻辑）。
    bool resetConfirmPending = false;
};

// 低可信度阈值：OCR 块平均可信度低于此值时，判定结果可靠性不足，
// 在「识别结果」卡片加黄色高亮提示，便于人工审核。
constexpr double kLowConfidenceThreshold = 0.75;

// 块级低置信度阈值：单个识别块置信度低于此值时，该块在原文中渲染警示黄。
// 与均值阈值分开：均值 0.75 是「整体可靠性」线，块级 0.75 是「单行可疑」线，
// 二者相同但语义独立，便于单独调整（如只对最差的行标黄可下调至 0.6）。
constexpr double kBlockLowConfidenceThreshold = 0.75;

// 忙碌标志：doWork 运行期间为 true，用于 runFlow 去重（防止连点重复触发）
// 与刷新线程判断。原子量，无锁读取。
extern std::atomic<bool> g_busy;

// 配置加载标志（首次 compose 时加载一次）
extern bool g_configLoaded;
// 刷新线程启动标志（防止重复创建）
extern bool g_refreshStarted;

// ── AppState 跨线程保护 ──
// doWork（worker 线程）与 compose/onClick（主 UI 线程）并发读写 AppState。
// 所有对 AppState 的读/写（尤其 std::string、std::vector）都在 g_stateMtx 下进行，
// 消除数据竞争（未定义行为）。规则：
//   · 渲染：compose 开头一次性快照易变字段，后续从局部变量读；
//   · 写：doWork 把结果累积到局部，在 finish() 里一次性加锁提交；
//   · 交互：onClick/onChange 内对 cfg/status/文本的写加锁。
// 绝不把锁跨 OCR/翻译等耗时调用持有（避免把 worker 阻塞锁住）。
extern std::mutex g_stateMtx;

// ── 应用级 AppState 单点（2026-12-10 设置窗口原型）──
// 背景：设置页从「主窗口内切页」改为「独立子窗口」后，子窗口的 compose 回调
// 签名是 std::function<void(Ui&, const Screen&)>，拿不到主窗口的 Ui，也就无法
// 经 ui.state<AppState> 触达主窗口 StateStore 里那份状态；而子窗口若自存一份
// ui.state<AppState> 会默认构造空对象（配置全丢），且设置页写回调按值捕获的
// AppState* 会因宿主窗口析构而悬垂（settings_input.hpp 记录的 2026-12-08 闪退
// 同款根因）。
// 解法（方案 C：全局单点持有 + 按页注入）：AppState 的所有权从「主窗口
// StateStore 托管成员」提升为「应用级全局单例」。主窗口与设置窗口 compose 都
// 引用同一 g_appState——配置零同步、零副本；全局对象生命周期 = 进程生命周期，
// 写回调捕获的指针天然跨帧稳定，无悬垂风险。
// 页面级 UI 状态（如设置窗口的分类选中/折叠）仍放各自窗口的 ui.state，随窗口
// 销毁而重置，不污染 g_appState。
extern AppState g_appState;

// ── 配置初始化（幂等）──
// 从 config.ini 加载配置到 g_appState 并启动刷新线程，全局只执行一次。
// 主窗口与设置窗口的 compose 开头都调用它：谁先到谁初始化，后到的直接跳过，
// 消除「设置窗口先于主窗口启动」的顺序依赖。调用方无需加锁（内部持 g_stateMtx）。
void ensureConfigLoaded();

// 渲染用快照：把 worker 会写的易变字段一次性锁内读入局部，供 compose 全程使用。
struct RenderState {
    std::string status;
    std::string originalText;
    std::string translatedText;
    bool busy = false;
    int currentTab = 0;
    std::vector<ocr_qf::OcrBlock> blocks;
    ocr_qf::AppConfig cfg;
    double engineStartMs = 0.0;
    double ocrMs = 0.0;
    double engineStopMs = 0.0;
    double translateMs = 0.0;
    double totalMs = 0.0;
    double confidence = 0.0;
    bool hasConfidence = false;
    bool lowConfidence = false;
    bool lOneSuspect = false;
    int aiReviewedCount = 0;   // 本次经 AI 复核替换的块数（快照自 AppState）
    // AI 耗时与复核统计（快照自 AppState，2026-12-10 L1 性能磁贴）：
    // aiRefineMs>0 表示本次复核实际执行过（性能卡据此条件显隐磁贴）。
    double aiRefineMs = 0.0;
    int aiCandidateCount = 0;
    // L2 指标（快照自 AppState，2026-12-10 L2）：二次识别耗时 + 内存峰值。
    // memPeakMb 为识别阶段内存峰值（MB），0 表示无识别阶段（文本输入）。
    double refineMs = 0.0;
    double memPeakMb = 0.0;
    // L3 指标（快照自 AppState，2026-12-10 L3）：AI 复核三段计时与明细。
    // aiCropsBytes 为裁块 PNG 总字节；aiChangedCount 为文本被改的块数。
    double aiCropMs = 0.0;
    double aiHttpMs = 0.0;
    double aiParseMs = 0.0;
    int aiReqCount = 0;
    double aiCropsBytes = 0.0;
    int aiChangedCount = 0;
    std::vector<ocr_qf::SegmentedText::Seg> segs;
    bool translationOk = false;
    bool collapseOrig = false;   // 原文区块是否折叠（快照自 AppState）
    bool collapseTrans = false; // 译文区块是否折叠（快照自 AppState）
    bool collapseMetrics = true; // 详细指标折叠区是否折叠（快照自 AppState）
    // ── 图文对照预览（快照自 AppState，2026-12-10 方案 B）──
    std::string shotPath;
    int shotW = 0;
    int shotH = 0;
    float previewScale = 1.0f;
    int previewMode = 0;
    int selectedBlockIdx = -1;
    // ── 轻量编辑（快照自 AppState，2026-12-10 方案 C 吸收）──
    bool editMode = false;
    std::string editedText;
    bool hasEdits = false;
    bool collapsePreview = false; // 预览区折叠（快照自 AppState）
    bool collapseAiQuick = false; // AI 快捷配置折叠（快照自 AppState）
    bool collapseConfigCard = true; // 配置卡折叠（快照自 AppState）
    // HTTP 服务进程控制状态（快照自 AppState，供外部入口页渲染启停按钮与提示）
    bool httpSvcStarting = false;
    std::string httpSvcMsg;
    bool httpSvcMsgError = false;
    // 设置页 UI 状态（快照自 AppState，2026-12-11 桌面端改版）：
    // 分类选中 / 搜索关键字 / 恢复默认二次确认。
    int settingsCat = 0;
    std::string settingsQuery;
    bool resetConfirmPending = false;
};

// 锁内把 AppState 的易变字段一次性拷入 RenderState（供 compose 渲染用）。
RenderState snapshotState(const AppState& st);

// ── 常驻 OCR 引擎 ──
// 引擎类型 + 模型路径一致时复用同一实例，避免每次识别都重新
// 加载模型（秒级开销）。仅当配置变化时重建。
// 由 ui_flow.cpp 的 doWork 读写（单 worker 线程，无需额外锁）。
// 2026-12-09：tiny/paddle 路线移除，g_enginePython（Python 解释器路径）下线。
extern std::unique_ptr<ocr_qf::IOcrEngine> g_engine;
extern int g_engineIdx;         // 当前常驻引擎类型索引（-1 表示尚未创建）
extern std::string g_engineModel; // 当前常驻引擎的模型路径
extern int g_engineTileSize;    // 当前常驻引擎的 det 分块块大小（改动需重建引擎）

// ── 路径与引擎工具 ──

// exe 所在目录（含尾部反斜杠），用于解析相对路径与 config.ini。
std::string exeDir();

// 相对路径统一按 exe 目录解析，避免从别处启动时找不到内置引擎。
// 已是绝对路径（盘符或 / \ 开头）时原样返回。
std::string resolvePath(const std::string& base, const std::string& value);

// 路径是否存在（文件或目录）。
bool exists(const std::string& path);

// ── 引擎路径解析：cfg 里引擎路径字段存的是原始（相对）值，真正需要绝对路径时
//    （可用性检测、启动引擎）在这里统一按 exe 目录解析一次，返回可用的副本。
//    这样 UI 显示 / saveConfig 回写都保留原始相对值，config.ini 永不被绝对路径污染。
ocr_qf::AppConfig resolvedEnginePaths(const ocr_qf::AppConfig& cfg);

// ── 引擎可用性检测 ──
// 只有运行时真正就绪的引擎才在 UI 中列出，避免显示不可用选项。
// cfg 里引擎路径是原始（相对）值，检测前先 resolve 成绝对路径。
// 判定规则（新增引擎时在此与 ui_state.cpp 的 engineAvailable 同步补分支）：
//   · ai     → 已配置 AI API URL（AI 识别引擎依赖外部 API，无本地运行时文件）
//   · onnx   → onnx 模型目录存在（含 det/rec 模型）
bool engineAvailable(const ocr_qf::AppConfig& cfg, ocr_qf::EngineType t);

// ── 配置加载 ──
// 从 exeDir()/config.ini 读取配置（失败则用默认值），处理内置 Python 运行时
// 优先级、引擎吸附（配置引擎不可用时落到第一个可用引擎），并初始化 status。
// 调用方需持有 g_stateMtx。
void loadConfig(AppState& st);

// ── 配置统一写入口（2026-12-11 设置界面重构）──
//
// 背景（旧实现的丢更新竞态）：配置落盘有两条路径——
//   · ocr_qf::saveConfig        立即写「当前」cfg；
//   · ocr_qf::requestConfigSave 300ms 防抖，worker 落盘的是「入队时」的 cfg 快照。
// 两者混用时：先拖滑块（防抖入队快照 A）→ 300ms 内再勾选 checkbox（立即写当前值 B）
// → 防抖 worker 稍后用旧快照 A 覆盖刚落盘的 B，勾选结果丢失。用户感知即
//「设置项改了不生效 / 读不到」。
//
// 解决：所有设置页/识别页/外部页的「改配置」回调一律收口到下面两个函数，
// 它们内部保证「先 flush 掉尚未落盘的旧快照，再写当前值」，任何时刻磁盘上
// 的最终状态都等于内存中 g_appState.cfg 的最新值，杜绝旧快照覆盖。
//
// 调用约定：
//   · 调用方【无需】持 g_stateMtx——两函数内部自持锁（与 loadConfig 相反）。
//   · mutate 回调里完成对 st.cfg 的修改；返回值 ignored。
//   · refresh=true 时额外 app::requestUpdate() 驱动重绘（多数交互需要）。
//
// 立即落盘：改完配置马上写盘（checkbox/按钮/输入框确认等低频操作）。
void mutateConfigNow(std::function<void(AppState&)> mutate, bool refresh = true);

// 防抖落盘：改完配置后合并 300ms 内的连续修改再写盘（滑块拖动等高频操作）。
// 内部先 flushConfigSave() 清掉旧快照，再入队当前 cfg，避免旧快照覆盖。
void mutateConfigDefer(std::function<void(AppState&)> mutate);

} // namespace app
