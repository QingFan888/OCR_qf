// core/refine_crop.hpp
// 二次识别（rec refine）的「放大裁剪矩形」几何计算纯逻辑，从
// engines/onnx/ort_engine.cpp 的 refineBlocks 内联循环（616-649 行）抽出
// （2026-12-08 重构）。
//
// 规则（与原循环逐行一致）：
//   1. 取多边形外接矩形；退化（maxx<=minx 或 maxy<=miny）→ 跳过；
//   2. 以矩形中心按 scale 扩展（scale=2 → 宽高各扩为 2 倍）；
//   3. 左上角钳制到 >=0，右下角钳制到 <= 图像边界；
//   4. 放大后宽或高 < 4px → 跳过（返回 false）。
// 只算几何，不做透视裁剪/IO——cropQuad 仍留在引擎内。
// 不依赖 ORT/OpenCV，可独立单元测试（app/refine_crop_test.cpp）。
#pragma once
#include <algorithm>
#include <climits>
#include <utility>
#include <vector>

namespace ocr_qf {

// 计算 refine 放大后的裁剪矩形。
// poly：块多边形（像素坐标，(x,y) 对）；imgW/imgH：原图尺寸；
// scale：放大倍数（refineBlocks 固定 2.0）；
// 输出 x0/y0/w/h：放大裁剪区域（已钳制到图像内）。
// 返回 false 表示该块应跳过（退化或放大后仍太小）。
inline bool refineCropRect(const std::vector<std::pair<int,int>>& poly,
                           int imgW, int imgH, double scale,
                           int& x0, int& y0, int& w, int& h) {
    if (poly.empty()) return false;
    // 外接矩形
    int minx = INT_MAX, miny = INT_MAX, maxx = 0, maxy = 0;
    for (const auto& pt : poly) {
        minx = std::min(minx, pt.first);   maxx = std::max(maxx, pt.first);
        miny = std::min(miny, pt.second);  maxy = std::max(maxy, pt.second);
    }
    if (maxx <= minx || maxy <= miny) return false;
    int bw = maxx - minx, bh = maxy - miny;
    // 放大：中心扩展 scale 倍（scale=2 → 宽高各扩为 2 倍）
    int cx = minx + bw / 2, cy = miny + bh / 2;
    int nw = static_cast<int>(bw * scale);
    int nh = static_cast<int>(bh * scale);
    int x0_ = std::max(0, cx - nw / 2);
    int y0_ = std::max(0, cy - nh / 2);
    int x1 = std::min(imgW, x0_ + nw);
    int y1 = std::min(imgH, y0_ + nh);
    if (x1 - x0_ < 4 || y1 - y0_ < 4) return false;   // 放大后仍太小：跳过
    x0 = x0_; y0 = y0_; w = x1 - x0_; h = y1 - y0_;
    return true;
}

} // namespace ocr_qf