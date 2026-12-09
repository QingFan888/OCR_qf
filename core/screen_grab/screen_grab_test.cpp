// core/screen_grab/screen_grab_test.cpp
// 无头抓屏模块单元测试（docs/decisions-capture-capability.md §4.6）。
//
// 覆盖范围：
//   1. clampRect     —— 纯函数，边界钳制（正常/部分越界/完全在外/零宽高/负屏幕）
//   2. regionToBmp   —— 纯函数，BMP 编码（尺寸头/像素正确性/4 字节行对齐/越界钳制）
//   3. findWindowRect —— 需桌面会话（枚举真实窗口），只断言「不存在的标题返回 false」
//   4. grabFullScreen —— 需桌面会话，只断言 ok + 尺寸，**不断言像素内容**
//   5. grabScreenRegion —— 三种 source 的端到端（full/rect/window）+ Monitor 未实现
//
// 为什么实机用例不断言像素内容（§4.6 的既定约束）：
// GitHub Actions 的 windows-latest runner 是虚拟显卡，BitBlt 抓到的可能是
// 空白桌面。断言内容会在 CI 上假失败。故实机只验「调用成功 + 尺寸正确」，
// 像素正确性由 regionToBmp 的纯函数用例在合成 DIB 上锁死。
//
// 退出码：0 = 全通过，1 = 有失败。断言标签用英文（避免 MSVC 源文件编码干扰）。
#include "core/screen_grab/screen_grab.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace ocr_qf::grab;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

// ── 合成 DIB 构造 ──
// 造一个已知图案的 24 位 DIB，供 regionToBmp 做像素级校验。
// 图案规则：像素 (x,y) 的 R=x%256, G=y%256, B=(x+y)%256。
// 这样任意裁剪区域的期望像素都能独立算出，不依赖抓屏结果。
static std::vector<unsigned char> makeSyntheticDib(int w, int h) {
    std::vector<unsigned char> dib(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            unsigned char* p = dib.data() + (static_cast<size_t>(y) * w + x) * 3;
            p[0] = static_cast<unsigned char>(x % 256);   // R
            p[1] = static_cast<unsigned char>(y % 256);   // G
            p[2] = static_cast<unsigned char>((x + y) % 256);   // B
        }
    }
    return dib;
}

// 从 BMP 字节里读出 32 位字段（小端）。
// BMP 布局：14 字节 BITMAPFILEHEADER + 40 字节 BITMAPINFOHEADER = 54 字节头。
//   offset  2: bfSize        （文件头，4 字节）
//   offset 10: bfOffData     （文件头，4 字节，= 54）
//   offset 14: biSize        （DIB 头首字段，= 40）
//   offset 18: biWidth       （有符号）
//   offset 22: biHeight      （有符号，负 = 自上而下）
//   offset 26: biPlanes
//   offset 28: biBitCount
//   offset 30: biCompression
//   offset 34: biSizeImage
static unsigned int readU32(const std::vector<unsigned char>& b, size_t off) {
    return static_cast<unsigned int>(b[off])
         | (static_cast<unsigned int>(b[off + 1]) << 8)
         | (static_cast<unsigned int>(b[off + 2]) << 16)
         | (static_cast<unsigned int>(b[off + 3]) << 24);
}

// 读 BMP 头里的有符号 32 位字段（biWidth / biHeight）。
static int readI32(const std::vector<unsigned char>& b, size_t off) {
    return static_cast<int>(readU32(b, off));
}

