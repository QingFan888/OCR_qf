// ─────────────────────────────────────────────────────────────────────────────
// ui_state.cpp — AppState / RenderState / 状态锁 / 引擎缓存 / 配置加载的实现。
// 声明见 ui_state.hpp。从原 app/main.cpp 拆出（2026-12-07 重构），逻辑零改动。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_state.hpp"
#include "app/ui/ui_names.hpp"
#include "app/diag_log.hpp"    // 诊断日志开关（P2-5：loadConfig 后按 diag.enabled 设置）

#include <fstream>

namespace app {

// ── 全局量定义（声明在 ui_state.hpp）──
std::atomic<bool> g_busy{false};
bool g_configLoaded = false;
bool g_refreshStarted = false;
std::mutex g_stateMtx;

std::unique_ptr<ocr_qf::IOcrEngine> g_engine;
int g_engineIdx = -1;
std::string g_engineModel;
int g_engineTileSize = 0;

RenderState snapshotState(const AppState& st) {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    RenderState rs;
    rs.status = st.status;
    rs.originalText = st.originalText;
    rs.translatedText = st.translatedText;
    rs.busy = st.busy;
    rs.currentTab = st.currentTab;
    rs.blocks = st.blocks;
    rs.cfg = st.cfg;
    rs.engineStartMs = st.engineStartMs;
    rs.ocrMs = st.ocrMs;
    rs.engineStopMs = st.engineStopMs;
    rs.translateMs = st.translateMs;
    rs.totalMs = st.totalMs;
    rs.confidence = st.confidence;
    rs.hasConfidence = st.hasConfidence;
    rs.lowConfidence = st.lowConfidence;
    rs.lOneSuspect = st.lOneSuspect;
    rs.aiReviewedCount = st.aiReviewedCount;
    rs.aiRefineMs = st.aiRefineMs;
    rs.aiCandidateCount = st.aiCandidateCount;
    rs.refineMs = st.refineMs;
    rs.memPeakMb = st.memPeakMb;
    rs.aiCropMs = st.aiCropMs;
    rs.aiHttpMs = st.aiHttpMs;
    rs.aiParseMs = st.aiParseMs;
    rs.aiReqCount = st.aiReqCount;
    rs.aiCropsBytes = st.aiCropsBytes;
    rs.aiChangedCount = st.aiChangedCount;
    rs.segs = st.segs;
    rs.translationOk = st.translationOk;
    rs.collapseOrig = st.collapseOrig;
    rs.collapseTrans = st.collapseTrans;
    rs.collapseMetrics = st.collapseMetrics;
    rs.shotPath = st.shotPath;
    rs.shotW = st.shotW;
    rs.shotH = st.shotH;
    rs.previewScale = st.previewScale;
    rs.previewMode = st.previewMode;
    rs.selectedBlockIdx = st.selectedBlockIdx;
    rs.editMode = st.editMode;
    rs.editedText = st.editedText;
    rs.hasEdits = st.hasEdits;
    rs.collapsePreview = st.collapsePreview;
    rs.httpSvcStarting = st.httpSvcStarting;
    rs.httpSvcMsg = st.httpSvcMsg;
    rs.httpSvcMsgError = st.httpSvcMsgError;
    return rs;
}

std::string exeDir() {
    char buf[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf);
    auto p = s.find_last_of("\\/");
    return (p != std::string::npos) ? s.substr(0, p + 1) : std::string();
}

std::string resolvePath(const std::string& base, const std::string& value) {
    if (value.empty()) return value;
    if (value[0] == '/' || value[0] == '\\') return value;
    if (value.size() > 1 && value[1] == ':') return value;
    return base + value;
}

bool exists(const std::string& path) {
    return !path.empty() && GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

ocr_qf::AppConfig resolvedEnginePaths(const ocr_qf::AppConfig& cfg) {
    const std::string base = exeDir();
    ocr_qf::AppConfig r = cfg;
    r.onnx_model_dir = resolvePath(base, r.onnx_model_dir);
    r.onnx_runtime   = resolvePath(base, r.onnx_runtime);
    return r;
}

bool engineAvailable(const ocr_qf::AppConfig& cfg, ocr_qf::EngineType t) {
    const ocr_qf::AppConfig r = resolvedEnginePaths(cfg);
    // 新增引擎时在此补判定分支（与 EngineType 枚举、kEngineNames 同步）。
    switch (t) {
        case ocr_qf::EngineType::AI:     return !r.ai_api_url.empty();
        case ocr_qf::EngineType::Onnx:   return exists(r.onnx_model_dir);
    }
    return false;
}

void loadConfig(AppState& st) {
    const std::string base = exeDir();
    ocr_qf::AppConfig cfg;
    if (!ocr_qf::loadConfig(base + "config.ini", cfg)) {
        cfg = ocr_qf::defaultConfig();
        cfg.onnx_model_dir = "assets/models/PP-OCRv6_tiny";
    }

    // 引擎路径字段（onnx_model_dir / onnx_runtime）保持 config.ini 里的
    // **原始（相对）值**存入 cfg：
    //   · UI 设置框直接显示原始值（直观、可移植）；
    //   · saveConfig 回写原始值，不污染出厂的相对路径，整个目录搬到别处仍能跑。
    // 真正需要绝对路径时（可用性检测、启动引擎）由 resolvedEnginePaths() 临时解析。
    // 2026-12-09：tiny/paddle 路线移除，venv_python 解析一并下线。
    // onnx 路径缺失（config.ini 未配置）时给默认值，保证 onnx 引擎开箱可用
    if (cfg.onnx_model_dir.empty()) cfg.onnx_model_dir = "assets/models/PP-OCRv6_tiny";

    // 配置里的引擎若运行时不存在（如未配置 AI API URL 却配了 AI），
    // 吸附到第一个可用引擎，保证「UI 隐藏不可用引擎」与实际运行引擎一致，
    // 避免开箱即报「引擎启动失败」。循环上界由枚举项数推导（自适应增删）。
    if (!engineAvailable(cfg, cfg.engine)) {
        constexpr int kEngineCount = static_cast<int>(sizeof(kEngineNames) / sizeof(kEngineNames[0]));
        for (int i = 0; i < kEngineCount; ++i) {
            if (engineAvailable(cfg, static_cast<ocr_qf::EngineType>(i))) {
                cfg.engine = static_cast<ocr_qf::EngineType>(i);
                break;
            }
        }
    }

    st.cfg = cfg;
    st.busy = false;
    st.inputSource = 0;
    // P2-5：诊断日志开关按配置生效（默认关闭）。设置页改 diag.enabled 后
    // 下次 loadConfig 时同步；运行中即时生效不在本版范围（诊断日志本身
    // 就是排障辅助，重启后生效即可）。
    diag::setEnabled(cfg.diag_enabled);
    // 状态栏的引擎/后端/输入源名称与识别页分段控件共用同一组名字表，
    // 定义在 ui_names.hpp（ui_flow.cpp 与 main.cpp 也引用）。
    st.status = std::string("就绪 | 引擎:") + kEngineNames[static_cast<int>(cfg.engine)]
              + " | 后端:" + kBackendNames[static_cast<int>(cfg.translate_backend)]
              + " | 源:" + kSourceNames[st.inputSource];
}

} // namespace app