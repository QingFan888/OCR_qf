// engines/onnx/ort_engine.cpp
// 原生 C++ ONNX Runtime 引擎实现（ORT C API 动态加载 + OpenCV + pyclipper）。
//
// 管线（与 paddlex PP-OCRv6_tiny 对齐，参数已逐条核对官方源码）：
//   det:  resize(960/max, round-to-32) → /255 + ImageNet mean/std (HWC→CHW)
//          → ORT det.onnx (x[1,3,NH,NW] → fetch_name_0[1,1,NH,NW])
//          → DBPostProcess（pred>0.2 → findContours → get_mini_boxes → box_score_fast
//             → unclip(pyclipper 1.4) → 坐标按 1/ratio 缩回原图）
//   rec:  crop(quad, getPerspectiveTransform, h/w>=1.5 rot90)
//          → resize H=48（保持比例，≤max_imgW）→ /255 -0.5 /0.5 → ToBatch
//          → ORT rec.onnx (x[B,3,48,W] → fetch_name_0[B,T,6906])
//          → CTC decode（argmax, 同列重复步合并, blank(0) 不输出但重置 last_idx, 字符映射）
#include "ort_engine.hpp"

#include "deps/include/onnxruntime_c_api.h"
#include "deps/include/opencv2/core.hpp"
#include "deps/include/opencv2/imgcodecs.hpp"
#include "deps/include/opencv2/imgproc.hpp"
#include "deps/src/pyclipper/clipper.hpp"
#include "char_dict.hpp"
#include "det_tile.hpp"
#include "enhance_crop.hpp"
#include "../../core/refine_select.hpp"
#include "../../core/refine_crop.hpp"
#include "../../core/ctc_decode.hpp"
#include "../../core/block_dedup.hpp"
#include "../../core/diag_switch.hpp"   // 诊断日志开关（P2-5）
#include "../../config/app_config.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <functional>
#include <cstdio>
#include <ctime>

// CPU EP 是独立导出函数（非 vtable 成员），本地声明。
typedef OrtStatus* (*PfnCpuEP)(OrtSessionOptions*, int);

namespace ocr_qf {
namespace {

// ── det 超参 ──
constexpr int kLimitSideLen = 960;
constexpr float kThresh = 0.2f;
constexpr float kBoxThresh = 0.4f;
constexpr float kUnclipRatio = 1.4f;
constexpr int kMaxCandidates = 3000;
constexpr int kMinSize = 3;
constexpr double kDetScale = 1.0 / 255.0;
constexpr float kMean[3] = {0.485f, 0.456f, 0.406f};
constexpr float kStd[3] = {0.229f, 0.224f, 0.225f};

// ── rec 超参 ──
constexpr int kRecH = 48;
constexpr int kMaxImgW = 3200;
constexpr int kDictSize = 6904;

// ── 分块检测（det tiling）参数 ──
// 任一维度超过该尺寸才启用分块：小图整图检测本就低于 960 缩放阈值，分块无收益。
constexpr int kTileMinDim = 1200;
// 分块块大小上下限：单一来源为 config/app_config.hpp 的 kClampTileMin/Max
//（P2-4：旧实现此处重复定义 64/4096，与 config 双份常量，改一漏一）。
constexpr int kTileMin = kClampTileMin;
constexpr int kTileMax = kClampTileMax;
// 跨块去重的 IoU 阈值：重叠区同一框被两块检出时 IoU 较高（实测分块边界
// 处约 0.3~0.5），相邻不重叠的文字框 IoU 通常 <0.2。取 0.3 既能消解
// 分块边界重复检出，又不会误并相邻文字行。
constexpr double kTileDedupIou = 0.3;

constexpr const char* kInputName = "x";
constexpr const char* kOutputName = "fetch_name_0";

std::wstring toWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

// ── det 归一化（2026-12-08，P2-PERF1 向量化）──
// 旧实现逐像素 at<Vec3b> 取像素 + 3 次除/减，每像素约 9 次浮点运算且
// at<> 带边界检查，1200px 级大图单次归一化可达数十毫秒。
// 新实现：
//   1. 预计算仿射系数 (v * scale - mean) / std = v * a + b，消除逐像素除法；
//   2. cv::split 拆 BGR 三通道 + cv::Mat::convertTo 整通道仿射变换
//      （OpenCV 内部按 SIMD 批处理，无逐像素开销）；
//   3. 逐通道 memcpy 进 CHW 平面（平面间无交叉，内存拷贝即可）。
// 通道顺序与旧实现严格一致：chw 平面 0=R, 1=G, 2=B（旧代码 px[2]=R、
// px[1]=G、px[0]=B），split 的 BGR 序经 kChIdx 映射后写入。
// 数值上与旧实现等价（kDetScale 转 float 引入约 1e-7 相对误差，
// 远在 det 二值化阈值 0.2 的容忍范围内）。
void detNormalizeCHW(const cv::Mat& bgr, std::vector<float>& chw) {
    const int nh = bgr.rows, nw = bgr.cols;
    const size_t plane = static_cast<size_t>(nh) * nw;
    chw.assign(3 * plane, 0.0f);
    cv::Mat planes[3];
    cv::split(bgr, planes); // planes[0]=B, [1]=G, [2]=R
    // 仿射系数：v * (scale/std_c) - mean_c/std_c（按 RGB 通道序）
    static const float kA[3] = { static_cast<float>(kDetScale) / kStd[0],
                                 static_cast<float>(kDetScale) / kStd[1],
                                 static_cast<float>(kDetScale) / kStd[2] };
    static const float kB[3] = { -kMean[0] / kStd[0], -kMean[1] / kStd[1], -kMean[2] / kStd[2] };
    // split 的 BGR 序 → CHW 的 RGB 序：chw 平面 0 取 R(planes[2])、
    // 平面 1 取 G(planes[1])、平面 2 取 B(planes[0])。
    static const int kChIdx[3] = { 2, 1, 0 };
    for (int c = 0; c < 3; ++c) {
        cv::Mat f;
        planes[kChIdx[c]].convertTo(f, CV_32F, kA[c], kB[c]);
        std::memcpy(chw.data() + c * plane, f.data, plane * sizeof(float));
    }
}

// det resize（paddlex resize_image_type0, limit_type="max", round-to-32）
OnnxEngine::DetResize detResize(int h, int w) {
    double ratio = 1.0;
    if (std::max(h, w) > kLimitSideLen) {
        ratio = static_cast<double>(kLimitSideLen) / (h > w ? h : w);
    }
    int rh = static_cast<int>(h * ratio);
    int rw = static_cast<int>(w * ratio);
    int nh = std::max(32, static_cast<int>(std::llround(rh / 32.0)) * 32);
    int nw = std::max(32, static_cast<int>(std::llround(rw / 32.0)) * 32);
    return {nh, nw, static_cast<double>(nh) / h, static_cast<double>(nw) / w};
}

// 多边形面积（Shoelace）
double polyArea(const std::vector<double>& x, const std::vector<double>& y) {
    int n = static_cast<int>(x.size());
    if (n < 3) return 0.0;
    double a = 0.0;
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        a += x[i] * y[j] - x[j] * y[i];
    }
    return std::fabs(a) * 0.5;
}
// 多边形周长
double polyLength(const std::vector<double>& x, const std::vector<double>& y) {
    int n = static_cast<int>(x.size());
    if (n < 2) return 0.0;
    double p = 0.0;
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        p += std::hypot(x[i] - x[j], y[i] - y[j]);
    }
    return p;
}