int main() {
    // 禁用 stdout 缓冲：防止重定向到文件时缓冲不 flush 导致误判挂起。
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== screen_grab test ===\n");

    // ════════════════════════════════════════════════════════════
    // 1. clampRect —— 纯函数边界钳制
    // ════════════════════════════════════════════════════════════
    std::printf("\n--- clampRect ---\n");
    {
        int ox, oy, ow, oh;

        // case1: 完全在屏幕内的矩形原样返回
        bool ok = clampRect(100, 50, 200, 100, 1920, 1080, ox, oy, ow, oh);
        check(ok && ox == 100 && oy == 50 && ow == 200 && oh == 100,
              "case1: inside rect returned as-is");

        // case2: 左上角越界（负坐标）→ 钳到 0，宽高相应缩减
        ok = clampRect(-100, -50, 500, 300, 1920, 1080, ox, oy, ow, oh);
        check(ok && ox == 0 && oy == 0 && ow == 400 && oh == 250,
              "case2: negative origin clamped to 0, size shrunk");

        // case3: 右下角越界 → 钳到屏幕边界
        ok = clampRect(1800, 1000, 500, 500, 1920, 1080, ox, oy, ow, oh);
        check(ok && ox == 1800 && oy == 1000 && ow == 120 && oh == 80,
              "case3: right/bottom overflow clamped to screen edge");

        // case4: 四边同时越界
        ok = clampRect(-10, -10, 2000, 2000, 1920, 1080, ox, oy, ow, oh);
        check(ok && ox == 0 && oy == 0 && ow == 1920 && oh == 1080,
              "case4: all-sides overflow clamped to full screen");

        // case5: 完全在屏幕左侧外 → false
        ok = clampRect(-500, 0, 100, 100, 1920, 1080, ox, oy, ow, oh);
        check(!ok, "case5: fully left of screen -> false");

        // case6: 完全在屏幕右侧外 → false
        ok = clampRect(2000, 0, 100, 100, 1920, 1080, ox, oy, ow, oh);
        check(!ok, "case6: fully right of screen -> false");

        // case7: 完全在屏幕下方外 → false
        ok = clampRect(0, 1200, 100, 100, 1920, 1080, ox, oy, ow, oh);
        check(!ok, "case7: fully below screen -> false");

        // case8: 零宽 → false（先拦这一条，避免钳制后返回 true+空区域）
        ok = clampRect(10, 10, 0, 100, 1920, 1080, ox, oy, ow, oh);
        check(!ok, "case8: zero width -> false");

        // case9: 零高 → false
        ok = clampRect(10, 10, 100, 0, 1920, 1080, ox, oy, ow, oh);
        check(!ok, "case9: zero height -> false");

        // case10: 负宽 → false
        ok = clampRect(10, 10, -100, 100, 1920, 1080, ox, oy, ow, oh);
        check(!ok, "case10: negative width -> false");

        // case11: 屏幕尺寸为零（无桌面会话）→ false
        ok = clampRect(0, 0, 100, 100, 0, 0, ox, oy, ow, oh);
        check(!ok, "case11: zero screen size -> false");

        // case12: 单像素矩形（最小合法区域）
        ok = clampRect(5, 5, 1, 1, 1920, 1080, ox, oy, ow, oh);
        check(ok && ox == 5 && oy == 5 && ow == 1 && oh == 1,
              "case12: single pixel rect is valid");

        // case13: 恰好贴屏幕边缘（右边界）
        ok = clampRect(1919, 1079, 1, 1, 1920, 1080, ox, oy, ow, oh);
        check(ok && ox == 1919 && oy == 1079 && ow == 1 && oh == 1,
              "case13: rect exactly at screen corner is valid");

        // case14: 恰好越界一个像素（右下角）
        ok = clampRect(1919, 1079, 2, 2, 1920, 1080, ox, oy, ow, oh);
        check(ok && ox == 1919 && oy == 1079 && ow == 1 && oh == 1,
              "case14: 1px overflow at corner clamped to 1x1");
    }

    // ════════════════════════════════════════════════════════════
    // 2. regionToBmp —— 纯函数 BMP 编码
    // ════════════════════════════════════════════════════════════
    std::printf("\n--- regionToBmp ---\n");
    {
        const int W = 64, H = 48;
        const std::vector<unsigned char> dib = makeSyntheticDib(W, H);

        // case1: 全幅编码 —— BMP 头字段正确性
        std::vector<unsigned char> bmp = regionToBmp(dib.data(), W, H, 0, 0, W, H);
        check(!bmp.empty(), "case1a: full-frame encode non-empty");
        check(bmp.size() >= 54 && bmp[0] == 'B' && bmp[1] == 'M',
              "case1b: BMP magic 'BM' present");
        check(readU32(bmp, 2) == bmp.size(),
              "case1c: bfSize equals actual byte count");
        check(readU32(bmp, 10) == 54,
              "case1d: bfOffData == 54 (14 fileheader + 40 DIB header)");
        check(readU32(bmp, 14) == 40,
              "case1e: biSize == 40 (BITMAPINFOHEADER)");
        check(readI32(bmp, 18) == W,
              "case1f: biWidth matches requested width");
        check(readI32(bmp, 22) == -H,
              "case1g: biHeight is negative (top-down pixel order)");
        check(readU32(bmp, 28) == 24,
              "case1h: biBitCount == 24");
        check(readU32(bmp, 30) == 0,
              "case1i: biCompression == BI_RGB(0)");

        // case2: 行 4 字节对齐 —— W=64 时 rowBytes=192（已对齐），
        //        用 W=5 构造非对齐场景（rowBytes=15 → paddedRow=16）
        {
            const std::vector<unsigned char> dib5 = makeSyntheticDib(5, 4);
            std::vector<unsigned char> b5 = regionToBmp(dib5.data(), 5, 4, 0, 0, 5, 4);
            const unsigned int padded = 16;   // (5*3 + 3) & ~3
            check(b5.size() == 54u + padded * 4,
                  "case2a: row padding applied (5px wide -> 16 bytes/row)");
            check(readU32(b5, 34) == padded * 4,
                  "case2b: biSizeImage accounts for padding");
        }

        // case3: 像素正确性 —— 裁剪区域 (10,20) 起 8x6
        {
            const int cx = 10, cy = 20, cw = 8, ch = 6;
            std::vector<unsigned char> b = regionToBmp(dib.data(), W, H, cx, cy, cw, ch);
            check(!b.empty(), "case3a: cropped encode non-empty");
            if (!b.empty()) {
                const unsigned int off = readU32(b, 10);   // 像素区起点
                const unsigned int padded = ((cw * 3 + 3) & ~3u);   // 24 -> 24（已对齐）
                bool pixOk = true;
                for (int y = 0; y < ch && pixOk; ++y) {
                    for (int x = 0; x < cw && pixOk; ++x) {
                        const unsigned char* p = b.data() + off
                            + static_cast<size_t>(y) * padded + static_cast<size_t>(x) * 3;
                        const int sx = cx + x, sy = cy + y;
                        // 合成图案：R=x%256, G=y%256, B=(x+y)%256
                        if (p[0] != static_cast<unsigned char>(sx % 256) ||
                            p[1] != static_cast<unsigned char>(sy % 256) ||
                            p[2] != static_cast<unsigned char>((sx + sy) % 256)) {
                            pixOk = false;
                        }
                    }
                }
                check(pixOk, "case3c: cropped pixels match synthetic pattern");
                check(readI32(b, 18) == cw && readI32(b, 22) == -ch,
                      "case3d: header dims match crop size");
            }
        }

        // case4: 越界裁剪 —— 请求区域部分超出 DIB，应自动钳制
        {
            std::vector<unsigned char> b = regionToBmp(dib.data(), W, H, 60, 44, 100, 100);
            check(!b.empty(), "case4a: overflow crop clamped, non-empty");
            check(readI32(b, 18) == 4 && readI32(b, 22) == -4,
                  "case4b: overflow crop clamped to 4x4 (64-60, 48-44)");
        }

        // case5: 完全越界 → 空 vector
        check(regionToBmp(dib.data(), W, H, 100, 100, 10, 10).empty(),
              "case5a: fully-outside crop -> empty");
        check(regionToBmp(dib.data(), W, H, -100, -100, 10, 10).empty(),
              "case5b: fully-negative crop -> empty");

        // case6: 零宽高 → 空 vector
        check(regionToBmp(dib.data(), W, H, 0, 0, 0, 10).empty(),
              "case6a: zero width -> empty");
        check(regionToBmp(dib.data(), W, H, 0, 0, 10, 0).empty(),
              "case6b: zero height -> empty");

        // case7: 空指针 / 非法 DIB 尺寸 → 空 vector（不崩溃）
        check(regionToBmp(nullptr, W, H, 0, 0, 10, 10).empty(),
              "case7a: null dib -> empty");
        check(regionToBmp(dib.data(), 0, H, 0, 0, 10, 10).empty(),
              "case7b: zero dib width -> empty");
        check(regionToBmp(dib.data(), W, 0, 0, 0, 10, 10).empty(),
              "case7c: zero dib height -> empty");

        // case8: 单像素裁剪
        {
            std::vector<unsigned char> b = regionToBmp(dib.data(), W, H, 33, 17, 1, 1);
            check(!b.empty(), "case8a: single pixel crop non-empty");
            if (!b.empty()) {
                const unsigned int off = readU32(b, 10);
                // 单像素行对齐：1*3=3 → padded=4
                check(b[off + 0] == 33 && b[off + 1] == 17 && b[off + 2] == (33 + 17) % 256,
                      "case8b: single pixel value correct");
                check(b.size() == 54u + 4,
                      "case8c: single pixel BMP is 54+4 bytes (padded row)");
            }
        }
    }

    // ════════════════════════════════════════════════════════════
    // 3. findWindowRect —— 需桌面会话
    // ════════════════════════════════════════════════════════════
    std::printf("\n--- findWindowRect ---\n");
    {
        int x, y, w, h;
        // case1: 明显不存在的标题 → false
        check(!findWindowRect("ZZZ_NoSuchWindow_9f3a2b1c_ZZZ", x, y, w, h),
              "case1a: nonexistent title -> false");

        // case2: 空标题 → false（不做「匹配所有」的歧义解释）
        check(!findWindowRect("", x, y, w, h),
              "case2a: empty title -> false");

        // case3: 本测试进程自己创建的窗口不应被匹配到（selfPid 跳过）。
        //        造一个带独特标题的窗口，验证 findWindowRect 找不到它。
        // 注意：本目标未定义 UNICODE，故显式用 W 后缀 API（CreateWindowExW /
        // RegisterClassExW / DestroyWindow），不依赖宏映射。
        {
            const wchar_t* kUnique = L"OCRQF_GRAB_TEST_UNIQUE_WINDOW_77";
            WNDCLASSEXW wc = {};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = DefWindowProcW;
            wc.lpszClassName = L"OCRQFGrabTestCls";
            RegisterClassExW(&wc);
            HWND tmp = CreateWindowExW(0, L"OCRQFGrabTestCls", kUnique, WS_POPUP,
                                       0, 0, 100, 100, nullptr, nullptr,
                                       GetModuleHandle(nullptr), nullptr);
            if (tmp) {
                ShowWindow(tmp, SW_SHOWNORMAL);
                // 注意：本窗口是可见的，但属于自身进程 → pickProc 应跳过
                check(!findWindowRect("OCRQF_GRAB_TEST_UNIQUE", x, y, w, h),
                      "case3a: own-process window skipped");
                DestroyWindow(tmp);
            } else {
                std::printf("[SKIP] case3: could not create test window\n");
            }
        }
    }

    // ════════════════════════════════════════════════════════════
    // 4. grabFullScreen —— 需桌面会话
    // ════════════════════════════════════════════════════════════
    std::printf("\n--- grabFullScreen ---\n");
    {
        std::vector<unsigned char> dib;
        int w = 0, h = 0;
        const bool ok = grabFullScreen(dib, w, h);
        const int sw = GetSystemMetrics(SM_CXSCREEN);
        const int sh = GetSystemMetrics(SM_CYSCREEN);
        std::printf("  screen=%dx%d grab ok=%d dib=%zu bytes\n", sw, sh, ok ? 1 : 0, dib.size());

        if (ok) {
            check(w == sw && h == sh, "case4a: dims match screen metrics");
            check(dib.size() == static_cast<size_t>(w) * h * 3,
                  "case4b: dib size == w*h*3 (24-bit)");
        } else {
            // 无桌面会话（纯 CI 容器）时抓屏可能失败——这是环境限制，不算测试失败。
            // 打印 SKIP 但不计 fail，避免 CI 上假失败。
            std::printf("[SKIP] case4: grab failed (no desktop session?)\n");
        }

        // case5: 重复调用结果一致（无状态泄漏）
        std::vector<unsigned char> dib2;
        int w2 = 0, h2 = 0;
        if (grabFullScreen(dib2, w2, h2)) {
            check(w2 == w && h2 == h && dib2.size() == dib.size(),
                  "case5: repeated call yields same dims/size (stateless)");
        }
    }

    // ════════════════════════════════════════════════════════════
    // 5. grabScreenRegion —— 端到端（三种 source + Monitor 未实现）
    // ════════════════════════════════════════════════════════════
    std::printf("\n--- grabScreenRegion ---\n");
    {
        const int sw = GetSystemMetrics(SM_CXSCREEN);
        const int sh = GetSystemMetrics(SM_CYSCREEN);

        // case1: Source::Full
        {
            Request r; r.source = Source::Full;
            Shot s = grabScreenRegion(r);
            if (s.ok) {
                check(s.width == sw && s.height == sh,
                      "case1a: full shot dims == screen");
                check(!s.bmp.empty() && s.bmp[0] == 'B' && s.bmp[1] == 'M',
                      "case1b: full shot is valid BMP");
                check(s.error_code == err::kOk,
                      "case1c: full shot error_code == kOk");
            } else {
                std::printf("[SKIP] case1: grab failed (error=%s)\n", s.error.c_str());
            }
        }

        // case2: Source::Rect（屏幕内合法区域）
        {
            Request r; r.source = Source::Rect;
            r.x = 10; r.y = 10; r.w = 200; r.h = 150;
            Shot s = grabScreenRegion(r);
            if (s.ok) {
                check(s.width == 200 && s.height == 150,
                      "case2a: rect shot dims match request");
                check(readI32(s.bmp, 18) == 200 && readI32(s.bmp, 22) == -150,
                      "case2b: rect shot BMP header dims correct");
            } else {
                std::printf("[SKIP] case2: grab failed (error=%s)\n", s.error.c_str());
            }
        }

        // case3: Source::Rect 越界 → 自动钳制
        {
            Request r; r.source = Source::Rect;
            r.x = sw - 50; r.y = sh - 50; r.w = 500; r.h = 500;
            Shot s = grabScreenRegion(r);
            if (s.ok) {
                check(s.width == 50 && s.height == 50,
                      "case3a: overflow rect clamped to 50x50");
            } else {
                std::printf("[SKIP] case3: grab failed (error=%s)\n", s.error.c_str());
            }
        }

        // case4: Source::Rect 完全越界 → err::kBadRect
        {
            Request r; r.source = Source::Rect;
            r.x = sw + 100; r.y = 0; r.w = 100; r.h = 100;
            Shot s = grabScreenRegion(r);
            check(!s.ok && s.error_code == err::kBadRect,
                  "case4a: fully-outside rect -> kBadRect");
        }

        // case5: Source::Rect 零宽 → err::kBadRect
        {
            Request r; r.source = Source::Rect;
            r.x = 0; r.y = 0; r.w = 0; r.h = 100;
            Shot s = grabScreenRegion(r);
            check(!s.ok && s.error_code == err::kBadRect,
                  "case5a: zero-width rect -> kBadRect");
        }

        // case6: Source::Window 标题不存在 → err::kTargetNotFound
        {
            Request r; r.source = Source::Window;
            r.windowTitle = "ZZZ_NoSuchWindow_9f3a2b1c_ZZZ";
            Shot s = grabScreenRegion(r);
            check(!s.ok && s.error_code == err::kTargetNotFound,
                  "case6a: nonexistent window -> kTargetNotFound");
        }

        // case7: Source::Window 标题为空 → err::kTargetNotFound
        {
            Request r; r.source = Source::Window;
            r.windowTitle = "";
            Shot s = grabScreenRegion(r);
            check(!s.ok && s.error_code == err::kTargetNotFound,
                  "case7a: empty window title -> kTargetNotFound");
        }

        // case8: Source::Monitor 未实现 → err::kTargetNotFound（不静默回落主屏）
        {
            Request r; r.source = Source::Monitor;
            r.monitorIndex = 0;
            Shot s = grabScreenRegion(r);
            check(!s.ok && s.error_code == err::kTargetNotFound,
                  "case8a: monitor source -> kTargetNotFound (not implemented)");
        }

        // case9: 连续调用 20 次（验证无状态累积 / GDI 不泄漏）
        {
            int okCount = 0;
            for (int i = 0; i < 20; ++i) {
                Request r; r.source = Source::Rect;
                r.x = i * 3; r.y = i * 2; r.w = 64; r.h = 64;
                if (grabScreenRegion(r).ok) ++okCount;
            }
            check(okCount == 20, "case9a: 20 repeated calls all succeed (no state leak)");
        }
    }

    std::printf("\n=== %d failure(s) ===\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}