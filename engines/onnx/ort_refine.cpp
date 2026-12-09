// engines/onnx/ort_refine.cpp
// onnx 引擎二次识别（rec refine）：对低置信度块放大后重识别，取更可信的
// 结果替换。含诊断日志 refineDiagLog（受 core/diag_switch.hpp 全局开关控制）。
//
// 2026-12-09 从 ort_engine.cpp 拆出（R 大文件治理）：与主流程、det/rec 管线、
// 生命周期分离，本文件只负责「二次识别」这一可选增强路径。
// 共享常量与辅助函数见 ort_internal.hpp。
#include "ort_engine.hpp"

#include "ort_internal.hpp"
#include "deps/include/onnxruntime_c_api.h"
#include "deps/include/opencv2/core.hpp"
#include "deps/include/opencv2/imgproc.hpp"
#include "enhance_crop.hpp"
#include "../../core/refine_select.hpp"
#include "../../core/refine_crop.hpp"
#include "../../core/ctc_decode.hpp"
#include "../../core/diag_switch.hpp"   // 诊断日志开关（P2-5）

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>
#include <utility>

namespace ocr_qf {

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

} // namespace ocr_qf