// CTC index → 字符（0=blank 跳过；1..6904=字典；6905=space）
std::string dictChar(int idx) {
    if (idx >= 1 && idx <= kDictSize) return onnx_engine::kCharDict[idx - 1];
    if (idx == kDictSize + 1) return " ";
    return "";
}

// RotatedRect 四个顶点（等价 OpenCV boxPoints / RotatedRect::points）。
// 本 OpenCV 4.5.5（UE 构建）中 cv::boxPoints 触发 _OutputArray::create 断言，
// 故按 RotatedRect::points 公式直接计算，规避该内部调用。
std::vector<cv::Point2f> rotatedRectPoints(const cv::RotatedRect& rr) {
    float a = static_cast<float>(CV_PI * rr.angle / 180.0);
    float cos = std::cos(a), sin = std::sin(a);
    float x = rr.size.width * 0.5f * cos;
    float y = rr.size.width * 0.5f * sin;
    float u = -rr.size.height * 0.5f * sin;
    float v = rr.size.height * 0.5f * cos;
    return {
        cv::Point2f(rr.center.x - (x + u), rr.center.y - (y + v)),
        cv::Point2f(rr.center.x + (x - u), rr.center.y + (y - v)),
        cv::Point2f(rr.center.x + (x + u), rr.center.y + (y + v)),
        cv::Point2f(rr.center.x - (x - u), rr.center.y - (y - v))
    };
}

// get_mini_boxes：minAreaRect → boxPoints → sort by x → reorder（paddlex）
std::vector<cv::Point2f> getMiniBoxes(const std::vector<cv::Point>& contour, double& sside) {
    cv::RotatedRect rr = cv::minAreaRect(contour);
    std::vector<cv::Point2f> pts4 = rotatedRectPoints(rr);
    std::sort(pts4.begin(), pts4.end(),
              [](const cv::Point2f& a, const cv::Point2f& b) { return a.x < b.x; });
    int i1, i4, i2, i3;
    if (pts4[1].y > pts4[0].y) { i1 = 0; i4 = 1; } else { i1 = 1; i4 = 0; }
    if (pts4[3].y > pts4[2].y) { i2 = 2; i3 = 3; } else { i2 = 3; i3 = 2; }
    sside = std::min(rr.size.width, rr.size.height);
    return {pts4[i1], pts4[i2], pts4[i3], pts4[i4]};
}

} // namespace

// ════════════════════ ORT 辅助 ════════════════════

std::string OnnxEngine::ortError(const OrtStatus* s) const {
    if (!s || !ort_) return "unknown ORT error";
    int code = ort_->GetErrorCode(s);
    const char* msg = ort_->GetErrorMessage(s);
    std::string out = "ORT code " + std::to_string(code);
    if (msg) out += ": " + std::string(msg);
    return out;
}

OrtValue* OnnxEngine::runSession(OrtSession* session,
                                 const void* inputData, size_t dataLen,
                                 const std::vector<long long>& shape) {
    if (!ort_ || !session) return nullptr;
    const std::vector<const char*> inNames{kInputName};
    const std::vector<const char*> outNames{kOutputName};

    OrtValue* input = nullptr;
    OrtStatus* st = ort_->CreateTensorWithDataAsOrtValue(
        cpuMemInfo_, const_cast<void*>(inputData), dataLen,
        shape.data(), shape.size(),
        ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input);
    if (st) { ort_->ReleaseStatus(st); return nullptr; }

    const std::vector<const OrtValue*> inputs{input};
    std::vector<OrtValue*> outputs{nullptr};
    // Run 参数顺序（见 onnxruntime_c_api.h）：
    // session, run_options, input_names, inputs, input_len, output_names, output_names_len, outputs
    st = ort_->Run(session, runOpts_,
                    inNames.data(),
                    inputs.data(), inNames.size(),
                    outNames.data(), outNames.size(),
                    outputs.data());
    if (st) {
        ort_->ReleaseStatus(st);
        ort_->ReleaseValue(input);
        return nullptr;
    }
    ort_->ReleaseValue(input);
    return outputs[0];
}

// ════════════════════ 生命周期 ════════════════════

OnnxEngine::~OnnxEngine() { stop(); }

