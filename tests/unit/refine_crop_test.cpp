// tests/unit/refine_crop_test.cpp
// refine 放大裁剪矩形几何的纯逻辑单元测试：refineCropRect（core/refine_crop.hpp）。
// 不依赖 ONNX Runtime 与 OpenCV，可独立构建运行。
//
// 注意（本项目编码坑的教训）：期望值一律用显式 ASCII/数字构造，
// 断言标签用英文，避免 MSVC 源文件编码（GBK/UTF-8）差异干扰。
#include "core/refine_crop.hpp"
#include <cstdio>
#include <utility>
#include <vector>

using namespace ocr_qf;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

typedef std::vector<std::pair<int,int>> Poly;

int main() {
    // case1: 正中块，scale=2 → 中心扩展，宽高各 2 倍
    {
        Poly p = {{10, 10}, {30, 10}, {30, 30}, {10, 30}};   // 20×20，中心 (20,20)
        int x0, y0, w, h;
        bool ok = refineCropRect(p, 100, 100, 2.0, x0, y0, w, h);
        // nw=40, nh=40 → x0=20-20=0, y0=20-20=0, w=40, h=40
        check(ok && x0 == 0 && y0 == 0 && w == 40 && h == 40,
              "case1: center block scale=2 -> 40x40 at origin");
    }

    // case2: scale=1 → 与原外接矩形一致
    {
        Poly p = {{5, 7}, {25, 7}, {25, 17}, {5, 17}};   // 20×10
        int x0, y0, w, h;
        bool ok = refineCropRect(p, 100, 100, 1.0, x0, y0, w, h);
        check(ok && x0 == 5 && y0 == 7 && w == 20 && h == 10,
              "case2: scale=1 -> original bbox");
    }

    // case3: 贴左上边角块，放大后越界 → 钳制到 (0,0)
    {
        Poly p = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};   // 10×10，中心 (5,5)
        int x0, y0, w, h;
        bool ok = refineCropRect(p, 100, 100, 2.0, x0, y0, w, h);
        // nw=20 → x0=max(0,5-10)=0；y0=0；x1=min(100,20)=20 → w=20
        check(ok && x0 == 0 && y0 == 0 && w == 20 && h == 20,
              "case3: corner block clamped to origin");
    }

    // case4: 贴右/下角块，放大后越界 → 右下角钳制到图像边界
    {
        Poly p = {{90, 90}, {100, 90}, {100, 100}, {90, 100}};  // 10×10，中心 (95,95)
        int x0, y0, w, h;
        bool ok = refineCropRect(p, 100, 100, 2.0, x0, y0, w, h);
        // nw=20 → x0=max(0,95-10)=85；x1=min(100,105)=100 → w=15
        check(ok && x0 == 85 && y0 == 85 && w == 15 && h == 15,
              "case4: bottom-right block clamped to image edge");
    }

    // case5: 退化多边形（所有点相同）→ false
    {
        Poly p = {{5, 5}, {5, 5}, {5, 5}, {5, 5}};
        int x0, y0, w, h;
        check(!refineCropRect(p, 100, 100, 2.0, x0, y0, w, h),
              "case5: degenerate poly -> false");
    }

    // case6: 空多边形 → false
    {
        Poly p;
        int x0, y0, w, h;
        check(!refineCropRect(p, 100, 100, 2.0, x0, y0, w, h),
              "case6: empty poly -> false");
    }

    // case7: 放大后仍太小（<4px）→ false
    {
        Poly p = {{10, 10}, {11, 10}, {11, 11}, {10, 11}};   // 1×1，scale=2 → 2×2 < 4
        int x0, y0, w, h;
        check(!refineCropRect(p, 100, 100, 2.0, x0, y0, w, h),
              "case7: upscaled still <4px -> false");
    }

    // case8: 退化但 scale 足够大（1×1，scale=8 → 8×8 ≥ 4）→ true
    {
        Poly p = {{10, 10}, {11, 10}, {11, 11}, {10, 11}};
        int x0, y0, w, h;
        bool ok = refineCropRect(p, 100, 100, 8.0, x0, y0, w, h);
        check(ok && w == 8 && h == 8, "case8: tiny block with large scale -> 8x8");
    }

    // case9: 图像边界小于放大区域 → 整体钳制
    {
        Poly p = {{0, 0}, {50, 0}, {50, 50}, {0, 50}};   // 50×50，中心 (25,25)
        int x0, y0, w, h;
        bool ok = refineCropRect(p, 30, 30, 2.0, x0, y0, w, h);
        // nw=100 → x0=max(0,25-50)=0；x1=min(30,100)=30 → w=30
        check(ok && x0 == 0 && y0 == 0 && w == 30 && h == 30,
              "case9: image smaller than upscaled region -> full clamp");
    }

    // case10: 非矩形（斜多边形）外接矩形正确
    {
        Poly p = {{10, 20}, {40, 10}, {50, 40}, {20, 50}};
        int x0, y0, w, h;
        bool ok = refineCropRect(p, 100, 100, 1.0, x0, y0, w, h);
        // bbox = x[10,50], y[10,50] → 40×40
        check(ok && x0 == 10 && y0 == 10 && w == 40 && h == 40,
              "case10: skewed poly -> axis-aligned bbox");
    }

    // case11: 两点多边形（线段退化检查：同 y → maxy<=miny → false）
    {
        Poly p = {{10, 10}, {30, 10}};
        int x0, y0, w, h;
        check(!refineCropRect(p, 100, 100, 2.0, x0, y0, w, h),
              "case11: horizontal line poly -> false");
    }

    std::printf("\n%s (%d failures)\n", g_fail == 0 ? "ALL PASS" : "FAILURES", g_fail);
    return g_fail == 0 ? 0 : 1;
}