// engines/onnx/ort_engine.hpp
// 原生 C++ ONNX Runtime 引擎（ORT C API 动态加载 + OpenCV + pyclipper）。
// 替代 Python worker 子进程，实现 det + rec 全管线（DB 检测 + CTC 识别）。
//
// 设计要点：
//  - ORT 采用动态加载：LoadLibrary("onnxruntime.dll") → OrtGetApiBase → GetApi(ORT_API_VERSION)。
//    彻底绕开本地损坏的 lib.exe 工具链，且无需静态链接 ORT。
//  - CUDA EP 走 vtable（SessionOptionsAppendExecutionProvider_CUDA），CPU EP 是独立导出函数
//    （OrtSessionOptionsAppendExecutionProvider_CPU，经 GetProcAddress 获取）。
//  - GPU 不可用时回退 CPU，保证功能可用。
#pragma once
#include "../../core/ocr_engine.hpp"
#include <windows.h>
#include <mutex>
#include <string>
#include <vector>
#include <utility>

// ORT C API vtable（仅前向声明 OrtApiBase/OrtApi 句柄，避免头文件依赖）
struct OrtApiBase;
struct OrtApi;
struct OrtEnv;
struct OrtSession;
struct OrtSessionOptions;
struct OrtMemoryInfo;
struct OrtValue;
struct OrtRunOptions;
struct OrtStatus;
struct OrtCUDAProviderOptions;
struct OrtTensorTypeAndShapeInfo;

// OpenCV 前向声明（完整定义在 .cpp 中）
namespace cv { class Mat; }

namespace ocr_qf {
namespace det_tile { struct TileRect; struct Poly; }

class OnnxEngine : public IOcrEngine {
public:
    OnnxEngine() = default;
    ~OnnxEngine() override;

    bool start(const AppConfig& cfg) override;
    void stop() override;
    OcrResult recognize(const std::vector<unsigned char>& image_data) override;
    std::string name() const override { return "onnx"; }
    // 上一次 recognize 内部二次识别（rec refine）的耗时（毫秒，2026-12-10 L2）。
    // recognize 末尾（mtx_ 持有期间）写入；refineEnabled_ 为 false 时写 0.0。
    double lastRefineMs() const override { return lastRefineMs_; }

    // det resize 结果（paddlex limit_side_len=960, limit_type=max, round-to-32）
    struct DetResize { int nh; int nw; double ratio_h; double ratio_w; };

private:
    // 单个分块检测：tile（原图坐标）→ 检测框列表（原图坐标，含 score）。
    // 块边长 ≤kLimitSideLen 时不再二次缩放，避免小字被缩糊。
    // 要求调用方已持有 mtx_。失败返回 false（polys 为空）。
    bool detectOneTile(const det_tile::TileRect& tile, const cv::Mat& img,
                       std::vector<det_tile::Poly>& polys);
    // ── ORT 动态加载句柄 ──
    HMODULE hOrt_ = nullptr;
    const struct OrtApiBase* apiBase_ = nullptr;
    const struct OrtApi* ort_ = nullptr;
    OrtEnv* env_ = nullptr;
    OrtSession* detSession_ = nullptr;
    OrtSession* recSession_ = nullptr;
    OrtMemoryInfo* cpuMemInfo_ = nullptr;
    OrtRunOptions* runOpts_ = nullptr;
    // CPU EP 独立导出函数指针（GetProcAddress）
    OrtStatus* (*pfnCpuEP_)(struct OrtSessionOptions*, int) = nullptr;

    // ── GPU 相关 ──
    bool useGpu_ = false;
    bool gpuReady_ = false;

    bool running_ = false;
    std::mutex mtx_;

    // ── 模型路径（start 时解析，绝对路径）──
    std::string detModelPath_;
    std::string recModelPath_;

    // ── 分块检测（start 时从 cfg.det_tile_size 快照；recognize 每次再快照一次，
    //    运行中改设置也能即时生效，无需重启引擎）──
    int tileCfgSize_ = 0;

