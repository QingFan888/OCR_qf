// engines/onnx/enhance_crop.hpp
// 低置信块定向增强预处理（rec.enhance，步骤 F），从
// engines/onnx/ort_engine.cpp 的静态函数 enhanceCrop 原样移出
// （2026-12-08 重构）。
//
// 把 BGR crop 转为适合 rec 输入的灰度图，并做对比度增强：
//   1. cvtColor COLOR_BGR2GRAY
//   2. CLAHE（clipLimit=2.0，tileGrid 8×8）：自适应局部直方图均衡，
//      提升局部对比度（光照不均/低对比度文字受益）。
// 注意：rec.onnx 是 3 通道输入，灰度结果用 COLOR_GRAY2BGR 复制回 3 通道，
// 后续 /255 -0.5 /0.5 归一化路径与彩色完全一致，模型无需改动。
// 要求 OpenCV ≥ 4.x（本项目 opencv_world455 已含 cv::CLAHE）。
// 独立单元测试见 app/enhance_crop_test.cpp（仅依赖 OpenCV）。
#pragma once
#include <opencv2/opencv.hpp>

namespace ocr_qf {

// 对 BGR 图像做「灰度化 + CLAHE + 还原 3 通道」增强。
// 输入/输出尺寸与通道数不变（恒为 3 通道 BGR）。
inline cv::Mat enhanceCrop(const cv::Mat& crop) {
    cv::Mat gray;
    cv::cvtColor(crop, gray, cv::COLOR_BGR2GRAY);
    cv::Ptr<cv::CLAHE> clahe = cv::createCLAHE(2.0, cv::Size(8, 8));
    cv::Mat eq;
    clahe->apply(gray, eq);
    cv::Mat out;
    cv::cvtColor(eq, out, cv::COLOR_GRAY2BGR);
    return out;
}

} // namespace ocr_qf