bool OnnxEngine::start(const AppConfig& cfg) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (running_) return true;

    char modPath[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, modPath, MAX_PATH);
    std::string base = modPath;
    auto slash = base.find_last_of('\\');
    if (slash != std::string::npos) base = base.substr(0, slash + 1);

    std::vector<std::string> candidates;
    if (!cfg.onnx_runtime.empty()) candidates.push_back(cfg.onnx_runtime);
    candidates.push_back(base + "runtime/onnxruntime.dll");
    candidates.push_back(base + "engines/onnx/runtime/onnxruntime.dll");
    candidates.push_back(base + "onnxruntime.dll");
    std::string dllPath;
    for (auto& p : candidates) {
        if (!p.empty() && GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES &&
            (GetFileAttributesA(p.c_str()) & FILE_ATTRIBUTE_DIRECTORY) == 0) { dllPath = p; break; }
    }
    if (dllPath.empty()) dllPath = "onnxruntime.dll";

    hOrt_ = LoadLibraryA(dllPath.c_str());
    if (!hOrt_) return false;

    auto pGetApiBase = reinterpret_cast<const OrtApiBase*(*)()>(
        GetProcAddress(hOrt_, "OrtGetApiBase"));
    if (!pGetApiBase) { FreeLibrary(hOrt_); hOrt_ = nullptr; return false; }
    apiBase_ = pGetApiBase();
    ort_ = apiBase_->GetApi(ORT_API_VERSION);
    if (!ort_) { FreeLibrary(hOrt_); hOrt_ = nullptr; apiBase_ = nullptr; return false; }

    pfnCpuEP_ = reinterpret_cast<PfnCpuEP>(
        GetProcAddress(hOrt_, "OrtSessionOptionsAppendExecutionProvider_CPU"));

    std::string modelDir = cfg.onnx_model_dir;
    if (!modelDir.empty() && modelDir.back() != '\\' && modelDir.back() != '/') modelDir += "\\";
    detModelPath_ = modelDir + "det/det.onnx";
    recModelPath_ = modelDir + "rec/rec.onnx";

    // 分块块大小快照：0/负值 = 关闭（整图检测）。recognize 内还会再钳制一次。
    tileCfgSize_ = cfg.det_tile_size;
    // 二次识别快照：recognize 每次再读一次，运行中改设置即时生效。
    refineEnabled_ = cfg.rec_refine;
    refineThreshold_ = cfg.rec_refine_threshold;
    // 低置信块定向增强预处理开关（同 refine 策略，即时生效）。
    recEnhance_ = cfg.rec_enhance;
    // 会话选项快照：仅 CreateSession 时生效，运行中改配置需重启引擎。
    // intraThreads_ 0 = 不设置（ORT 默认=物理核数）；graphOpt_ 0=ORT_ALL / 1=ORT_EXTENDED。
    intraThreads_ = cfg.rec_intra_threads;
    graphOpt_ = cfg.rec_graph_opt;

    OrtStatus* st = ort_->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "ocr_qf", &env_);
    if (st) { ort_->ReleaseStatus(st); return false; }

    OrtSessionOptions* options = nullptr;
    st = ort_->CreateSessionOptions(&options);
    if (st) { ort_->ReleaseStatus(st); return false; }

    // ── 会话选项（仅 onnx 引擎生效；改配置需重启引擎）──
    // 1) intra-op 线程数：CPU EP 单次推理的算子内并行度。0 = 不设置（保持 ORT 默认）。
    //    物理核多（如 16 核以上）时默认线程易因超线程/频率争抢变慢，可显式设 4~8。
    if (intraThreads_ > 0) {
        OrtStatus* stT = ort_->SetIntraOpNumThreads(options, intraThreads_);
        // 设置失败不致命：回落 ORT 默认线程数，仅影响性能。
        if (stT) ort_->ReleaseStatus(stT);
    }
    // 2) 图优化等级：默认 ORT_ENABLE_ALL（基础算子融合/常量折叠等）。
    //    ORT_EXTENDED 启用图分割等高级优化（编译期开销略增、推理更快）；
    //    其他值一律回落 ORT_ENABLE_ALL。
    {
        GraphOptimizationLevel lvl = (graphOpt_ == 1) ? ORT_ENABLE_EXTENDED
                                                      : ORT_ENABLE_ALL;
        OrtStatus* stO = ort_->SetSessionGraphOptimizationLevel(options, lvl);
        if (stO) ort_->ReleaseStatus(stO);
    }
    // 3) 内存模式优化：输入 shape 相同时（rec 固定 H=48，宽度常为 32 倍数）
    //    可复用内部内存分配，减少 Run 时的分配开销。det/rec 均为 Sequential 模式，可用。
    {
        OrtStatus* stM = ort_->EnableMemPattern(options);
        if (stM) ort_->ReleaseStatus(stM);
    }

    // GPU：仅当 CUDA provider 动态库（onnxruntime_providers_cuda.dll）存在时才注册 CUDA EP，
    // 否则 CreateSession 会因找不到该 dll 而失败（ORT 1.23 的 CUDA EP 走独立 provider dll）。
    // 检查 exe 目录与 runtime 目录两处。
    auto fileExists = [](const std::string& p) {
        DWORD a = GetFileAttributesA(p.c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };
    bool cudaDllExists =
        fileExists(base + "onnxruntime_providers_cuda.dll") ||
        fileExists(base + "engines/onnx/runtime/onnxruntime_providers_cuda.dll") ||
        fileExists(base + "runtime/onnxruntime_providers_cuda.dll");
    if (cudaDllExists) {
        OrtCUDAProviderOptions cudaOpts{};
        cudaOpts.device_id = 0;
        OrtStatus* stGpu = ort_->SessionOptionsAppendExecutionProvider_CUDA(options, &cudaOpts);
        useGpu_ = (stGpu == nullptr);
        if (stGpu) ort_->ReleaseStatus(stGpu);
    } else {
        useGpu_ = false;
    }
    // CPU 执行器：CUDA 未注册时作为唯一 EP 追加；注册了 CUDA 时仍追加作为后备。
    if (pfnCpuEP_) {
        OrtStatus* stCpu = pfnCpuEP_(options, 0);
        if (stCpu) ort_->ReleaseStatus(stCpu);
    }

    std::wstring detW = toWide(detModelPath_);
    std::wstring recW = toWide(recModelPath_);
    st = ort_->CreateSession(env_, detW.c_str(), options, &detSession_);
    if (st) {
        ort_->ReleaseStatus(st); ort_->ReleaseSessionOptions(options); return false;
    }
    st = ort_->CreateSession(env_, recW.c_str(), options, &recSession_);
    if (st) {
        ort_->ReleaseStatus(st); ort_->ReleaseSessionOptions(options); return false;
    }
    ort_->ReleaseSessionOptions(options);

    st = ort_->CreateMemoryInfo("Cpu", OrtDeviceAllocator, 0, OrtMemTypeDefault, &cpuMemInfo_);
    if (st) { ort_->ReleaseStatus(st); return false; }
    st = ort_->CreateRunOptions(&runOpts_);
    if (st) { ort_->ReleaseStatus(st); return false; }

    running_ = true;
    return true;
}