    // ── 二次识别（rec refine，start 时从 cfg.rec_refine / cfg.rec_refine_threshold
    //    快照；recognize 每次再快照一次，运行中改设置即时生效）──
    bool refineEnabled_ = false;
    double refineThreshold_ = 0.75;
    // 上一次 recognize 内部 refineBlocks 的耗时（毫秒，2026-12-10 L2）。
    // 供 doWork 读回（IOcrEngine::lastRefineMs），recognize 每次开头归零、
    // refine 段结束时写入；mtx_ 保护（与 recognize 并发互斥）。
    double lastRefineMs_ = 0.0;
    // 低置信块定向增强预处理（rec.enhance）：二次识别的 crop 先做
    // 「灰度化 + CLAHE」对比度增强再进 rec（提升模糊/低对比度场景准确率）。
    // 与 refine 同策略：recognize 每次快照，运行中改设置即时生效。
    bool recEnhance_ = false;

    // ── ORT 会话选项（start 时快照 cfg.rec_intra_threads / cfg.rec_graph_opt）──
    // intraThreads_ 已由 resolveIntraThreads 归一（0=自动 → min(逻辑核数, cap=8)），
    // 故恒 > 0、总是显式设置；graphOpt_ 0=ORT_ALL / 1=ORT_EXTENDED（默认 1）。
    // 会话选项只在 CreateSession 时生效，改配置需重启引擎（与 refine 的"即时生效"不同）。
    int intraThreads_ = 0;
    int graphOpt_ = 0;
    // ── ORT 内存 arena 上限（start 时快照 cfg.rec_arena_limit_mb，2026-12-10）──
    // 0 = 关闭上界（默认，保持 arena 无限扩容驻留的旧行为）；
    // >0 = arena 内存上限（MB），start 时经 CreateAndRegisterAllocator 注册带上限的
    //      arena，det/rec 两个 session 共用。会话选项只在 CreateSession 时生效，
    //      改配置需重启引擎。
    int arenaLimitMb_ = 0;

    // ── ORT 辅助 ──
    std::string ortError(const OrtStatus* s) const;
    // 单次推理：输入张量名 "x"、输出张量名 "fetch_name_0"（两个模型一致）。
    // 成功返回输出 OrtValue*（调用方负责 Release），失败返回 nullptr。
    OrtValue* runSession(OrtSession* session,
                         const void* inputData, size_t dataLen,
                         const std::vector<long long>& shape);

    // ── 管线步骤（与 paddlex 对齐）──
    // det：resize(limit_side_len=960, limit_type=max, round-to-32)
    DetResize detResize(int h, int w);
    // det 后处理：pred>thresh → findContours → get_mini_boxes → box_score_fast
    //   → unclip(pyclipper) → 坐标按 1/ratio 缩回原图。
    //   scores（可选）：与返回多边形一一对应的框置信度（box_score_fast 均值），
    //   供分块去重做 NMS 优先级排序。
    std::vector<std::vector<std::pair<int,int>>> detPostprocess(
        const float* bitmap, int nh, int nw, int srcW, int srcH,
        const DetResize& rs, std::vector<double>* scores = nullptr);
    // quad crop：minAreaRect → boxPoints → sort → getPerspectiveTransform
    bool cropQuad(const cv::Mat& full, const std::vector<std::pair<int,int>>& poly, cv::Mat& out);
    // 二次识别（rec refine）：对低置信度块做「放大 crop + 重新 rec」。
    // img 为原图，polys 与 result.blocks 一一对应（crop 成功时）。
    // 流程：selectRefineBlocks 选低置信且 crop 足够大的块 → 每块 crop 放大
    // scale 倍 → 全部低置信块合并为一次 rec 批处理（避免逐块调用的开销）
    // → 仅当二次结果更可信才替换文本与置信度（几何保留首次值）。
    // 高置信块直通零开销；总识别调用 ≤2 次。返回实际替换的块数（0=无替换）。
    int refineBlocks(const cv::Mat& img,
                     const std::vector<std::vector<std::pair<int,int>>>& polys,
                     OcrResult& result);
    // rec：resize 到 H=48，/255 -0.5 /0.5，pad 到 maxW
    // CTC decode：argmax，同列重复步合并，ignored_tokens=[0](blank) 不输出但重置
    // last_idx（保证 a blank a → "aa"），6906 维→字符。详见 core/ctc_decode.hpp。
    struct CtcResult { std::string text; double confidence; };
    CtcResult ctcDecode(const float* probs, int t);

    // 字符字典（index 0=blank, 1..6904=kCharDict[0..6903], 6905=space）
    std::string dictChar(int idx) const;
};

} // namespace ocr_qf
