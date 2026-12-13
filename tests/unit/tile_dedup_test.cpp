// tests/unit/tile_dedup_test.cpp
// det 分块滑窗纯几何辅助的单元测试：planTiles / polyIoU / dedupByIou。
// 不依赖 ONNX Runtime 与 OpenCV，可独立构建运行。
//
// 注意（本项目编码坑的教训）：期望值一律用显式 ASCII/数字构造，
// 断言标签用英文，避免 MSVC 源文件编码（GBK/UTF-8）差异干扰。
#include "engines/onnx/det_tile.hpp"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace ocr_qf::det_tile;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

// 构造一个轴对齐矩形多边形（四点，顺时针）
static std::vector<std::pair<int, int>> rect(int x, int y, int w, int h) {
    return {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
}

int main() {
    // ── 用例 1：planTiles 覆盖全图（1920x1080, tile=512, overlap=128, stride=384）──
    {
        auto tiles = planTiles(1920, 1080, 512);
        // 列数：x0 = 0,384,768,1152,1536 → 5 列（1536+512=2048>1920 截断）
        // 行数：y0 = 0,384,768 → 3 行（768+512=1280>1080 截断）
        check(tiles.size() == 15, "case1: planTiles grid count 5x3=15");
        bool allInside = true;
        for (auto& t : tiles) {
            if (t.x0 < 0 || t.y0 < 0 || t.x1 > 1920 || t.y1 > 1080) allInside = false;
            if (t.x1 <= t.x0 || t.y1 <= t.y0) allInside = false;
        }
        check(allInside, "case1b: all tiles inside image bounds");
        // 首块与末块位置
        check(tiles.front().x0 == 0 && tiles.front().y0 == 0, "case1c: first tile at origin");
        auto& last = tiles.back();
        check(last.x1 == 1920 && last.y1 == 1080, "case1d: last tile reaches image edge");
        // 重叠验证：相邻块 stride=384 < tile=512 → 必有 128px 重叠
        bool hasOverlap = false;
        for (size_t i = 1; i < tiles.size(); ++i) {
            if (tiles[i].x0 == tiles[i - 1].x0 + 384) hasOverlap = true;
        }
        check(hasOverlap, "case1e: stride 384 implies 128px overlap");
    }

    // ── 用例 2：小图单块 ──
    {
        auto tiles = planTiles(300, 200, 512);
        check(tiles.size() == 1, "case2: small image -> single tile");
        check(tiles[0].x1 == 300 && tiles[0].y1 == 200, "case2b: single tile = whole image");
    }

    // ── 用例 3：非法输入 ──
    {
        check(planTiles(0, 100, 512).empty(), "case3: zero width -> empty");
        check(planTiles(100, 100, 0).empty(), "case3b: zero tile -> empty");
        check(planTiles(-5, 100, 512).empty(), "case3c: negative width -> empty");
    }

    // ── 用例 4：polyIoU 相同矩形 = 1.0 ──
    {
        double iou = polyIoU(rect(0, 0, 100, 50), rect(0, 0, 100, 50));
        check(std::fabs(iou - 1.0) < 1e-9, "case4: identical rects IoU=1.0");
    }

    // ── 用例 5：polyIoU 不相交 = 0 ──
    {
        double iou = polyIoU(rect(0, 0, 100, 50), rect(200, 0, 100, 50));
        check(iou == 0.0, "case5: disjoint rects IoU=0");
    }

    // ── 用例 6：polyIoU 部分重叠（100x50 与右移 50 → 交 50x50=2500，并 7500，IoU=1/3）──
    {
        double iou = polyIoU(rect(0, 0, 100, 50), rect(50, 0, 100, 50));
        check(std::fabs(iou - 1.0 / 3.0) < 1e-6, "case6: half-overlap IoU=1/3");
    }

    // ── 用例 7：退化多边形 ──
    {
        std::vector<std::pair<int, int>> degenerate;  // 空
        check(polyIoU(degenerate, rect(0, 0, 10, 10)) == 0.0, "case7: empty poly IoU=0");
        std::vector<std::pair<int, int>> line = {{0, 0}, {10, 0}};  // 两点，面积 0
        check(polyIoU(line, rect(0, 0, 10, 10)) == 0.0, "case7b: line poly IoU=0");
    }

    // ── 用例 8：dedupByIou 重叠区重复框去重（模拟分块检出两次同一文字）──
    {
        std::vector<Poly> polys;
        // 块 A 检出：score 0.9
        polys.push_back({rect(100, 100, 200, 40), 0.9});
        // 块 B 重叠区检出同一框（坐标略有偏差）：score 0.85
        polys.push_back({rect(102, 101, 200, 40), 0.85});
        // 另一个不相关框
        polys.push_back({rect(500, 300, 150, 30), 0.7});
        auto keep = dedupByIou(polys, 0.5);
        check(keep.size() == 2, "case8: duplicate merged -> 2 kept");
        // 保留的应是高分框（索引 0），而非低分重复（索引 1）
        bool keptHigh = false, keptOther = false;
        for (size_t k : keep) {
            if (k == 0) keptHigh = true;
            if (k == 2) keptOther = true;
        }
        check(keptHigh && keptOther, "case8b: kept higher-score dup + unrelated");
    }

    // ── 用例 9：dedupByIou 相邻不重叠框全部保留 ──
    {
        std::vector<Poly> polys;
        polys.push_back({rect(0, 0, 100, 40), 0.9});
        polys.push_back({rect(120, 0, 100, 40), 0.8});   // 相邻但 IoU=0
        polys.push_back({rect(240, 0, 100, 40), 0.7});
        auto keep = dedupByIou(polys, 0.5);
        check(keep.size() == 3, "case9: adjacent non-overlap all kept");
    }

    // ── 用例 10：dedupByIou 空输入 ──
    {
        std::vector<Poly> empty;
        check(dedupByIou(empty, 0.5).empty(), "case10: empty input -> empty");
    }

    // ── 用例 11：偏移映射语义（模拟 detectOneTile 的坐标加偏移后去重）──
    // 块 A 原点 (0,0) 检出框 [100,100,200,40]；块 B 原点 (384,0) 检出同一文字
    // 在块 B 局部坐标 [100-384+... ] —— 直接模拟：两块各自检出后加偏移，
    // 偏移后的框应高度重合 → 去重后只剩一个。
    {
        std::vector<Poly> polys;
        // 块 A（偏移 0,0）：框在原图 [500,100] 起
        polys.push_back({rect(500, 100, 200, 40), 0.9});
        // 块 B（偏移 384,0）：同一框在块 B 局部 [116,100] → 加偏移后 [500,100]
        polys.push_back({rect(500, 100, 200, 40), 0.8});
        auto keep = dedupByIou(polys, 0.5);
        check(keep.size() == 1, "case11: offset-mapped duplicates dedup to 1");
        check(keep[0] == 0, "case11b: kept the higher-score one");
    }

    std::printf("\n%s (%d failure%s)\n", g_fail == 0 ? "ALL PASS" : "FAILURES",
                g_fail, g_fail == 1 ? "" : "s");
    return g_fail == 0 ? 0 : 1;
}