void OnnxEngine::stop() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (runOpts_) { ort_->ReleaseRunOptions(runOpts_); runOpts_ = nullptr; }
    if (cpuMemInfo_) { ort_->ReleaseMemoryInfo(cpuMemInfo_); cpuMemInfo_ = nullptr; }
    if (recSession_) { ort_->ReleaseSession(recSession_); recSession_ = nullptr; }
    if (detSession_) { ort_->ReleaseSession(detSession_); detSession_ = nullptr; }
    if (env_) { ort_->ReleaseEnv(env_); env_ = nullptr; }
    if (hOrt_) { FreeLibrary(hOrt_); hOrt_ = nullptr; }
    apiBase_ = nullptr;
    ort_ = nullptr;
    pfnCpuEP_ = nullptr;
    useGpu_ = false;
    running_ = false;
}

// ════════════════════ det 后处理 ════════════════════

OnnxEngine::DetResize OnnxEngine::detResize(int h, int w) {
    return ::ocr_qf::detResize(h, w);
}

std::vector<std::vector<std::pair<int, int>>> OnnxEngine::detPostprocess(
        const float* bitmap, int nh, int nw, int srcW, int srcH,
        const DetResize& rs, std::vector<double>* scores) {
    // 二值化：pred > thresh（paddlex segmentation）
    cv::Mat mask(nh, nw, CV_8UC1, cv::Scalar(0));
    for (int y = 0; y < nh; ++y)
        for (int x = 0; x < nw; ++x)
            if (bitmap[y * nw + x] > kThresh) mask.at<uchar>(y, x) = 255;

    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(mask, contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);

    std::vector<std::vector<std::pair<int, int>>> result;
    int num = std::min<int>(static_cast<int>(contours.size()), kMaxCandidates);
    for (int i = 0; i < num; ++i) {
        const std::vector<cv::Point>& contour = contours[i];
        if (contour.size() < 3) continue;

        // get_mini_boxes
        double sside = 0.0;
        std::vector<cv::Point2f> box4 = getMiniBoxes(contour, sside);
        if (sside < kMinSize) continue;

        // box_score_fast：bbox 内 pred 加权均值（mask=多边形）
        float xminf = std::min({box4[0].x, box4[1].x, box4[2].x, box4[3].x});
        float xmaxf = std::max({box4[0].x, box4[1].x, box4[2].x, box4[3].x});
        float yminf = std::min({box4[0].y, box4[1].y, box4[2].y, box4[3].y});
        float ymaxf = std::max({box4[0].y, box4[1].y, box4[2].y, box4[3].y});
        int xmin = std::max(0, std::min(nw - 1, static_cast<int>(std::floor(xminf))));
        int xmax = std::max(0, std::min(nw - 1, static_cast<int>(std::ceil(xmaxf))));
        int ymin = std::max(0, std::min(nh - 1, static_cast<int>(std::floor(yminf))));
        int ymax = std::max(0, std::min(nh - 1, static_cast<int>(std::ceil(ymaxf))));
        if (xmin >= xmax || ymin >= ymax) continue;
        int mw = xmax - xmin + 1, mh = ymax - ymin + 1;
        cv::Mat subMask(mh, mw, CV_8UC1, cv::Scalar(0));
        std::vector<std::vector<cv::Point>> poly;
        std::vector<cv::Point> lp;
        for (auto& p : box4) lp.push_back(cv::Point(static_cast<int>(p.x - xmin), static_cast<int>(p.y - ymin)));
        poly.push_back(lp);
        cv::fillPoly(subMask, poly, cv::Scalar(1));
        // bitmap 子区域（非拥有，仅视图）
        cv::Mat bitmapSub(nh, nw, CV_32FC1, const_cast<float*>(bitmap));
        cv::Scalar m = cv::mean(bitmapSub(cv::Rect(xmin, ymin, mw, mh)), subMask);
        double score = static_cast<double>(m.val[0]);
        if (kBoxThresh > score) continue;
        // 记录框置信度（供分块去重 NMS 排序；整图路径不传 scores 则无额外开销）
        if (scores) scores->push_back(score);

        // unclip（pyclipper，distance = area * unclip_ratio / length）
        std::vector<double> xs{box4[0].x, box4[1].x, box4[2].x, box4[3].x};
        std::vector<double> ys{box4[0].y, box4[1].y, box4[2].y, box4[3].y};
        double area = polyArea(xs, ys);
        double len = polyLength(xs, ys);
        if (len <= 0) continue;
        double distance = area * kUnclipRatio / len;
        ClipperLib::ClipperOffset offset(2.0, 0.25);
        ClipperLib::Path path;
        for (int k = 0; k < 4; ++k)
            path << ClipperLib::IntPoint(static_cast<long long>(xs[k]), static_cast<long long>(ys[k]));
        offset.AddPath(path, ClipperLib::jtRound, ClipperLib::etClosedPolygon);
        ClipperLib::Paths expanded;
        offset.Execute(expanded, distance);
        if (expanded.empty()) continue;
        std::vector<cv::Point> ubContour;
        for (auto& p : expanded[0])
            ubContour.push_back(cv::Point(static_cast<int>(std::lround(p.X)), static_cast<int>(std::lround(p.Y))));

        // 再次 get_mini_boxes（unclip 后）
        double sside2 = 0.0;
        std::vector<cv::Point2f> ub4 = getMiniBoxes(ubContour, sside2);
        if (sside2 < kMinSize + 2) continue;

        // 坐标缩回原图（/ratio）
        std::vector<std::pair<int, int>> polyOrig;
        for (auto& p : ub4) {
            int ox = static_cast<int>(std::lround(p.x / rs.ratio_w));
            int oy = static_cast<int>(std::lround(p.y / rs.ratio_h));
            ox = std::max(0, std::min(ox, srcW));
            oy = std::max(0, std::min(oy, srcH));
            polyOrig.push_back({ox, oy});
        }
        result.push_back(polyOrig);
    }
    return result;
}

