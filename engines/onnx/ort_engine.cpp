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
//
// 2026-12-09 拆分（R 大文件治理）：原 982 行单文件按职责拆为四个编译单元——
//   · 本文件        ：recognize 主流程 + CTC 解码 + 字符映射 + 张量名定义；
//   · ort_lifecycle.cpp：start/stop/析构（ORT 动态加载与会话生命周期）；
//   · ort_pipeline.cpp ：ORT 推理辅助 + det 后处理 + 分块检测 + crop + 内部辅助函数；
//   · ort_refine.cpp   ：二次识别（rec refine）+ 诊断日志。
// 共享常量与辅助函数声明见 ort_internal.hpp。
#include "ort_engine.hpp"

#include "ort_internal.hpp"
#include "deps/include/onnxruntime_c_api.h"
#include "deps/include/opencv2/core.hpp"
#include "deps/include/opencv2/imgcodecs.hpp"
#include "deps/include/opencv2/imgproc.hpp"
#include "char_dict.hpp"
#include "det_tile.hpp"
#include "../../core/ctc_decode.hpp"
#include "../../core/block_dedup.hpp"
#include "../../config/app_config.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <vector>

namespace ocr_qf {

// det/rec 两个模型的输入/输出张量名（定义在此，ort_internal.hpp 声明）。
const char* const kInputName = "x";
const char* const kOutputName = "fetch_name_0";

// ════════════════════ rec CTC decode ════════════════

OnnxEngine::CtcResult OnnxEngine::ctcDecode(const float* probs, int t) {
    // 解码纯逻辑已移至 core/ctc_decode.hpp（可独立单测）；
    // 字符映射走 ort_internal.hpp 的 dictChar（依赖 kCharDict）。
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
    // 上一次 recognize 的二次识别耗时归零（2026-12-10 L2）：refine 段
    // 结束时写入；本次未启用 refine / 提前失败时保持 0，doWork 读回后
    // 性能卡「详细指标」显示「—」，不会残留上次运行的数值。
    lastRefineMs_ = 0.0;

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
        // 二次识别计时（2026-12-10 L2）：覆盖 refineBlocks 全段（选块 +
        // crop 放大 + rec 批处理 + 替换判断）。doWork 经 lastRefineMs() 读回，
        // 在性能卡「详细指标」里展示「二次识别」耗时，从 ocrMs 中拆出。
        const auto tRef = std::chrono::steady_clock::now();
        refineBlocks(img, polys, result);
        lastRefineMs_ = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tRef).count();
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
