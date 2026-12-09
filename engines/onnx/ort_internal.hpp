// engines/onnx/ort_internal.hpp
// onnx 引擎内部共享头（2026-12-09 拆分 ort_engine.cpp 时引入）。
//
// 背景：ort_engine.cpp 原为单文件 982 行，集中了 det/rec 全管线。为降低单文件
// 复杂度，按职责拆为四个编译单元（见 ort_engine.cpp / ort_lifecycle.cpp /
// ort_pipeline.cpp / ort_refine.cpp），本头承载它们共享的：
//   1. det/rec 超参常量（constexpr，内部链接，各编译单元独立持有副本，无 ODR 问题）；
//   2. ORT 输入/输出张量名；
//   3. CPU EP 独立导出函数的本地类型定义；
//   4. 一组纯几何/字符辅助自由函数（det 归一化、resize、多边形面积/周长、
//      CTC 字符映射、旋转矩形顶点、get_mini_boxes）。
//
// 注意：本头仅供 onnx 引擎内部四个 .cpp 使用，不属于对外接口；对外接口见
// ort_engine.hpp。辅助函数定义在 ort_pipeline.cpp（单一定义），本头只声明。
#pragma once

#include "ort_engine.hpp"
#include "deps/include/onnxruntime_c_api.h"
#include "deps/include/opencv2/core.hpp"
#include "../../config/app_config.hpp"   // kClampTileMin / kClampTileMax（分块块大小上下限单一来源）

#include <string>
#include <vector>
#include <utility>

// CPU EP 是独立导出函数（非 vtable 成员），本地声明。
typedef OrtStatus* (*PfnCpuEP)(OrtSessionOptions*, int);

namespace ocr_qf {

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

// det/rec 两个模型的输入/输出张量名（一致）。
extern const char* const kInputName;
extern const char* const kOutputName;

// ── 引擎内部辅助自由函数（定义在 ort_pipeline.cpp）──

// UTF-8 → 宽字符（ORT CreateSession 需要宽字符路径）。
std::wstring toWide(const std::string& s);

// det 归一化：BGR HWC → RGB CHW，/255 + ImageNet mean/std（向量化，P2-PERF1）。
void detNormalizeCHW(const cv::Mat& bgr, std::vector<float>& chw);

// det resize（paddlex resize_image_type0, limit_type="max", round-to-32）。
OnnxEngine::DetResize detResize(int h, int w);

// 多边形面积（Shoelace）。
double polyArea(const std::vector<double>& x, const std::vector<double>& y);

// 多边形周长。
double polyLength(const std::vector<double>& x, const std::vector<double>& y);

// CTC index → 字符（0=blank 跳过；1..6904=字典；6905=space）。
std::string dictChar(int idx);

// RotatedRect 四个顶点（等价 OpenCV boxPoints / RotatedRect::points）。
// 本 OpenCV 4.5.5（UE 构建）中 cv::boxPoints 触发 _OutputArray::create 断言，
// 故按 RotatedRect::points 公式直接计算，规避该内部调用。
std::vector<cv::Point2f> rotatedRectPoints(const cv::RotatedRect& rr);

// get_mini_boxes：minAreaRect → boxPoints → sort by x → reorder（paddlex）。
std::vector<cv::Point2f> getMiniBoxes(const std::vector<cv::Point>& contour, double& sside);

} // namespace ocr_qf
