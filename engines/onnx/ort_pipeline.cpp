// engines/onnx/ort_pipeline.cpp
// onnx 引擎 det/rec 管线实现：ORT 推理辅助（ortError/runSession）、det 后处理
// （DBPostProcess）、分块检测（detectOneTile）、quad crop，以及一组内部辅助
// 自由函数（det 归一化、resize、多边形面积/周长、CTC 字符映射、旋转矩形顶点、
// get_mini_boxes）的单一定义。
//
// 2026-12-09 从 ort_engine.cpp 拆出（R 大文件治理）：与生命周期、二次识别、
// 主流程分离，本文件只负责「检测/裁剪管线」。共享常量与辅助函数声明见
// ort_internal.hpp。
#include "ort_engine.hpp"

#include "ort_internal.hpp"
#include "deps/include/onnxruntime_c_api.h"
#include "deps/include/opencv2/core.hpp"
#include "deps/include/opencv2/imgproc.hpp"
#include "deps/src/pyclipper/clipper.hpp"
#include "char_dict.hpp"
#include "det_tile.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include <utility>

namespace ocr_qf {

// ── 内部辅助自由函数（ort_internal.hpp 声明，此处单一定义）──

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

} // namespace ocr_qf
