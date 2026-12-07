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
    // 原文分段渲染：每段文本 + 对应块索引。UI 仅对「问题块」段（块级低置信度
    // 或 l/1 嫌疑）渲染警示黄，其余段保持正常色，便于快速定位问题位置。
    // 与 originalText 的文本拼接完全一致（buildSegmented 是 fullText 的内部实现）。
    std::vector<ocr_qf::SegmentedText::Seg> segs;
    bool translationOk = false; // 本次运行翻译是否成功（用于「识别后自动复制」选择复制内容）
    // 原文/译文区块折叠状态（UI 交互字段，worker 不写；清空结果时重置为展开）。
    bool collapseOrig = false;   // 原文区块是否折叠
    bool collapseTrans = false; // 译文区块是否折叠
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
    std::vector<ocr_qf::SegmentedText::Seg> segs;
    bool translationOk = false;
    bool collapseOrig = false;   // 原文区块是否折叠（快照自 AppState）
    bool collapseTrans = false; // 译文区块是否折叠（快照自 AppState）
};

// 锁内把 AppState 的易变字段一次性拷入 RenderState（供 compose 渲染用）。
RenderState snapshotState(const AppState& st);

// ── 常驻 OCR 引擎 ──
// 引擎类型 + 模型路径 + venv 一致时复用同一进程，避免每次识别都重新
// 拉起 Python worker 并加载 PP-OCR 模型（秒级开销）。仅当配置变化时重建。
// 由 ui_flow.cpp 的 doWork 读写（单 worker 线程，无需额外锁）。
extern std::unique_ptr<ocr_qf::IOcrEngine> g_engine;
extern int g_engineIdx;         // 当前常驻引擎类型索引（-1 表示尚未创建）
extern std::string g_engineModel; // 当前常驻引擎的模型路径
extern std::string g_enginePython; // 当前常驻引擎的 Python 解释器路径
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
// 只有运行时文件真正存在的引擎才在 UI 中列出，避免主 zip（仅自带 onnx）
// 却显示未下载的 tiny/paddle 选项。
// cfg 里引擎路径是原始（相对）值，检测前先 resolve 成绝对路径。
// 判定规则：
//   · tiny   → tiny_worker 脚本存在（worker.py）
//   · paddle → PaddleOCR-json.exe 存在
//   · ai     → 已配置 AI API URL（AI 识别引擎依赖外部 API，无本地运行时文件）
//   · onnx   → onnx 模型目录存在（含 det/rec 模型）
bool engineAvailable(const ocr_qf::AppConfig& cfg, ocr_qf::EngineType t);

// 当前已可用引擎的数量（用于识别页「单引擎徽章 vs 多引擎分段」切换）。
int countAvailableEngines(const ocr_qf::AppConfig& cfg);

// ── 配置加载 ──
// 从 exeDir()/config.ini 读取配置（失败则用默认值），处理内置 Python 运行时
// 优先级、引擎吸附（配置引擎不可用时落到第一个可用引擎），并初始化 status。
// 调用方需持有 g_stateMtx。
void loadConfig(AppState& st);

} // namespace app