// ════════════════════ 分块检测（det tiling）════════════════════
// 单个分块：tile（原图坐标）→ 框列表（原图坐标 + 置信度）。
// 关键点：块边长 ≤kLimitSideLen 时跳过 resize，让块以原始分辨率进 det，
// 这正是分块相对整图检测的核心收益（绕开 960px 缩放上限）。
// 要求调用方已持有 mtx_。

bool OnnxEngine::detectOneTile(const det_tile::TileRect& tile, const cv::Mat& img,
                               std::vector<det_tile::Poly>& polys) {
    // 1. 截取块（坐标钳制在图内）
    int x0 = std::max(0, std::min(tile.x0, img.cols));
    int y0 = std::max(0, std::min(tile.y0, img.rows));
    int x1 = std::max(x0, std::min(tile.x1, img.cols));
    int y1 = std::max(y0, std::min(tile.y1, img.rows));
    if (x1 <= x0 || y1 <= y0) return false;
    cv::Mat sub = img(cv::Rect(x0, y0, x1 - x0, y1 - y0));
    int subH = sub.rows, subW = sub.cols;

    // 2. resize：仅当块超过 det 缩放上限才缩（否则保持原分辨率）
    DetResize rs = detResize(subH, subW);
    bool needResize = (rs.nh != subH || rs.nw != subW);
    cv::Mat resized;
    if (needResize) cv::resize(sub, resized, cv::Size(rs.nw, rs.nh), 0, 0, cv::INTER_LINEAR);
    const cv::Mat& r = needResize ? resized : sub;
    int nh = r.rows, nw = r.cols;

    // 3. normalize（HWC→CHW，BGR→RGB）+ ORT det（向量化，P2-PERF1）
    std::vector<float> chw;
    detNormalizeCHW(r, chw);
    OrtValue* detOut = runSession(detSession_, chw.data(), chw.size() * sizeof(float),
                                  {1, 3, nh, nw});
    if (!detOut) return false;
    float* pred = nullptr;
    OrtStatus* st = ort_->GetTensorMutableData(detOut, reinterpret_cast<void**>(&pred));
    if (st || !pred) {
        ort_->ReleaseValue(detOut);
        return false;
    }
    std::vector<double> boxScores;
    auto raw = detPostprocess(pred, nh, nw, subW, subH, rs, &boxScores);
    ort_->ReleaseValue(detOut);

    // 4. 坐标映射回原图 + 打包（块局部 → 原图偏移）
    for (size_t i = 0; i < raw.size(); ++i) {
        det_tile::Poly p;
        p.score = (i < boxScores.size()) ? boxScores[i] : 0.0;
        for (auto& pt : raw[i])
            p.pts.push_back({pt.first + x0, pt.second + y0});
        polys.push_back(std::move(p));
    }
    return true;
}

// ════════════════════ crop ════════════════════

bool OnnxEngine::cropQuad(const cv::Mat& full,
                          const std::vector<std::pair<int, int>>& poly, cv::Mat& out) {
    if (poly.size() != 4) return false;
    // paddlex get_minarea_rect_crop：minAreaRect → boxPoints → sort → reorder
    std::vector<cv::Point> pts;
    for (auto& p : poly) pts.push_back(cv::Point(p.first, p.second));
    cv::RotatedRect rr = cv::minAreaRect(pts);
    std::vector<cv::Point2f> pts4 = rotatedRectPoints(rr);
    std::sort(pts4.begin(), pts4.end(),
              [](const cv::Point2f& a, const cv::Point2f& b) { return a.x < b.x; });
    int ia, ib, ic, id;
    if (pts4[1].y > pts4[0].y) { ia = 0; id = 1; } else { ia = 1; id = 0; }
    if (pts4[3].y > pts4[2].y) { ib = 2; ic = 3; } else { ib = 3; ic = 2; }
    std::vector<cv::Point2f> box = {pts4[ia], pts4[ib], pts4[ic], pts4[id]};

    // paddlex get_rotate_crop_image
    double w0 = std::hypot(box[0].x - box[1].x, box[0].y - box[1].y);
    double w1 = std::hypot(box[3].x - box[2].x, box[3].y - box[2].y);
    double h0 = std::hypot(box[3].x - box[0].x, box[3].y - box[0].y);
    double h1 = std::hypot(box[2].x - box[1].x, box[2].y - box[1].y);
    int cropW = static_cast<int>(std::max(w0, w1));
    int cropH = static_cast<int>(std::max(h0, h1));
    if (cropW < 1 || cropH < 1) return false;

    std::vector<cv::Point2f> src = box;
    std::vector<cv::Point2f> dst = {
        cv::Point2f(0, 0), cv::Point2f(static_cast<float>(cropW), 0),
        cv::Point2f(static_cast<float>(cropW), static_cast<float>(cropH)),
        cv::Point2f(0, static_cast<float>(cropH))
    };
    cv::Mat M = cv::getPerspectiveTransform(src, dst);
    cv::warpPerspective(full, out, M, cv::Size(cropW, cropH),
                        cv::BORDER_REPLICATE, cv::INTER_CUBIC);
    // h/w >= 1.5 → rot90（paddlex 默认逆时针）
    if (static_cast<double>(out.rows) / out.cols >= 1.5)
        cv::rotate(out, out, cv::ROTATE_90_COUNTERCLOCKWISE);
    return !out.empty();
}

// ════════════════════ 二次识别（rec refine）════════════════════
// 对低置信度块放大后重识别，取更可信的结果替换。
// 开销控制：高置信块直通（不重识别）；全部低置信块合并为一次 rec 批处理；
// 每块最多二次识别 1 次（总识别调用 ≤2 次）。
// 要求调用方已持有 mtx_（recognize 内调用）。
// 前置约定：polys 与 result.blocks 一一对应（crop 全部成功的场景，
// 即 crops.size()==polys.size()），refineBlocks 按块下标取对应 poly。

