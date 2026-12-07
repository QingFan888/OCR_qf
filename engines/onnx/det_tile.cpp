// engines/onnx/det_tile.cpp
// det 分块滑窗纯几何辅助实现。见 det_tile.hpp 的接口说明。
#include "det_tile.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace ocr_qf {
namespace det_tile {

// 多边形有向面积（绝对值）。点数 <3 视为退化。
static double polyArea(const std::vector<std::pair<int, int>>& p) {
    if (p.size() < 3) return 0.0;
    double s = 0.0;
    for (size_t i = 0; i < p.size(); ++i) {
        auto& a = p[i];
        auto& b = p[(i + 1) % p.size()];
        s += static_cast<double>(a.first) * b.second
           - static_cast<double>(b.first) * a.second;
    }
    return std::fabs(s) * 0.5;
}

// Sutherland-Hodgman：用凸裁剪多边形 clip 裁剪被裁多边形 subj。
// 要求 subj 为凸（DB 检测框经 get_mini_boxes 后为凸四边形，满足）。
static std::vector<std::pair<int, int>> clipPolygon(
        const std::vector<std::pair<int, int>>& subj,
        const std::vector<std::pair<int, int>>& clip) {
    std::vector<std::pair<int, int>> out = subj;
    for (size_t i = 0; i < clip.size() && !out.empty(); ++i) {
        auto& a = clip[i];
        auto& b = clip[(i + 1) % clip.size()];
        // 边 (a→b) 的内侧判定叉积
        auto side = [&](const std::pair<int, int>& p) {
            return (b.first - a.first) * (static_cast<long long>(p.second) - a.second)
                 - (b.second - a.second) * (static_cast<long long>(p.first) - a.first);
        };
        std::vector<std::pair<int, int>> in;
        for (size_t k = 0; k < out.size(); ++k) {
            auto& cur = out[k];
            auto& nxt = out[(k + 1) % out.size()];
            double sc = static_cast<double>(side(cur));
            double sn = static_cast<double>(side(nxt));
            if (sc >= 0) in.push_back(cur);
            if ((sc > 0 && sn < 0) || (sc < 0 && sn > 0)) {
                // 交点：线性插值（用 double 避免整数溢出）
                double t = sc / (sc - sn);
                in.push_back({
                    static_cast<int>(std::lround(cur.first + t * (nxt.first - cur.first))),
                    static_cast<int>(std::lround(cur.second + t * (nxt.second - cur.second)))
                });
            }
        }
        out.swap(in);
    }
    return out;
}

std::vector<TileRect> planTiles(int W, int H, int tile) {
    std::vector<TileRect> tiles;
    if (W <= 0 || H <= 0 || tile <= 0) return tiles;
    int overlap = tile / 4;
    int stride = tile - overlap;
    if (stride <= 0) stride = 1;  // 防御：tile=1 时不至于死循环
    for (int y0 = 0; y0 < H; y0 += stride) {
        for (int x0 = 0; x0 < W; x0 += stride) {
            TileRect t;
            t.x0 = x0;
            t.y0 = y0;
            t.x1 = std::min(x0 + tile, W);
            t.y1 = std::min(y0 + tile, H);
            tiles.push_back(t);
        }
    }
    return tiles;
}

double polyIoU(const std::vector<std::pair<int, int>>& a,
               const std::vector<std::pair<int, int>>& b) {
    double areaA = polyArea(a);
    double areaB = polyArea(b);
    if (areaA <= 0.0 || areaB <= 0.0) return 0.0;
    auto inter = clipPolygon(a, b);
    double interArea = polyArea(inter);
    if (interArea <= 0.0) return 0.0;
    double uni = areaA + areaB - interArea;
    if (uni <= 0.0) return 0.0;
    return interArea / uni;
}

std::vector<size_t> dedupByIou(const std::vector<Poly>& polys, double iouThresh) {
    // 按置信度降序的下标序列
    std::vector<size_t> order(polys.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return polys[a].score > polys[b].score;
    });
    std::vector<size_t> kept;          // 保留框的原索引（按 score 降序）
    for (size_t idx : order) {
        bool drop = false;
        for (size_t k : kept) {
            if (polyIoU(polys[idx].pts, polys[k].pts) > iouThresh) {
                drop = true;
                break;
            }
        }
        if (!drop) kept.push_back(idx);
    }
    return kept;
}

} // namespace det_tile
} // namespace ocr_qf