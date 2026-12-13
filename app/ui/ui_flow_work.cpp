// ─────────────────────────────────────────────────────────────────────────────
// ui_flow_work.cpp — 后台识别/翻译工作线程（doWork）。
// 声明见 ui_flow.hpp。2026-12-09 从 ui_flow.cpp 拆出（R 大文件治理）：
// doWork 是单函数 280 行的核心后台逻辑（输入分派 → 常驻引擎 OCR → 翻译 →
// 分段 → 状态提交），单独成文件。逻辑零改动，仅按行原样迁移。
// 依赖：clipBmp/clipText/showToast 见 ui_clipboard.cpp（经 ui_flow.hpp 声明）。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_names.hpp"
#include "eui/app.h"          // app::requestUpdate
#include "core/text_fix.hpp"  // looksLikeOneForEll（l/1 混淆检测）
#include "core/ocr_engine.hpp" // createOcrEngine / OcrBlock / SegmentedText
#include "core/translator.hpp"
#include "engines/ai/ai_engine.hpp" // AIEngine::recognizeRegions（低置信块 AI 复核）
#include "app/diag_log.hpp"
// 低置信块 AI 复核：裁块用 OpenCV（imdecode/imencode/Rect）。
// OCR_qf 目标已把 engines/onnx/deps/include 加进 include 路径
// （CMakeLists.txt:157），直接 #include "opencv2/..." 即可；
// opencv_world455.lib 本就链接，不新增依赖。
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <chrono>
#include <string>
#include <vector>
#include <algorithm>
#include <windows.h>
#include <psapi.h>   // GetProcessMemoryInfo（内存峰值采样，2026-12-10 L2）

namespace app {

// doWork 在后台线程执行 OCR/翻译。
// 截图（模态覆盖窗口）已在 UI 主线程完成，结果通过 shot 传入，避免跨线程创建 Win32 窗口。
// 跨线程安全：cfg/inputSource 在开头一次性快照；结果累积到局部变量，仅在 finish()
// 里加锁一次性提交到 AppState，绝不把锁跨 OCR/翻译等耗时调用持有。
void doWork(AppState& st, std::vector<unsigned char> shot) {
    // ── 开头快照：读取 cfg / inputSource（worker 与主线程可能并发编辑 cfg）──
    ocr_qf::AppConfig cfg;
    int inputSource = 0;
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        cfg = st.cfg;
        inputSource = st.inputSource;
    }