// 诊断日志（追加到 exe 同目录 OCR_qf_diagnose.log，与 app/diag_log.hpp 同格式）。
// P2-5：受 core/diag_switch.hpp 全局开关控制（默认关闭），单文件超过 2MB
// 自动轮转为 .log.1，避免无限增长。
static void refineDiagLog(const std::string& msg) {
    if (!ocr_qf::isDiagEnabled()) return;
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    auto pos = s.find_last_of("\\/");
    if (pos != std::string::npos) s = s.substr(0, pos + 1);
    s += "OCR_qf_diagnose.log";
    // 轮转检查（与 app/diag_log.hpp 同逻辑）
    {
        WIN32_FILE_ATTRIBUTE_DATA fd{};
        if (GetFileAttributesExA(s.c_str(), GetFileExInfoStandard, &fd)) {
            const long long size = (static_cast<long long>(fd.nFileSizeHigh) << 32)
                                 | static_cast<long long>(fd.nFileSizeLow);
            if (size >= ocr_qf::kDiagMaxLogBytes) {
                const std::string bak = s + ".1";
                DeleteFileA(bak.c_str());
                MoveFileExA(s.c_str(), bak.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        }
    }
    // P2-1：fopen 在 MSVC 下触发 C4996 弃用警告，改用 fopen_s
    FILE* f = nullptr;
    if (fopen_s(&f, s.c_str(), "ab") != 0 || !f) return;
    char ts[32] = {};
    std::time_t now = std::time(nullptr);
    std::tm tmv = {};
    localtime_s(&tmv, &now);
    std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
    fprintf(f, "[%s] [pid=%lu tid=%lu] %s\n", ts,
            (unsigned long)GetCurrentProcessId(),
            (unsigned long)GetCurrentThreadId(), msg.c_str());
    fflush(f);
    fclose(f);
}

// ── 增强预处理（低置信块定向增强，步骤 F）──
// 实现已移至 engines/onnx/enhance_crop.hpp（纯 cv 变换，可独立单测）。

int OnnxEngine::refineBlocks(const cv::Mat& img,
                             const std::vector<std::vector<std::pair<int, int>>>& polys,
                             OcrResult& result) {
    // 运行中改设置即时生效：每次识别都重新快照配置（与 det_tile_size 同策略）。
    RefineParams p;
    p.enabled = refineEnabled_;
    p.threshold = refineThreshold_;
    p.scale = 2.0;   // 放大倍数：固定 2 倍，兼顾精度与耗时（见 core/refine_select.hpp）
    p.enhance = recEnhance_;   // 增强预处理开关（rec.enhance，运行中即时生效）

    std::vector<size_t> idx = selectRefineBlocks(result, p);
    if (idx.empty()) return 0;
    {
        std::string m = "refine: candidates=" + std::to_string(idx.size())
                      + (p.enhance ? " [enhance=on]" : "");
        for (size_t i : idx) {
            m += " [" + std::to_string(i) + "] conf=" + std::to_string(result.blocks[i].confidence);
        }
        refineDiagLog(m);
    }

    // ── 放大重 crop（可选：先增强预处理）──
    // 以块外接矩形为中心按 p.scale 扩展（超出原图部分裁剪），重新透视 crop。
    // 增强开启时对 crop 做「灰度化 + CLAHE」（enhanceCrop），再进 rec 准备。
    // 同步记录有效下标：构建失败的块不进 crops，也不进 validIdx，
    // 保证 crops 与 validIdx 一一对应（CTC 解码结果按此回填）。
    std::vector<cv::Mat> crops;
    std::vector<size_t> validIdx;
    crops.reserve(idx.size());
    validIdx.reserve(idx.size());
    for (size_t i : idx) {
        if (i >= polys.size()) continue;
        // 放大裁剪矩形几何（纯逻辑已移至 core/refine_crop.hpp，可独立单测）
        int x0 = 0, y0 = 0, rw = 0, rh = 0;
        if (!ocr_qf::refineCropRect(polys[i], img.cols, img.rows, p.scale,
                                    x0, y0, rw, rh)) continue;
        int x1 = x0 + rw, y1 = y0 + rh;
        // 以放大区域的四角构造 poly（cropQuad 会取 minAreaRect 再透视）
        std::vector<std::pair<int,int>> quad = {
            {x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}
        };
        cv::Mat c;
        if (!cropQuad(img, quad, c)) continue;
        // ── 增强预处理（可选）──
        // 灰度化 + CLAHE 提升局部对比度，帮助 rec 在模糊/低对比度场景
        // 拉开笔画与背景的灰度差；灰度经 GRAY2BGR 保持 3 通道，
        // 模型输入形状与归一化路径不变。
        if (p.enhance) c = enhanceCrop(c);
        crops.push_back(c);
        validIdx.push_back(i);
    }
    if (crops.empty()) return 0;

    // ── 合并为一次 rec 批处理 ──
    // 与 recognize 主流程的 rec 准备一致：resize H=48（保持比例，≤kMaxImgW）
    // → ToBatch pad 到 maxW → /255 -0.5 /0.5 → ORT → CTC decode。
    std::vector<cv::Mat> recImgs;
    std::vector<int> recWidths;
    for (auto& c : crops) {
        int ch = c.rows, cw = c.cols;
        double ratio = static_cast<double>(cw) / ch;
        int resized_w = static_cast<int>(std::ceil(kRecH * ratio));
        if (resized_w > kMaxImgW) resized_w = kMaxImgW;
        if (resized_w < 1) resized_w = 1;
        cv::Mat ri;
        cv::resize(c, ri, cv::Size(resized_w, kRecH), 0, 0, cv::INTER_LINEAR);
        recImgs.push_back(ri);
        recWidths.push_back(resized_w);
    }
    int maxW = *std::max_element(recWidths.begin(), recWidths.end());
    size_t B = recImgs.size();
    std::vector<float> batch(static_cast<size_t>(B) * 3 * kRecH * maxW, 0.0f);
    for (size_t b = 0; b < B; ++b) {
        const cv::Mat& im = recImgs[b];
        int w = recWidths[b];
        for (int y = 0; y < kRecH; ++y)
            for (int x = 0; x < w; ++x) {
                cv::Vec3b px = im.at<cv::Vec3b>(y, x);
                size_t base = (b * 3 * kRecH + y) * maxW + x;
                batch[base]             = (static_cast<float>(px[2]) / 255.0f - 0.5f) / 0.5f;
                batch[base + kRecH * maxW] = (static_cast<float>(px[1]) / 255.0f - 0.5f) / 0.5f;
                batch[base + 2 * kRecH * maxW] = (static_cast<float>(px[0]) / 255.0f - 0.5f) / 0.5f;
            }
    }
    OrtValue* recOut = runSession(recSession_, batch.data(), batch.size() * sizeof(float),
                                  {static_cast<long long>(B), 3, kRecH, maxW});
    if (!recOut) return 0;   // 二次识别失败：静默保留首次结果（主结果仍可用）
    float* probs = nullptr;
    OrtStatus* st = ort_->GetTensorMutableData(recOut, reinterpret_cast<void**>(&probs));
    if (st || !probs) {
        ort_->ReleaseValue(recOut);
        return 0;
    }
    int T = 0;
    {
        OrtTensorTypeAndShapeInfo* shapeInfo = nullptr;
        if (ort_->GetTensorTypeAndShape(recOut, &shapeInfo) == nullptr && shapeInfo) {
            size_t dimCount = 0;
            if (ort_->GetDimensionsCount(shapeInfo, &dimCount) == nullptr && dimCount >= 2) {
                int64_t dims[8] = {0};
                if (ort_->GetDimensions(shapeInfo, dims, dimCount) == nullptr)
                    T = static_cast<int>(dims[1]);
            }
            ort_->ReleaseTensorTypeAndShapeInfo(shapeInfo);
        }
    }
    if (T <= 0) {
        ort_->ReleaseValue(recOut);
        return 0;
    }
    // ── 解码 + 合并 ──
    // crops 与 validIdx 一一对应（构建时同步记录），按 validIdx 顺序解码。
    // applyRefineBlocks 内部再做一次「更可信才替换」的双保险。
    std::vector<std::string> texts;
    std::vector<double> confs;
    texts.reserve(B);
    confs.reserve(B);
    for (size_t b = 0; b < B; ++b) {
        const float* rowBase = probs + b * T * (kDictSize + 2);
        auto ctc = ctcDecode(rowBase, T);
        texts.push_back(ctc.text);
        confs.push_back(ctc.confidence);
    }
    int replaced = applyRefineBlocks(result, validIdx, texts, confs);
    ort_->ReleaseValue(recOut);
    {
        std::string m = "refine: done crops=" + std::to_string(crops.size())
                      + " replaced=" + std::to_string(replaced);
        for (size_t b = 0; b < B; ++b) {
            m += " | crop[" + std::to_string(b) + "] conf=" + std::to_string(confs[b])
               + " text='" + texts[b] + "'";
        }
        refineDiagLog(m);
    }
    return replaced;
}

// ════════════════════ rec CTC decode ════════════════

OnnxEngine::CtcResult OnnxEngine::ctcDecode(const float* probs, int t) {
    // 解码纯逻辑已移至 core/ctc_decode.hpp（可独立单测）；
    // 字符映射仍走本文件的 dictChar（依赖 kCharDict）。
    auto r = ctcDecodeProbs(probs, t, kDictSize,
                            [this](int idx) { return dictChar(idx); });
    return {r.text, r.confidence};
}

std::string OnnxEngine::dictChar(int idx) const {
    return ::ocr_qf::dictChar(idx);
}

// ════════════════════ recognize 主流程 ════════════════

OcrResult OnnxEngine::recognize(const std::vector<unsigned char>& image_data) {
    OcrResult result;
    if (!running_) {
        result.ok = false;
        result.error = "engine not started";
        return result;
    }
    std::lock_guard<std::mutex> lk(mtx_);

    // 1. 解码
    std::vector<unsigned char> buf(image_data.begin(), image_data.end());
    cv::Mat img = cv::imdecode(cv::Mat(buf, false), cv::IMREAD_COLOR);
    if (img.empty()) {
        result.ok = false;
        result.error = "image decode failed";
        return result;
    }
    int H = img.rows, W = img.cols;

    // 2. det：整图（原行为）或分块滑窗（det_tile_size>0 且图超过分块阈值）。
    //    分块绕开 det 960px 缩放上限：每块以原始分辨率进 det，小字不再被缩糊。
    //    跨块去重（IoU 贪心 NMS）消解重叠区的重复检出。
    const int tileSize = std::max(0, std::min(tileCfgSize_, kTileMax));
    const bool doTile = (tileSize >= kTileMin)
                        && (W > kTileMinDim || H > kTileMinDim);
    std::vector<std::vector<std::pair<int, int>>> polys;

    if (doTile) {
        auto tiles = det_tile::planTiles(W, H, tileSize);
        std::vector<det_tile::Poly> all;
        bool anyOk = false;
        for (auto& t : tiles) {
            std::vector<det_tile::Poly> tilePolys;
            if (detectOneTile(t, img, tilePolys)) {
                anyOk = true;
                for (auto& p : tilePolys) all.push_back(std::move(p));
            }
        }
        if (!anyOk) {
            result.ok = false;
            result.error = "det tile ORT run failed";
            return result;
        }
        // 跨块去重：重叠区同一框被两块检出 → 保留置信度高者
        auto keep = det_tile::dedupByIou(all, kTileDedupIou);
        polys.reserve(keep.size());
        for (size_t k : keep) polys.push_back(all[k].pts);
    } else {
        // 整图路径（与原实现一致）
        DetResize rs = detResize(H, W);
        cv::Mat resized;
        cv::resize(img, resized, cv::Size(rs.nw, rs.nh), 0, 0, cv::INTER_LINEAR);

        int nh = rs.nh, nw = rs.nw;
        const cv::Mat& r = resized;
        // normalize（HWC→CHW，BGR→RGB）：向量化实现（P2-PERF1）
        std::vector<float> chw;
        detNormalizeCHW(r, chw);

        // ORT det（dataLen 为字节数 = 元素数 * sizeof(float)）
        OrtValue* detOut = runSession(detSession_, chw.data(), chw.size() * sizeof(float),
                                      {1, 3, nh, nw});
        if (!detOut) {
            result.ok = false;
            result.error = "det ORT run failed";
            return result;
        }
        float* pred = nullptr;
        OrtStatus* st = ort_->GetTensorMutableData(detOut, reinterpret_cast<void**>(&pred));
        if (st || !pred) {
            ort_->ReleaseValue(detOut);
            result.ok = false;
            result.error = "det output read failed";
            return result;
        }
        polys = detPostprocess(pred, nh, nw, W, H, rs);
        ort_->ReleaseValue(detOut);
    }

    if (polys.empty()) {
        result.ok = true;
        return result;
    }

    // 4. crop + rec 准备
    std::vector<cv::Mat> crops;
    for (auto& poly : polys) {
        cv::Mat c;
        if (cropQuad(img, poly, c)) crops.push_back(c);
    }
    if (crops.empty()) {
        result.ok = true;
        return result;
    }

    // rec resize 每行 → (H=48, resized_w)，记录 resized_w
    std::vector<cv::Mat> recImgs;
    std::vector<int> recWidths;
    for (auto& c : crops) {
        int ch = c.rows, cw = c.cols;
        double ratio = static_cast<double>(cw) / ch;
        int resized_w = static_cast<int>(std::ceil(kRecH * ratio));
        if (resized_w > kMaxImgW) resized_w = kMaxImgW;
        if (resized_w < 1) resized_w = 1;
        cv::Mat ri;
        cv::resize(c, ri, cv::Size(resized_w, kRecH), 0, 0, cv::INTER_LINEAR);
        recImgs.push_back(ri);
        recWidths.push_back(resized_w);
    }
    int maxW = *std::max_element(recWidths.begin(), recWidths.end());

    // ToBatch：pad 到 maxW，/255 -0.5 /0.5，HWC→CHW，stack → [B,3,48,maxW]
    size_t B = recImgs.size();
    std::vector<float> batch(static_cast<size_t>(B) * 3 * kRecH * maxW, 0.0f);
    for (size_t b = 0; b < B; ++b) {
        const cv::Mat& im = recImgs[b];
        int w = recWidths[b];
        for (int y = 0; y < kRecH; ++y)
            for (int x = 0; x < w; ++x) {
                cv::Vec3b px = im.at<cv::Vec3b>(y, x);
                size_t base = (b * 3 * kRecH + y) * maxW + x;
                batch[base]             = (static_cast<float>(px[2]) / 255.0f - 0.5f) / 0.5f;
                batch[base + kRecH * maxW] = (static_cast<float>(px[1]) / 255.0f - 0.5f) / 0.5f;
                batch[base + 2 * kRecH * maxW] = (static_cast<float>(px[0]) / 255.0f - 0.5f) / 0.5f;
            }
    }

    // ORT rec（batch，dataLen 为字节数）
    OrtValue* recOut = runSession(recSession_, batch.data(), batch.size() * sizeof(float),
                                  {static_cast<long long>(B), 3, kRecH, maxW});
    if (!recOut) {
        result.ok = false;
        result.error = "rec ORT run failed";
        return result;
    }
    float* probs = nullptr;
    OrtStatus* st = ort_->GetTensorMutableData(recOut, reinterpret_cast<void**>(&probs));
    if (st || !probs) {
        ort_->ReleaseValue(recOut);
        result.ok = false;
        result.error = "rec output read failed";
        return result;
    }
    // 输出 [B, T, 6906]。T 从 ORT 输出张量形状读取（GetTensorTypeAndShape）。
    int T = 0;
    {
        OrtTensorTypeAndShapeInfo* shapeInfo = nullptr;
        if (ort_->GetTensorTypeAndShape(recOut, &shapeInfo) == nullptr && shapeInfo) {
            size_t dimCount = 0;
            if (ort_->GetDimensionsCount(shapeInfo, &dimCount) == nullptr && dimCount >= 2) {
                int64_t dims[8] = {0};
                if (ort_->GetDimensions(shapeInfo, dims, dimCount) == nullptr)
                    T = static_cast<int>(dims[1]);
            }
            ort_->ReleaseTensorTypeAndShapeInfo(shapeInfo);
        }
    }
    if (T <= 0) {
        ort_->ReleaseValue(recOut);
        result.ok = false;
        result.error = "rec output shape invalid (T<=0)";
        return result;
    }

    // 5. 组装结果（每 box 一个 block）
    for (size_t b = 0; b < B; ++b) {
        const float* rowBase = probs + b * T * (kDictSize + 2);
        auto ctc = ctcDecode(rowBase, T);
        const auto& poly = polys[b];
        int minx = INT_MAX, miny = INT_MAX, maxx = 0, maxy = 0;
        for (auto& p : poly) {
            minx = std::min(minx, p.first); maxx = std::max(maxx, p.first);
            miny = std::min(miny, p.second); maxy = std::max(maxy, p.second);
        }
        OcrBlock blk;
        blk.text = ctc.text;
        blk.x = minx; blk.y = miny;
        blk.w = maxx - minx; blk.h = maxy - miny;
        blk.confidence = ctc.confidence; // 行级置信度（CTC 选中字符最大概率均值）
        result.blocks.push_back(std::move(blk));
    }
    ort_->ReleaseValue(recOut);
    // ── 二次识别（rec refine，可选）──
    // 在 sortInReadingOrder 之前执行：此时 blocks 与 polys 一一对应（同一循环
    // 按序 push），refineBlocks 按块下标取 poly 放大重识别，仅替换文本与置信度。
    // 关闭（默认）或无低置信块时零开销（selectRefineBlocks 返回空直接返回）。
    if (refineEnabled_) {
        refineBlocks(img, polys, result);
    }
    // ── 文本级重复框去重（仅分块路径）──
    // dedupByIou 只消解「框重叠」的重复；分块边界把同一行文字切开时，
    // 两块可能各自检出并 rec 出两个不重叠但文本相近的框（IoU=0，NMS 漏网），
    // 这里按「文本相同 + 几何近似（中心点距离 < max(w,h)*0.8）」合并，
    // 保留置信度更高/文本更完整者。整图路径不存在该问题，跳过。
    if (doTile && result.blocks.size() > 1) {
        auto keep = dedupByText(result.blocks);
        if (keep.size() < result.blocks.size()) {
            std::vector<OcrBlock> kept;
            kept.reserve(keep.size());
            for (size_t k : keep) kept.push_back(std::move(result.blocks[k]));
            result.blocks.swap(kept);
        }
    }
    // 检测框原始顺序（findContours）不代表阅读顺序，
    // 这里按 行聚类→行内 x→行按 y 重排，保证 fullText 输出可读。
    result.sortInReadingOrder();
    result.ok = true;
    return result;
}

} // namespace ocr_qf
