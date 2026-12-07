// engines/onnx/det_tile.hpp
// det 分块滑窗的纯几何辅助：分块规划、多边形 IoU、跨块去重。
// 与 ONNX Runtime 无耦合，可独立单元测试。
#pragma once
#include <utility>
#include <vector>

namespace ocr_qf {
namespace det_tile {

// 一个分块在原图上的位置（像素）
struct TileRect { int x0; int y0; int x1; int y1; };

// 一个检测框（四点四边形）及其分块置信度
struct Poly {
    std::vector<std::pair<int, int>> pts;  // 4 点
    double score = 0.0;
};

// 按 tile 边长规划带重叠的分块网格。
// overlap = tile/4，保证跨块边界的文字至少被一个块完整覆盖。
// 返回块列表（行优先，从左到右、从上到下）。
std::vector<TileRect> planTiles(int W, int H, int tile);

// 两个多边形（点数可不同）的 IoU（交面积 / 并面积，Sutherland-Hodgman）。
// 退化多边形（交为空）返回 0。
double polyIoU(const std::vector<std::pair<int, int>>& a,
               const std::vector<std::pair<int, int>>& b);

// 跨块去重（非极大值抑制的贪心版本）：
// 按 score 降序遍历，保留与已保留框 IoU 都不超过 iouThresh 的框。
// 返回保留框在原坐标系下的索引（输入顺序即返回顺序的排序依据，
// 返回值按"原索引"给出，便于调用方还原偏移前的语义）。
std::vector<size_t> dedupByIou(const std::vector<Poly>& polys, double iouThresh);

} // namespace det_tile
} // namespace ocr_qf