    // ── 结果累积到局部，finish() 里一次性锁内提交 ──
    std::string status = "处理中...";
    std::string originalText;
    std::string translatedText;
    std::vector<ocr_qf::OcrBlock> blocks;
    double engineStartMs = 0.0;
    double ocrMs = 0.0;
    double engineStopMs = 0.0;
    double translateMs = 0.0;
    double totalMs = 0.0;
    double confidence = 0.0;
    bool hasConfidence = false;
    bool lowConfidence = false;
    bool lOneSuspect = false;
    int aiReviewedCount = 0;
    // ── AI 耗时与复核统计（2026-12-10 L1 性能磁贴）──
    // aiRefineMs：低置信块 AI 复核段总耗时（裁块编码 + HTTP 请求 + 解析）。
    // 复核段未进入（开关关 / 无候选块）或候选为空时保持 0，性能卡据此
    // 条件显隐「AI 复核」磁贴。aiCandidateCount 是裁块前筛出的候选块数。
    double aiRefineMs = 0.0;
    int aiCandidateCount = 0;
    // ── L2 指标：二次识别耗时 + 内存峰值（2026-12-10 L2）──
    // refineMs：onnx 二次识别耗时，从 ocrMs 拆出——引擎在 recognize 内部
    // 计时，doWork 经 g_engine->lastRefineMs() 读回（非 onnx / 未启用为 0）。
    double refineMs = 0.0;
    // memPeakMb：识别阶段内存峰值（MB，2026-12-10 L2）。doWork 开头采样
    // 私有字节，识别后再采样，峰值 = 开头私有字节 + max(0, 识别后 - 开头)。
    // 只覆盖「识别阶段」的增量——引擎常驻的基线内存不计入（那是既有开销，
    // 不是本次识别造成的）；文本输入路径不进入识别段，恒 0（磁贴隐藏）。
    double memPeakMb = 0.0;
    // ── L3 指标：AI 复核明细（2026-12-10 L3）──
    // 三段计时：裁块编码 / HTTP 往返（引擎 stats 回填）/ 解析替换。
    // aiReqCount：实际编码进请求的裁块数；aiCropsBytes：裁块 PNG 总字节；
    // aiChangedCount：替换块中文本与 onnx 原文不一致的块数（复核真实产出）。
    double aiCropMs = 0.0;
    double aiHttpMs = 0.0;
    double aiParseMs = 0.0;
    int aiReqCount = 0;
    double aiCropsBytes = 0.0;
    int aiChangedCount = 0;
    // ── 图文对照原图（2026-12-10 方案 B）──
    // shotPath/shotW/shotH：本次识别输入的原图（PNG 临时文件路径 + 像素宽高）。
    // 识别成功时由 doWork 写入；文本输入路径不进入识别段，保持空（预览区隐藏）。
    std::string shotPath;
    int shotW = 0;
    int shotH = 0;
    // ── AI 复核提示（2026-12-10 提示补全）──
    // status 在下方会被「完成 | ...」整体重新赋值，复核相关的提示若在中途
    // 直接 status += 会被丢弃。故两类提示都存独立字符串，等最终状态行
    // 构造完毕后统一追加：
    //   · aiFailMsg   —— 复核请求失败的原因（网络/超时/无 content）；
    //   · aiSkipReason —— 开关开但 AI 地址未配置而跳过复核的原因。
    // 两者互斥（失败说明地址已配且请求已发出；跳过说明根本没发请求），
    // 但为稳妥仍按「先跳过后失败」顺序拼接，不做互斥假设。
    std::string aiSkipReason;   // 复核被跳过且需提示的原因（空串 = 无需提示）
    std::string aiFailMsg;      // 复核失败提示（空串 = 无失败）
    std::vector<ocr_qf::SegmentedText::Seg> segs;
    bool translationOk = false;

    // 把「忙碌标志复位 + 刷新界面」收口，避免任何提前返回把按钮永久锁死。
    auto finish = [&]() {
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.busy = false;
            st.status = status;
            st.originalText = std::move(originalText);
            st.translatedText = std::move(translatedText);
            st.blocks = std::move(blocks);
            st.engineStartMs = engineStartMs;
            st.ocrMs = ocrMs;
            st.engineStopMs = engineStopMs;
            st.translateMs = translateMs;
            st.totalMs = totalMs;
            st.confidence = confidence;
            st.hasConfidence = hasConfidence;
            st.lowConfidence = lowConfidence;
            st.lOneSuspect = lOneSuspect;
            st.aiReviewedCount = aiReviewedCount;
            st.aiRefineMs = aiRefineMs;
            st.aiCandidateCount = aiCandidateCount;
            st.refineMs = refineMs;
            st.memPeakMb = memPeakMb;
            st.aiCropMs = aiCropMs;
            st.aiHttpMs = aiHttpMs;
            st.aiParseMs = aiParseMs;
            st.aiReqCount = aiReqCount;
            st.aiCropsBytes = aiCropsBytes;
            st.aiChangedCount = aiChangedCount;
            st.shotPath = shotPath;
            st.shotW = shotW;
            st.shotH = shotH;
            // 图文联动与编辑状态复位（2026-12-10 方案 B/C）：新结果覆盖旧结果，
            // 旧选中块/旧编辑缓冲不再适用；previewScale/previewMode 是用户
            // 视图偏好，保留不动（同 collapseMetrics 语义）。
            st.selectedBlockIdx = -1;
            st.editMode = false;
            st.editedText.clear();
            st.hasEdits = false;
            st.segs = std::move(segs);
            st.translationOk = translationOk;
        }
        g_busy.store(false, std::memory_order_relaxed);
        app::requestUpdate();
        diag::log("doWork finish: status=\"" + status + "\" originalText len=" + std::to_string(originalText.size()));
    };

    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        st.busy = true;
    }
    app::requestUpdate();

    try {
        std::vector<unsigned char> img;
        std::string txt;

        // ── 内存峰值采样（2026-12-10 L2）──
        // 识别前记录本进程私有字节作为基线；识别后再采样，峰值 = 基线 +
        // max(0, 识别后 - 基线)（识别阶段的增量峰值）。PrivateUsage 与
        // bench --mem 模式同口径（psapi GetProcessMemoryInfo）。采样失败
        // 时 memPeakMb 保持 0，磁贴隐藏（不误导）。
        unsigned long long memPrivateBaseKb = 0;
        bool memSampled = false;
        {
            PROCESS_MEMORY_COUNTERS_EX pmc{};
            pmc.cb = sizeof(pmc);
            if (GetProcessMemoryInfo(GetCurrentProcess(),
                                     reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                                     sizeof(pmc))) {
                memPrivateBaseKb = pmc.PrivateUsage / 1024;
                memSampled = true;
            }
        }

        diag::log("doWork start, inputSource=" + std::to_string(inputSource) + ", shot size=" + std::to_string(shot.size()));
        switch (inputSource) {
            case 0: {
                // 截图已由 worker 线程完成并通过 shot 传入；这里直接使用。
                img = std::move(shot);
                if (img.empty()) {
                    // shot 为空 = 用户取消（Esc/右键）或未选中区域。
                    // 取消是用户的正常操作，不应显示「错误」状态（那会让界面看起来像出错），
                    // 而是静默恢复到初始状态：清空结果、复位忙碌标志、回到待命提示。
                    // captureScreenRegion 已对取消做硬性短路（返回空），这里绝不触发识别。
                    diag::log("doWork: shot EMPTY -> 截图已取消/未选中区域，静默恢复（不识别）");
                    status = "已取消截图";
                    originalText.clear();
                    translatedText.clear();
                    blocks.clear();
                    segs.clear();
                    engineStartMs = ocrMs = engineStopMs = translateMs = totalMs = 0.0;
                    confidence = 0.0;
                    hasConfidence = false;
                    lowConfidence = false;
                    lOneSuspect = false;
                    translationOk = false;
                    // 图文对照与编辑状态一并复位（2026-12-10 方案 B/C）
                    shotPath.clear();
                    shotW = shotH = 0;
                    finish();
                    return;
                }
                break;
            }
            case 1: {
                img = clipBmp();
                if (img.empty()) {
                    status = "错误：剪贴板中无图片 (CF_DIB)";
                    finish();
                    return;
                }
                break;
            }
            case 2: {
                txt = clipText();
                if (txt.empty()) {
                    status = "错误：剪贴板中无文字 (CF_UNICODETEXT)";
                    finish();
                    return;
                }
                break;
            }
            default:
                break;
        }

        // 计时起点：拿到输入（截图/剪贴板文字）之后才开始算，
        // 不把「用户框选截图」的等待时间计入总耗时。
        const auto tStart = std::chrono::steady_clock::now();

        if (!img.empty()) {
            // ── 常驻引擎：复用同一实例，省掉每次的模型加载开销 ──
            // cfg 里引擎路径是原始（相对）值；引擎 start 需要绝对路径，
            // 在这里解析成副本 rcfg 交给引擎，cfg（供 UI/save）保持原始值。
            const ocr_qf::AppConfig rcfg = resolvedEnginePaths(cfg);
            const int idx = static_cast<int>(cfg.engine);
            // 引擎复用判据的「模型路径」：取该引擎的关键资源路径。
            // 新增引擎时在此补分支（无本地模型的引擎如 AI 用空串占位）。
            std::string modelPath;
            switch (cfg.engine) {
                case ocr_qf::EngineType::Onnx:   modelPath = rcfg.onnx_model_dir; break;
                default:                          modelPath = ""; break;  // AI 无本地模型
            }
            // 引擎复用条件追加 det_tile_size：设置页改了分块块大小后，
            // 旧引擎实例的 start 快照已过期，必须重建才能生效。
            const bool sameEngine = (g_engine != nullptr) && (g_engineIdx == idx)
                                    && (g_engineModel == modelPath)
                                    && (g_engineTileSize == rcfg.det_tile_size);

            diag::log("doWork: sameEngine=" + std::to_string(sameEngine ? 1 : 0) + " engineIdx=" + std::to_string(idx));
            if (!sameEngine) {
                // 引擎类型/模型变化：先关闭旧引擎（计时），再创建并启动新引擎
                if (g_engine) {
                    const auto tStop0 = std::chrono::steady_clock::now();
                    g_engine->stop();
                    engineStopMs += std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - tStop0).count();
                }
                g_engine = ocr_qf::createOcrEngine(rcfg);
                if (!g_engine) {
                    // 注册表中无此引擎（配置损坏/枚举与名字表失配）
                    status = "错误：OCR 引擎不可用（engine=" + std::to_string(idx) + "）";
                    g_engineIdx = -1;
                    finish();
                    return;
                }
                const auto tEngineStart = std::chrono::steady_clock::now();
                if (!g_engine->start(rcfg)) {
                    status = "错误：OCR 引擎启动失败 (" + g_engine->name() + ")";
                    g_engine.reset();
                    g_engineIdx = -1;
                    finish();
                    return;
                }
                engineStartMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - tEngineStart).count();
                g_engineIdx = idx;
                g_engineModel = modelPath;
                g_engineTileSize = rcfg.det_tile_size;
            }

            const auto tOcr = std::chrono::steady_clock::now();
            // ── 输入尺寸追踪（2026-12-10 内存排查 P0）──
            // 背景：大区域截图会让 ORT arena 一次性扩容到数 GB 并驻留（EnableMemPattern
            // 按历史最大输入形状预留）。为把「内存峰值」对应到「具体触发的图」，
            // 在识别前记录输入编码图的像素尺寸与编码字节数。
            // 实现：imdecode 只解头拿尺寸（IMREAD_COLOR 解出完整 Mat 仅用于读 rows/cols，
            // 随即释放；相对 OCR 本身开销可忽略）。解码失败（非图片数据）时降级为 0x0，
            // 不影响识别主流程。
            // ── 原图保存（2026-12-10 方案 B 图文对照）──
            // probe 成功时把输入图 imencode 成 PNG 存临时目录，供结果卡左栏
            // 预览。识别本身用原始 img（BMP），不受影响；保存失败只影响预览，
            // 不影响识别（diag 记录）。
            // 2026-12-13 修复（第二次截图预览停留第一张）：EUI image 元素按
            // source 路径重载，固定文件名每次覆盖使 source 串不变、预览不重载；
            // 清除记录后正常是因为清除销毁预览元素、下次捕获重建才加载新文件。
            // 改序号文件名 + 写前删旧原图（临时目录恒留一张）。
            {
                int inW = 0, inH = 0;
                const cv::Mat probe = cv::imdecode(img, cv::IMREAD_COLOR);
                if (!probe.empty()) { inW = probe.cols; inH = probe.rows; }
                diag::logFormat("doWork: recognize input %dx%d px, encoded=%zu bytes, detTile=%d",
                                inW, inH, img.size(), rcfg.det_tile_size);
                // 原图保存：probe 成功才存（解码失败 = 非图片数据，无可预览）。
                if (!probe.empty()) {
                    char tmpPath[MAX_PATH] = {};
                    GetTempPathA(MAX_PATH, tmpPath);
                    const std::string tmpDir(tmpPath);
                    WIN32_FIND_DATAA fd = {};
                    HANDLE hf = FindFirstFileA((tmpDir + "ocr_qf_last_shot*.png").c_str(), &fd);
                    if (hf != INVALID_HANDLE_VALUE) {
                        do {
                            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                                DeleteFileA((tmpDir + fd.cFileName).c_str());
                        } while (FindNextFileA(hf, &fd));
                        FindClose(hf);
                    }
                    const std::string shotPng = tmpDir + "ocr_qf_last_shot_" +
                        std::to_string(GetTickCount64()) + ".png";
                    std::vector<unsigned char> png;
                    if (cv::imencode(".png", probe, png) && !png.empty()) {
                        FILE* f = nullptr;
                        if (fopen_s(&f, shotPng.c_str(), "wb") == 0 && f) {
                            fwrite(png.data(), 1, png.size(), f);
                            fclose(f);
                            shotPath = shotPng;
                            shotW = inW;
                            shotH = inH;
                            diag::log("doWork: shot saved -> " + shotPng + " (" + std::to_string(png.size()) + " bytes)");
                        } else {
                            diag::log("doWork: shot save FAILED — cannot open " + shotPng);
                        }
                    } else {
                        diag::log("doWork: shot save FAILED — imencode");
                    }
                }
            }
            ocr_qf::OcrResult r = g_engine->recognize(img);
            // ── 识别后：二次识别耗时读回 + 内存峰值（2026-12-10 L2）──
            // refineMs：onnx 引擎在 recognize 内部计时（lastRefineMs()），
            // 其他引擎恒 0（接口默认实现）。
            refineMs = g_engine->lastRefineMs();
            // memPeakMb：识别阶段增量峰值 = max(0, 识别后私有字节 - 基线)。
            // 采样失败时保持 0（磁贴隐藏，不显示误导性的 0MB）。
            if (memSampled) {
                PROCESS_MEMORY_COUNTERS_EX pmc2{};
                pmc2.cb = sizeof(pmc2);
                if (GetProcessMemoryInfo(GetCurrentProcess(),
                                         reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc2),
                                         sizeof(pmc2))) {
                    const long long deltaKb =
                        static_cast<long long>(pmc2.PrivateUsage / 1024)
                        - static_cast<long long>(memPrivateBaseKb);
                    memPeakMb = std::max(0.0, static_cast<double>(deltaKb) / 1024.0);
                }
            }
            diag::log("doWork: recognize done, ok=" + std::to_string(r.ok ? 1 : 0) + " error=\"" + r.error + "\" blocks=" + std::to_string(r.blocks.size()));
            const auto tOcrEnd = std::chrono::steady_clock::now();
            ocrMs = std::chrono::duration<double, std::milli>(tOcrEnd - tOcr).count();
            // 识别完成后不 stop，引擎常驻供下次复用（第二次起引擎启动≈0）。
            if (!r.ok) {
                status = "OCR 失败: " + r.error;
                finish();
                return;
            }

            // ── 低置信块 AI 复核（2026-12-10 新增，默认关）──
            // 触发条件：开关开 + AI URL 已配 + 当前是 onnx 引擎 + 存在
            // 置信度低于 ai_refine_threshold 的块（refine 已在 recognize
            // 内部救过一轮，这里只处理「仍低」的硬块）。
            // 流程：筛块（按置信度升序取最低 N 块）→ 裁块小图 →
            // AIEngine::recognizeRegions 一次请求复核 → 替换文本。
            // 替换策略：无条件替换（AI 无置信度，「更可信才换」规则失效），
            // 但块标记 reviewedByAI + confidence 置 0（无置信度语义），
            // 状态栏追加「AI 复核 N 块」，让用户能看出哪些块是 AI 改的。
            // ⚠ 2026-12-10（提示补全）：开关开但 AI URL 未配置时，原实现直接
            // 不进入本段、静默跳过——用户以为复核在跑，实际整段被绕过。现拆成
            // 「onnx 引擎」与「URL 已配」两级门槛：前者不满足时整段照常跳过
            //（AI 引擎/未来引擎场景无复核语义）；后者不满足时记跳过原因，
            // 在最终状态栏提示（status 在下方被重新赋值，故存独立变量延后追加，
            // 与 aiSkipReason 同款手法——见下方 status 赋值处）。
            const bool aiRefineForOnnx = cfg.ai_refine_enabled
                && cfg.engine == ocr_qf::EngineType::Onnx;
            // aiSkipReason 在函数开头声明（与 aiFailMsg 同组），此处只赋值。
            if (aiRefineForOnnx && cfg.ai_api_url.empty()) {
                aiSkipReason = "AI 复核已开启但未配置 AI 地址，已跳过";
                diag::log("doWork: AI refine skipped — ai.api_url empty");
            }
            if (aiRefineForOnnx && !cfg.ai_api_url.empty()) {
                // 复核段计时起点：覆盖筛块 → 裁块编码 → HTTP 请求 → 解析
                // 替换全段（网络往返是大头，但裁块编码在大图上也非零）。
                const auto tRefineSeg = std::chrono::steady_clock::now();
                // ① 筛选候选块：confidence < 阈值 且 未复核过
                std::vector<size_t> cand;
                for (size_t i = 0; i < r.blocks.size(); ++i) {
                    if (r.blocks[i].confidence < cfg.ai_refine_threshold
                        && !r.blocks[i].reviewedByAI)
                        cand.push_back(i);
                }
                // ② 超过上限时按置信度升序取最低的 N 块（最可疑的先复核）
                if (cand.size() > static_cast<size_t>(cfg.ai_refine_max_blocks)) {
                    std::sort(cand.begin(), cand.end(), [&](size_t a, size_t b) {
                        return r.blocks[a].confidence < r.blocks[b].confidence;
                    });
                    cand.resize(static_cast<size_t>(cfg.ai_refine_max_blocks));
                    // 恢复阅读顺序（升序裁完再按原下标排，避免裁块顺序乱）
                    std::sort(cand.begin(), cand.end());
                }
                // 候选数在截断后记录：这是「实际送去复核的块数」上限，
                // 性能卡磁贴显示「候选/替换」对（候选是请求规模、替换是产出）。
                aiCandidateCount = static_cast<int>(cand.size());
                // 复核段耗时：只要复核段实际进入（URL 已配且候选已筛出），
                // 无论裁块是否成功、请求成败与否都计时——磁贴语义是
                // 「AI 复核环节花了多久」，失败路径同样值得展示（网络超时
                // 正是用户最需要看到的耗时数据）。无候选（cand 空）时不计时，
                // aiRefineMs 保持 0，性能卡据此隐藏磁贴。
                if (!cand.empty()) {
                    // ③ 解码原图 + 裁块（外扩 4px 边距，防 det 框贴边切字）
                    //    裁块段计时（2026-12-10 L3）：解码 + 裁块 + PNG 编码。
                    //    裁块前存一份 onnx 原文快照，供替换时对比算「文本变更」
                    //   （复核真实产出：AI 只是抄写原文则复核是纯开销）。
                    const auto tCrop = std::chrono::steady_clock::now();
                    cv::Mat src = cv::imdecode(cv::Mat(img), cv::IMREAD_COLOR);
                    std::vector<std::vector<unsigned char>> crops;
                    std::vector<size_t> validIdx;   // crops 与 r.blocks 的对应下标
                    std::vector<std::string> origTexts;  // 裁块对应的 onnx 原文快照
                    if (!src.empty()) {
                        const int pad = 4;
                        for (size_t i : cand) {
                            const ocr_qf::OcrBlock& b = r.blocks[i];
                            int x0 = std::max(0, b.x - pad);
                            int y0 = std::max(0, b.y - pad);
                            int x1 = std::min(src.cols, b.x + b.w + pad);
                            int y1 = std::min(src.rows, b.y + b.h + pad);
                            if (x1 <= x0 || y1 <= y0) continue;
                            cv::Mat crop = src(cv::Rect(x0, y0, x1 - x0, y1 - y0));
                            std::vector<unsigned char> buf;
                            if (cv::imencode(".png", crop, buf)) {
                                crops.push_back(std::move(buf));
                                validIdx.push_back(i);
                                origTexts.push_back(b.text);
                            }
                        }
                    } else {
                        diag::log("doWork: AI refine skipped — imdecode failed");
                    }
                    aiCropMs = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - tCrop).count();
                    // 裁块成功数与实际请求字节（2026-12-10 L3）
                    aiReqCount = static_cast<int>(crops.size());
                    for (const auto& c : crops) aiCropsBytes += static_cast<double>(c.size());
                    // ④ 一次请求复核全部候选块
                    if (!crops.empty()) {
                        ocr_qf::AIEngine ai;
                        ai.start(cfg);
                        std::vector<std::string> texts;
                        std::string aiErr;
                        // HTTP 往返统计回填（2026-12-10 L3）：引擎侧计时
                        //（连接+发送+服务端推理+接收），失败路径同样回填。
                        ocr_qf::AIEngine::RegionStats aiStats;
                        const bool aiOk = ai.recognizeRegions(crops, texts, aiErr, &aiStats);
                        aiHttpMs = aiStats.httpMs;
                        ai.stop();
                        // 解析替换段计时（2026-12-10 L3）：HTTP 响应之后
                        // 的逐块替换 + 文本变更对比。失败路径无替换，恒 0。
                        const auto tParse = std::chrono::steady_clock::now();
                        if (aiOk) {
                            int replaced = 0;
                            for (size_t k = 0; k < validIdx.size(); ++k) {
                                ocr_qf::OcrBlock& b = r.blocks[validIdx[k]];
                                if (k < texts.size() && !texts[k].empty()) {
                                    b.text = texts[k];
                                    b.confidence = 0.0;      // AI 无置信度
                                    b.reviewedByAI = true;   // 标记供 UI 高亮
                                    ++replaced;
                                    // 文本变更对比（2026-12-10 L3）：替换但
                                    // 内容与 onnx 原文一致 → 不计入变更。
                                    if (k < origTexts.size() && texts[k] != origTexts[k])
                                        ++aiChangedCount;
                                }
                            }
                            aiReviewedCount = replaced;
                            diag::log("doWork: AI refine done, candidates=" + std::to_string(cand.size())
                                      + " crops=" + std::to_string(crops.size())
                                      + " replaced=" + std::to_string(replaced)
                                      + " changed=" + std::to_string(aiChangedCount));
                        } else {
                            // 复核失败不阻断主流程：保留 onnx 结果，状态栏提示。
                            // ⚠ 2026-12-10（提示补全）：不能直接 status += ——
                            // 下方 status 会被「完成 | ...」整体重新赋值，这里
                            // 追加的失败原因会被丢弃（用户看不到任何提示）。
                            // 故存入独立变量，在最终状态行构造后统一追加。
                            diag::log("doWork: AI refine failed: " + aiErr);
                            aiFailMsg = std::string("AI 复核失败: ") + aiErr;
                        }
                        aiParseMs = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - tParse).count();
                    }
                }
                // 复核段计时终点：放在 if (!cand.empty()) 块之外，
                // 保证「有候选但裁块全失败」等路径也记录耗时。
                aiRefineMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - tRefineSeg).count();
            }

            // 分段拼接：segs 与 originalText 文本完全一致（buildSegmented 是
            // fullText 的内部实现）。UI 据此仅对「问题块」段渲染警示黄。
            auto segmented = r.buildSegmented();
            originalText = r.fullTextOf(segmented);
            segs = std::move(segmented.segs);
            blocks = r.blocks;
            // 可信度：各识别块置信度的算术平均
            if (!r.blocks.empty()) {
                double sum = 0.0;
                for (const auto& b : r.blocks) sum += b.confidence;
                confidence = sum / static_cast<double>(r.blocks.size());
                // P1-4：置信度全为 0 表示引擎不提供置信度（AI vision 接口），
                // 与 session 层 fillConfidence 同语义：视为无置信度，不触发警示。
                hasConfidence = confidence > 0.0;
                // 低于阈值 → 标记低可信度，UI 黄色高亮提示人工审核
                lowConfidence = hasConfidence && confidence < kLowConfidenceThreshold;
                // l/1 混淆检测：任一块含「字母间 1」（如 fu1Text）也标记需审核。
                // 不自动替换（无法确定原图是单个 l 还是被吞的 ll），只提示人工核对。
                if (!lOneSuspect) {
                    for (const auto& b : r.blocks)
                        if (ocr_qf::looksLikeOneForEll(b.text)) { lOneSuspect = true; break; }
                }
            }
        } else {
            originalText = txt;
            segs.clear(); // 剪贴板文字输入无块级信息，原文整体按正常色渲染
            // 剪贴板文字输入无识别块，无可信度（也无需低可信度/l1 高亮）
            hasConfidence = false;
            lowConfidence = false;
            lOneSuspect = false;
            aiReviewedCount = 0;
        }

        if (!originalText.empty() && !cfg.target_lang.empty() && cfg.enable_translate) {
            auto tr = createTranslator(cfg);
            if (tr->start(cfg)) {
                const auto tTr = std::chrono::steady_clock::now();
                ocr_qf::TranslateResult trRes =
                    tr->translate(originalText, cfg.source_lang, cfg.target_lang);
                const auto tTrEnd = std::chrono::steady_clock::now();
                translateMs = std::chrono::duration<double, std::milli>(tTrEnd - tTr).count();
                tr->stop();
                translatedText = trRes.ok ? trRes.text : ("翻译失败: " + trRes.error);
                translationOk = trRes.ok;
            } else {
                translatedText = "翻译器启动失败";
            }
        } else if (originalText.empty()) {
            translatedText = "(无输入)";
        } else if (!cfg.enable_translate) {
            translatedText = "(已禁用翻译)";
        } else {
            translatedText = "(目标语言为空，跳过翻译)";
        }

        const auto tEnd = std::chrono::steady_clock::now();
        totalMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

        status = std::string("完成 | 引擎:") + kEngineNames[static_cast<int>(cfg.engine)]
                  + " | 后端:" + kBackendNames[static_cast<int>(cfg.translate_backend)]
                  + " | 源:" + kSourceNames[inputSource];
        // ⚠ 2026-12-10（方案 A）：OCR 源识别成功但文本为空 → 明确告知「未识别到文字」。
        // 动机：AI 引擎现在对无文字图返回 ok=true + 空文本（哨兵 NULL 方案），
        // 若状态栏只显示「完成」，用户会以为识别出了空内容或程序出错。
        // 仅 OCR 源（0=截图 / 1=剪贴板图，见 ui_names.hpp 的 kSourceNames）才追加
        // 此提示：剪贴板文字（2）本身就可能为空串，那是用户给的内容，不是识别结果。
        if (originalText.empty() && (inputSource == 0 || inputSource == 1)) {
            status += " | 未识别到文字";
        }
        // AI 复核提示：有块被 AI 重读替换时告知用户（复核块同时带
        // reviewedByAI 标记，状态栏是全局提示、块标记是逐块定位）。
        if (aiReviewedCount > 0) {
            status += " | AI 复核 " + std::to_string(aiReviewedCount) + " 块";
        }
        // ── AI 复核未生效提示（2026-12-10 提示补全）──
        // 两类提示都在复核段产生，但 status 已被上方「完成 | ...」重新赋值，
        // 中途追加会丢失，故在此统一追加：
        //   · 跳过（开关开但 AI 地址未配置）——让用户知道复核没跑及原因；
        //   · 失败（请求发出但失败）——保留 onnx 结果，附失败原因便于排错。
        // 顺序：先跳过后失败（二者语义互斥，拼接顺序仅为确定性）。
        if (!aiSkipReason.empty()) status += " | " + aiSkipReason;
        if (!aiFailMsg.empty())    status += " | " + aiFailMsg;

        // ── 识别后自动复制 ──
        // 开启时：翻译有效则复制译文，否则复制原始识别文本；关闭时不复制。
        // 识别成功提示弹窗：仅在「识别后自动复制」开启且为 OCR 源（非文字粘贴）时弹出——
        // 第一行"已复制到剪贴板"只有真实发生复制后才成立；durationSec <= 0 表示不弹。
        if (cfg.auto_copy && !originalText.empty()) {
            const bool useTranslation = cfg.enable_translate && translationOk;
            const std::string& copyText = useTranslation ? translatedText : originalText;
            setClipboardText(copyText);
            status += std::string(" | 已自动复制") + (useTranslation ? "（译文）" : "（原文）");
            diag::log(std::string("auto_copy: copied ") + (useTranslation ? "translation" : "original") + " len=" + std::to_string(copyText.size()));

            // ── 识别成功提示弹窗（OCR 源，非文字粘贴）──
            // 弹窗文本取本次实际复制到剪贴板的文本；在独立线程弹出
            //（showToast 内部创建 Win32 窗口 + 专属阻塞消息循环，不阻塞 GLFW 主线程）。
            // toast_enabled 为总开关（设置页「识别后行为」卡）：开启保持原有
            // 自动弹出逻辑，关闭则不再弹出；durationSec <= 0 同样不弹。
            // 配色从当前主题导出（resolveUiTheme(cfg.ui_theme).toast），
            // 保证「复制成功」提示框适配所有主题（在 worker 线程内解析，
            // 纯值计算无共享状态，跨线程安全）。
            if (cfg.toast_enabled && inputSource != 2 && cfg.toast_duration_sec > 0) {
                const std::string toastText = copyText;
                UiThemeName themeName = UiThemeName::Blue;
                if (!uiThemeNameFromStr(cfg.ui_theme, themeName))
                    themeName = UiThemeName::Blue;   // 非法值回落默认蓝色
                const ToastColors toastColors = resolveUiTheme(themeName).toast;
                std::thread([t = std::move(toastText), dur = cfg.toast_duration_sec,
                             fs1 = cfg.toast_font_size_line1, fs2 = cfg.toast_font_size,
                             colors = toastColors]() {
                    showToast(t, dur, fs1, fs2, colors);
                }).detach();
            }
        }
    } catch (const std::exception& e) {
        status = std::string("异常: ") + e.what();
    }

    finish();
}

} // namespace app
