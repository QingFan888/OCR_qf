#include "screen_capture.hpp"

#include <windows.h>
#include <windowsx.h>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <string>
#include "diag_log.hpp"

namespace ocr_qf {

namespace {
// 调试开关：由 capture_test 通过环境变量 OCRQF_DBG=1 打开（终端输出）。
// P2-1：getenv 在 MSVC 下触发 C4996，改用 _dupenv_s。
bool envFlag(const char* name) {
    char* buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, name) != 0 || !buf) return false;
    bool has = (buf[0] != '\0');
    free(buf);
    return has;
}
bool dbg() { static bool b = envFlag("OCRQF_DBG"); return b; }
void dlog(const std::string& m) {
    diag::log(m);                       // 始终写文件（定位用）
    if (dbg()) { fprintf(stderr, "[dbg] %s\n", m.c_str()); fflush(stderr); }  // 终端仅调试时
}

// HWND 的调试用字符串形式（2026-12-08）。
// 旧写法 std::to_string((int)hwnd) 在 x64 下触发 C4311/C4302：HWND 是 64 位
// 指针宽度的句柄，强转 int 会截断高位——日志里看着像个数字，实际丢信息，
// 跨进程/跨会话比对句柄时会对不上。改用 uintptr_t 经 %llx 输出完整值。
// 仅用于日志打印，绝不参与句柄运算或回传。
std::string hwndStr(HWND h) {
    char buf[32];
    snprintf(buf, sizeof(buf), "0x%llx",
             static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
    return buf;
}

// ── 一次截图会话的共享状态 ──
std::vector<unsigned char> g_screenBmp;  // 24 位 DIB 裸像素（自上而下），供裁剪与暗化
int g_screenW = 0;
int g_screenH = 0;

RECT g_selRect = {};
bool g_selValid = false;

// 交互阶段：0 = 按下未移动（等待判定单击/拖拽），1 = 拖拽框选中。
int g_phase = 0;
POINT g_dragStart = {0, 0};

// 关键防串扰：覆盖窗刚出现时，「触发本截图的那次按钮点击」的鼠标事件可能仍被
// 路由到覆盖窗（鼠标正压在它上）。若不拦截，会立即置 g_dragStart 并在微小移动时
// 误画选框（用户报告：点按钮后自动在鼠标处拉框）。
//
// 覆盖窗出现后，按钮那次物理点击可能表现为三种残留形态：
//   (a) 残留按下（down）
//   (b) 残留按下+释放（down+up）
//   (c) 无残留（点击已在覆盖窗出现前完成）
// 统一用两道防护：
//   1) 时间门：覆盖窗显示后的前 kLeakGateMs 内到达的 WM_LBUTTONDOWN 一律忽略
//      （这些必然来自触发点击；用户不可能在几百毫秒内开始真正框选）。
//   2) 孤儿释放：WM_LBUTTONUP 若没有对应的「被接受的按下」，视为残留释放，忽略，
//      且不结束选择（避免被残留 up 误当作「单击取窗口」而提前结束）。
bool g_pressActive = false;   // 是否有「被接受的」按下正在进行
DWORD g_ovShownTick = 0;       // 覆盖窗 ShowWindow 时刻，用于时间门
constexpr unsigned int kLeakGateMs = 300;

// 结束标志：用户完成选择（单击/拖拽/右键/Esc）后置位，让消息循环退出。
bool g_overlayDone = false;

// 取消标志：用户主动取消（Esc/右键）时置位，与「正常完成选择」区分开。
// captureScreenRegion 据此硬性短路——取消时绝不返回选区、绝不触发后续识别，
// 即使存在残留的鼠标/键盘事件或脏状态也不会误识别。
bool g_cancelled = false;

// 覆盖窗口与它的透明位图资源。
HWND g_overlay = nullptr;
HDC g_ovDC = nullptr;
HBITMAP g_ovBmp = nullptr;
unsigned int* g_ovBuf = nullptr;   // 32 位 ARGB 像素缓冲
int g_ovW = 0;
int g_ovH = 0;

// 暗化系数（0..255）。越小越暗，选区外区域按此系数压暗（Snipaste/Greenshot 的“变暗”效果）。
// 150 ≈ 0.59 亮度：保持「选区外变暗、选区明亮」的对比，同时屏幕整体不至于过暗，
// 取景时能看清周围内容（原值 100 ≈ 0.39 偏暗，用户反馈遮罩过深）。
constexpr int kDim = 150;

// ── 十字准星（解决「暗遮罩盖住系统光标」问题）──
// 背景：grabScreen 用 BitBlt 抓屏，系统光标不会被抓进截图；覆盖窗铺满全屏暗化后，
// 十字光标落在暗区上对比度低、显得发暗，影响用户判断。
// 方案：在覆盖层上自绘高对比十字准星（白底 + 黑描边 + 中心圆环），实时跟随鼠标；
// 并在准星中心留 4px 透明间隙，让系统十字光标完整露出。准星始终清晰，不依赖系统光标。
POINT g_cursor = {0, 0};        // 最近一次 WM_MOUSEMOVE 的鼠标位置（覆盖层坐标 == 屏幕坐标）
bool  g_cursorValid = false;    // 是否已有有效鼠标位置（避免首帧在原点画准星）
constexpr int kCrossHalf   = 24;   // 准星半长（横线/竖线各延伸 24px）
constexpr int kCrossThick  = 3;    // 准星线宽
constexpr int kCrossGap    = 4;    // 中心透明间隙半宽（让系统光标露出）
constexpr int kCrossRingR  = 7;    // 中心圆环半径

// 把屏幕区域（24 位 DIB 像素）编码成 BMP 文件字节。
std::vector<unsigned char> regionToBmp(int x, int y, int w, int h) {
    std::vector<unsigned char> bmp;
    if (w <= 0 || h <= 0) return bmp;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + w > g_screenW) w = g_screenW - x;
    if (y + h > g_screenH) h = g_screenH - y;
    if (w <= 0 || h <= 0) return bmp;

    const int rowBytes = w * 3;
    const int paddedRow = (rowBytes + 3) & ~3;
    std::vector<unsigned char> rows((size_t)paddedRow * h);
    for (int row = 0; row < h; ++row) {
        const unsigned char* src = g_screenBmp.data() + (size_t)(y + row) * g_screenW * 3 + (size_t)x * 3;
        std::memcpy(rows.data() + (size_t)row * paddedRow, src, rowBytes);
    }

    const unsigned int fileSize = 14 + 40 + paddedRow * h;
    bmp.reserve(fileSize);
    bmp.push_back('B'); bmp.push_back('M');
    bmp.push_back(fileSize & 0xFF); bmp.push_back((fileSize >> 8) & 0xFF);
    bmp.push_back((fileSize >> 16) & 0xFF); bmp.push_back((fileSize >> 24) & 0xFF);
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);
    // dataOffset = 14(文件头) + 40(DIB头) = 54，指向像素数据起点。
    bmp.push_back(54); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);

    // BITMAPINFOHEADER（40 字节）：biSize=40 必须在首字段，否则解码器偏移错位。
    bmp.push_back(40); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);   // biSize
    bmp.push_back(w & 0xFF); bmp.push_back((w >> 8) & 0xFF); bmp.push_back((w >> 16) & 0xFF); bmp.push_back((w >> 24) & 0xFF);  // biWidth
    // biHeight 写负数：像素数据自上而下（grabScreen 用 biHeight=-h），正数会被解码成上下翻转。
    const int negH = -h;
    bmp.push_back(negH & 0xFF); bmp.push_back((negH >> 8) & 0xFF); bmp.push_back((negH >> 16) & 0xFF); bmp.push_back((negH >> 24) & 0xFF);  // biHeight
    bmp.push_back(1); bmp.push_back(0);                                          // biPlanes
    bmp.push_back(24); bmp.push_back(0);                                          // biBitCount
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);      // biCompression (BI_RGB)
    bmp.push_back((paddedRow * h) & 0xFF); bmp.push_back(((paddedRow * h) >> 8) & 0xFF);
    bmp.push_back(((paddedRow * h) >> 16) & 0xFF); bmp.push_back(((paddedRow * h) >> 24) & 0xFF);  // biSizeImage
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);      // biXPelsPerMeter
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);      // biYPelsPerMeter
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);      // biClrUsed
    bmp.push_back(0); bmp.push_back(0); bmp.push_back(0); bmp.push_back(0);      // biClrImportant
    bmp.insert(bmp.end(), rows.begin(), rows.end());
    return bmp;
}

// 抓取整个屏幕为 24 位 DIB 裸像素（自上而下）。
bool grabScreen(int& w, int& h) {
    HDC screen = GetDC(nullptr);
    if (!screen) return false;

    w = GetSystemMetrics(SM_CXSCREEN);
    h = GetSystemMetrics(SM_CYSCREEN);
    g_screenW = w;   // 记录真实屏幕尺寸，供 regionToBmp 裁剪时做边界钳制。
    g_screenH = h;

    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    if (!bmp) { ReleaseDC(nullptr, screen); return false; }
    HDC mem = CreateCompatibleDC(screen);
    if (!mem) { DeleteObject(bmp); ReleaseDC(nullptr, screen); return false; }
    HBITMAP old = (HBITMAP)SelectObject(mem, bmp);

    BOOL ok = BitBlt(mem, 0, 0, w, h, screen, 0, 0, SRCCOPY);

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // 负高度 = 自上而下
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    std::vector<unsigned char> buf((size_t)w * h * 3);
    int got = GetDIBits(mem, bmp, 0, h, buf.data(), &bi, 0);

    SelectObject(mem, old);
    DeleteDC(mem);
    DeleteObject(bmp);
    ReleaseDC(nullptr, screen);

    if (!ok || got == 0) return false;
    g_screenBmp = std::move(buf);
    return true;
}

// 单击：取该点下最顶层窗口/元素的边界矩形；桌面则取点周围小块。
bool pickWindowRect(POINT pt, RECT& out) {
    HWND hwnd = WindowFromPoint(pt);
    if (hwnd && hwnd != GetDesktopWindow()) {
        RECT r;
        if (GetWindowRect(hwnd, &r)) {
            int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
            int l = std::max((int)r.left, 0), t = std::max((int)r.top, 0);
            int rr = std::min((int)r.right, w), b = std::min((int)r.bottom, h);
            if (rr > l && b > t) { out = {l, t, rr, b}; return true; }
        }
    }
    // 桌面 / 无窗口：取点击点周围 40×40 小块（居中）。
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    int l = pt.x - 20, t = pt.y - 20, rr = pt.x + 20, b = pt.y + 20;
    if (l < 0) l = 0; if (t < 0) t = 0;
    if (rr > w) rr = w; if (b > h) b = h;
    out = {l, t, rr, b};
    return true;
}

// 把当前 32 位 ARGB 缓冲推给覆盖窗口。
// 关键：覆盖窗是普通不透明置顶窗（非 WS_EX_LAYERED），用 BitBlt 把暗化位图画到窗口 DC。
// 原因：WS_EX_LAYERED 分层窗的鼠标命中测试不可靠——即使 topmost+foreground，
// WindowFromPoint/真实物理点击仍被路由到其后方窗口，导致「点击无效果、无后续」。
// Greenshot/Snipaste 用的就是普通不透明置顶窗 + GDI 绘制，命中测试稳定。
void pushOverlay() {
    if (!g_overlay || !g_ovBuf) return;
    HDC winDC = GetWindowDC(g_overlay);
    BitBlt(winDC, 0, 0, g_ovW, g_ovH, g_ovDC, 0, 0, SRCCOPY);
    ReleaseDC(g_overlay, winDC);
}

// 前向声明：drawOverlay 内部要调用 drawCrosshairAt（定义在其后）。
void drawCrosshairAt(int cx, int cy);

// 重绘覆盖层：整屏铺暗化背景 → 选区内还原原图（bright punch-through）→ 描边 → 十字准星。
// 覆盖层位于 (0,0) 且全屏，故覆盖层像素坐标 == 屏幕坐标。
void drawOverlay(int x1, int y1, int x2, int y2) {
    if (!g_ovBuf) return;

    // 1) 整屏铺暗化背景（选区外变暗）。
    // 注意：32 位 BI_RGB DIB 的 DWORD 布局为 [7:0]=B, [15:8]=G, [23:16]=R。
    // 24 位源像素内存序为 B,G,R（px[0]=B, px[1]=G, px[2]=R）。
    // 暗化只是对每个通道乘以 kDim/255（等比降低亮度），不改变色彩比例。
    for (int y = 0; y < g_ovH; ++y) {
        for (int x = 0; x < g_ovW; ++x) {
            const unsigned char* px = g_screenBmp.data() + (size_t)(y * g_ovW + x) * 3;
            unsigned int r = (unsigned int)(px[2] * kDim / 255);  // R
            unsigned int g = (unsigned int)(px[1] * kDim / 255);  // G
            unsigned int b = (unsigned int)(px[0] * kDim / 255);  // B
            g_ovBuf[(size_t)y * g_ovW + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }

    // 2) 选区内还原原图（bright punch-through，所见即所得）。
    // 同样按 B,G,R 通道正确填入 DWORD 的 [7:0]/[15:8]/[23:16]。
    for (int y = y1; y < y2; ++y) {
        if (y < 0 || y >= g_ovH) continue;
        for (int x = x1; x < x2; ++x) {
            if (x < 0 || x >= g_ovW) continue;
            const unsigned char* px = g_screenBmp.data() + (size_t)(y * g_ovW + x) * 3;
            g_ovBuf[(size_t)y * g_ovW + x] = 0xFF000000u | (px[2] << 16) | (px[1] << 8) | px[0];
        }
    }

    // 3) 描边（2px，亮蓝）。
    const unsigned int border = 0xFF0000FF;
    auto line = [&](int ax, int ay, int bx, int by) {
        for (int d = 0; d <= std::abs(bx - ax); ++d) {
            int px = ax + (bx > ax ? d : -d);
            int py = ay;
            if (px >= 0 && px < g_ovW && py >= 0 && py < g_ovH) {
                g_ovBuf[(size_t)py * g_ovW + px] = border;
                g_ovBuf[(size_t)std::min(py + 1, g_ovH - 1) * g_ovW + px] = border;
            }
        }
        for (int d = 0; d <= std::abs(by - ay); ++d) {
            int px = ax;
            int py = ay + (by > ay ? d : -d);
            if (px >= 0 && px < g_ovW && py >= 0 && py < g_ovH) {
                g_ovBuf[(size_t)py * g_ovW + px] = border;
                g_ovBuf[(size_t)py * g_ovW + std::min(px + 1, g_ovW - 1)] = border;
            }
        }
    };
    line(x1, y1, x2, y1);
    line(x1, y1, x1, y2);
    line(x2, y1, x2, y2);
    line(x1, y2, x2, y2);

    // 4) 自绘十字准星（高对比，解决暗遮罩盖住系统光标的问题）。
    // 仅在已有有效鼠标位置时绘制（避免首帧在 (0,0) 画准星）。
    if (g_cursorValid) drawCrosshairAt(g_cursor.x, g_cursor.y);

    pushOverlay();
}

// 在 g_ovBuf 上以 (cx,cy) 为中心绘制十字准星：
//   · 白色实心线 + 1px 黑描边（暗/亮背景上都清晰）；
//   · 横竖线在中心留 kCrossGap 透明间隙，让系统十字光标完整露出；
//   · 中心画一个白色圆环（黑描边）作为精确聚焦点。
// 直接写 g_ovBuf（32 位 ARGB，0xAARRGGBB），由调用方负责 pushOverlay。
void drawCrosshairAt(int cx, int cy) {
    if (!g_ovBuf) return;
    const unsigned int WHITE = 0xFFFFFFFFu;
    const unsigned int BLACK = 0xFF000000u;
    const int half = kCrossHalf;

    // 在 [x0,x1) × [y0,y1) 矩形内填色（边界钳制到画布）。
    auto fillRect = [&](int x0, int y0, int x1, int y1, unsigned int color) {
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
        if (x1 > g_ovW) x1 = g_ovW; if (y1 > g_ovH) y1 = g_ovH;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                g_ovBuf[(size_t)y * g_ovW + x] = color;
    };
    // 单像素写色（边界钳制）。
    auto setPx = [&](int x, int y, unsigned int color) {
        if (x < 0 || x >= g_ovW || y < 0 || y >= g_ovH) return;
        g_ovBuf[(size_t)y * g_ovW + x] = color;
    };

    // ── 横线（左段 + 右段，中心留间隙）──
    // 白线主体：y ∈ [cy-1, cy+1]（厚 3），x 从 cx-half 到 cx-gap / cx+gap 到 cx+half。
    fillRect(cx - half, cy - 1, cx - kCrossGap, cy + 2, WHITE);   // 左段白线
    fillRect(cx + kCrossGap, cy - 1, cx + half + 1, cy + 2, WHITE); // 右段白线
    // 黑描边：白线上下各 1px。
    fillRect(cx - half - 1, cy - 2, cx - kCrossGap, cy - 1, BLACK);
    fillRect(cx - half - 1, cy + 2, cx - kCrossGap, cy + 3, BLACK);
    fillRect(cx + kCrossGap, cy - 2, cx + half + 2, cy - 1, BLACK);
    fillRect(cx + kCrossGap, cy + 2, cx + half + 2, cy + 3, BLACK);
    // 黑描边：白线左右端头各 1px。
    fillRect(cx - half - 1, cy - 2, cx - half, cy + 3, BLACK);
    fillRect(cx + half + 1, cy - 2, cx + half + 2, cy + 3, BLACK);

    // ── 竖线（上段 + 下段，中心留间隙）──
    fillRect(cx - 1, cy - half, cx + 2, cy - kCrossGap, WHITE);   // 上段白线
    fillRect(cx - 1, cy + kCrossGap, cx + 2, cy + half + 1, WHITE); // 下段白线
    fillRect(cx - 2, cy - half - 1, cx - 1, cy - kCrossGap, BLACK);
    fillRect(cx + 2, cy - half - 1, cx + 3, cy - kCrossGap, BLACK);
    fillRect(cx - 2, cy + kCrossGap, cx - 1, cy + half + 2, BLACK);
    fillRect(cx + 2, cy + kCrossGap, cx + 3, cy + half + 2, BLACK);
    fillRect(cx - 2, cy - half - 1, cx + 3, cy - half, BLACK);
    fillRect(cx - 2, cy + half + 1, cx + 3, cy + half + 2, BLACK);

    // ── 中心圆环（白环 + 黑描边，半径 kCrossRingR）──
    // 中点圆算法画外圆（黑）与内圆（白），环宽 2px；中心留空让系统光标露出。
    const int R = kCrossRingR;
    int rx = R, ry = 0, err = 1 - R;
    auto ringPixel = [&](int dx, int dy, unsigned int color) {
        setPx(cx + dx, cy + dy, color); setPx(cx - dx, cy + dy, color);
        setPx(cx + dx, cy - dy, color); setPx(cx - dx, cy - dy, color);
    };
    while (rx >= ry) {
        // 外圈黑、内一圈白（形成黑描边 + 白环）。
        ringPixel(rx, ry, BLACK); ringPixel(rx - 1, ry, WHITE);
        ringPixel(ry, rx, BLACK); ringPixel(ry, rx - 1, WHITE);
        ry++;
        if (err < 0) err += 2 * ry + 1;
        else { rx--; err += 2 * (ry - rx) + 1; }
    }
}

// 用当前鼠标位置重绘覆盖层（含准星）。供 WM_MOUSEMOVE 调用。
void redrawWithCursor() {
    if (!g_cursorValid) return;
    // 复用 drawOverlay 的选区逻辑：当前无选区时传 (0,0,0,0)（不还原任何区域，纯暗背景 + 准星）。
    if (g_selValid) drawOverlay(g_selRect.left, g_selRect.top, g_selRect.right, g_selRect.bottom);
    else            drawOverlay(0, 0, 0, 0);
}

// ── 取消收口 ──
// 用户主动取消（Esc/右键）时统一调用：置取消标志 → 释放鼠标捕获 → 复位全部交互状态。
// 关键：取消可能发生在「拖拽框选进行中」（鼠标仍按住、已 SetCapture、g_selValid 可能已置位），
// 若不释放捕获、不清选区，会残留脏状态，后续事件可能误判为「有选区」而触发识别。
// 这里一次性把状态清干净，并置 g_cancelled，让 captureScreenRegion 硬性短路、绝不识别。
void cancelSelection(HWND hwnd) {
    dlog("cancelSelection: user cancelled (Esc/right-click) -> abort, no recognition");
    g_cancelled = true;          // 显式取消标志：captureScreenRegion 据此短路。
    g_selValid = false;          // 清除选区有效性：取消后无任何选区可识别。
    g_selRect = RECT{};          // 清空选区矩形：杜绝残留旧选区被误用。
    g_pressActive = false;       // 复位「被接受的按下」：拖拽中取消也一并清掉。
    g_phase = 0;                 // 复位交互阶段。
    if (hwnd && GetCapture() == hwnd) ReleaseCapture();  // 释放鼠标捕获（拖拽中取消的关键）。
    g_overlayDone = true;        // 结束消息循环。
}

LRESULT CALLBACK overlayProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_LBUTTONDOWN: {
            // 覆盖层位于 (0,0) 全屏，客户坐标 == 屏幕坐标。
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};

            // 防串扰（时间门）：覆盖窗刚显示后，触发本截图的按钮点击残留的「按下」
            // 可能仍被路由到覆盖窗。忽略这些早期按下，避免在按钮坐标处误画选框。
            const DWORD el = GetTickCount() - g_ovShownTick;
            if (el < kLeakGateMs) {
                dlog("WM_LBUTTONDOWN ignored (leak gate, t=" + std::to_string(el) + "ms)");
                return 0;
            }
            g_phase = 0;
            g_dragStart = pt;
            g_pressActive = true;
            SetCapture(hwnd);
            dlog("WM_LBUTTONDOWN accepted (fresh press, t=" + std::to_string(el) + "ms)");
            return 0;
        }
        case WM_MOUSEMOVE: {
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            // 追踪鼠标位置，供自绘十字准星使用（覆盖层全屏，客户坐标 == 屏幕坐标）。
            g_cursor = pt;
            g_cursorValid = true;
            // 仅当「被接受的」按下正在进行时，才判定/绘制选框。
            if (g_pressActive && g_phase == 0) {
                int dx = pt.x - g_dragStart.x;
                int dy = pt.y - g_dragStart.y;
                if (std::abs(dx) > 8 || std::abs(dy) > 8) g_phase = 1;  // 超过阈值 → 拖拽框选
            }
            if (g_pressActive && g_phase == 1) {
                int x1 = std::min(g_dragStart.x, pt.x);
                int y1 = std::min(g_dragStart.y, pt.y);
                int x2 = std::max(g_dragStart.x, pt.x);
                int y2 = std::max(g_dragStart.y, pt.y);
                if (x2 - x1 > 4 && y2 - y1 > 4) {
                    g_selRect = {x1, y1, x2, y2};
                    g_selValid = true;
                    drawOverlay(x1, y1, x2, y2);   // 内部会重绘准星
                }
            } else {
                // 未框选（未按住 / 未达拖拽阈值）：仅重绘准星，使其跟随鼠标。
                redrawWithCursor();
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            // 情况 A：孤儿释放——没有对应的「被接受的按下」（触发按钮点击的残留 up）。
            //   → 忽略，且【不】结束选择：否则残留 up 会被误当作「单击取窗口」而提前退出。
            if (!g_pressActive) {
                dlog("WM_LBUTTONUP ignored (orphan release, no active press)");
                ReleaseCapture();
                return 0;
            }
            // 情况 B：一次「被接受的」按下结束（单击取窗口 / 拖拽框选）。
            ReleaseCapture();
            dlog("WM_LBUTTONUP (accepted press), g_phase=" + std::to_string(g_phase));
            g_pressActive = false;
            if (g_phase == 0) {
                // 单击：临时隐藏覆盖层，取该点下真实窗口/元素矩形。
                POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ShowWindow(hwnd, SW_HIDE);
                RECT r;
                if (pickWindowRect(pt, r)) {
                    g_selRect = r;
                    g_selValid = true;
                    drawOverlay(r.left, r.top, r.right, r.bottom);
                }
                ShowWindow(hwnd, SW_SHOW);
            }
            g_overlayDone = true;   // 结束选择（单击 / 拖拽框选都走这里）。
            return 0;
        }
        case WM_PAINT: {
            // 关键：ShowWindow 后 Windows 会发 WM_PAINT（窗口类含 CS_HREDRAW）。
            // 若不处理，DefWindowProc 会擦除我们手动 BitBlt 上去的暗化内容，
            // 导致「屏幕变暗」要等到第一次 drawOverlay（按下/拖拽）才真正可见。
            // 这里直接重画当前覆盖层内容，保证覆盖窗一显示就变暗（早于任何鼠标按下）。
            pushOverlay();
            return 0;
        }
        case WM_ERASEBKGND:
            // 不擦背景（避免闪烁/抹掉内容）；内容完全由 drawOverlay + WM_PAINT 管理。
            return 1;
        case WM_RBUTTONDOWN:
            // 右键取消：无论当前是否处于拖拽框选中，都走统一收口——
            // 释放捕获、清选区、置取消标志，确保绝不触发后续识别。
            cancelSelection(hwnd);
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                // Esc 取消：同上，拖拽中按 Esc 也会立即终止选区并阻止识别。
                cancelSelection(hwnd);
            }
            return 0;
        default:
            return DefWindowProc(hwnd, msg, wParam, lParam);
    }
}

} // namespace

// 必须在独立线程上调用：覆盖窗口由调用线程创建，并由该线程自己的消息循环泵送。
// 这与 Greenshot / Snipaste 的线程模型一致（覆盖窗口 + 专属 GetMessage 阻塞循环）。
std::vector<unsigned char> captureScreenRegion() {
    g_selValid = false;
    g_phase = 0;
    g_overlayDone = false;
    g_pressActive = false;
    g_cancelled = false;   // 复位取消标志：本次会话默认非取消。
    g_ovShownTick = 0;
    g_selRect = RECT{};    // 复位选区矩形：杜绝上一次会话的残留选区被误用。

    const int w = GetSystemMetrics(SM_CXSCREEN);
    const int h = GetSystemMetrics(SM_CYSCREEN);
    dlog("captureScreenRegion entry on tid=" + std::to_string((int)GetCurrentThreadId())
         + " screen=" + std::to_string(w) + "x" + std::to_string(h));

    // 1) 先抓桌面（覆盖窗口尚未创建，不会拍到自身）。
    int gw = 0, gh = 0;
    if (!grabScreen(gw, gh)) { dlog("grabScreen FAILED"); return {}; }
    dlog("grabScreen ok, got " + std::to_string(gw * gh * 3) + " bytes");

    // 2) 准备覆盖位图（32 位 ARGB）。
    g_ovW = w; g_ovH = h;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    void** ppvBits = &bits;
    g_ovBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, ppvBits, nullptr, 0);
    if (!g_ovBmp) return {};
    g_ovDC = CreateCompatibleDC(nullptr);
    if (!g_ovDC) { DeleteObject(g_ovBmp); return {}; }
    HBITMAP old = (HBITMAP)SelectObject(g_ovDC, g_ovBmp);
    g_ovBuf = static_cast<unsigned int*>(bits);

    // 3) 创建顶层覆盖窗口（置顶 + 工具窗，普通不透明窗）。
    // 不用 WS_EX_LAYERED：分层窗命中测试不可靠（真实点击被路由到后方窗口）。
    WNDCLASSEX wc = {};
    wc.cbSize = sizeof(WNDCLASSEX);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = overlayProc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_CROSS);
    wc.lpszClassName = "OCRQfCaptureOverlay";
    RegisterClassEx(&wc);

    g_overlay = CreateWindowEx(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        wc.lpszClassName, "截图选择",
        WS_POPUP, 0, 0, w, h,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_overlay) {
        SelectObject(g_ovDC, old);
        DeleteDC(g_ovDC); DeleteObject(g_ovBmp);
        g_ovDC = nullptr; g_ovBmp = nullptr; g_ovBuf = nullptr;
        return {};
    }

    // 4) 首次绘制：整屏铺暗化背景 → 显示，让覆盖层立即可见（屏幕变暗）。
    // 先用 GetCursorPos 初始化鼠标位置，让十字准星在首帧就出现在光标处
    // （否则要等第一次 WM_MOUSEMOVE 才绘制准星）。覆盖层全屏，屏幕坐标 == 客户坐标。
    {
        POINT cur = {};
        if (GetCursorPos(&cur)) { g_cursor = cur; g_cursorValid = true; }
    }
    drawOverlay(0, 0, 0, 0);
    ShowWindow(g_overlay, SW_SHOW);
    g_ovShownTick = GetTickCount();  // 防串扰时间门的起点：覆盖窗真正可见的时刻。

    // 关键：覆盖窗必须在物理点击时被命中测试选中（最顶层 + 已激活）。
    // worker 线程创建窗口时 SetForegroundWindow 常被「前景锁」拒绝（返回 FALSE），
    // 导致覆盖窗虽 topmost 但未激活 → 真实点击被路由到其它窗口（PostMessage 不受影响）。
    // 做法：AllowSetForegroundWindow 解除前景锁 + 强制 HWND_TOPMOST 提升 Z 序 + 再设前景。
    AllowSetForegroundWindow(0);
    BOOL fg = SetForegroundWindow(g_overlay);
    SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, w, h, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(g_overlay);

    // 诊断：物理点击走命中测试（取点下最顶层窗口）。若这里解析出的不是覆盖窗，
    // 说明真实点击不会路由到覆盖窗（PostMessage 不受影响，故自测仍 PASS）。
    POINT midPt = {w / 2, h / 2};
    HWND hit = WindowFromPoint(midPt);
    HWND fgWin = GetForegroundWindow();
    char clsOv[256] = {}, clsHit[256] = {}, clsFg[256] = {};
    GetClassNameA(g_overlay, clsOv, 256);
    if (hit) GetClassNameA(hit, clsHit, 256);
    if (fgWin) GetClassNameA(fgWin, clsFg, 256);
    const LONG ovStyle = GetWindowLong(g_overlay, GWL_EXSTYLE);
    RECT ovR = {};
    GetWindowRect(g_overlay, &ovR);
    int vxs = GetSystemMetrics(SM_XVIRTUALSCREEN), vys = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vsw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vsh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    dlog("overlay shown, SetForegroundWindow(first)=" + std::to_string(fg)
         + " overlay=" + hwndStr(g_overlay) + " cls=" + clsOv
         + " topmost=" + std::to_string((ovStyle & WS_EX_TOPMOST) ? 1 : 0)
         + " GetWindowRect=(" + std::to_string(ovR.left) + "," + std::to_string(ovR.top)
         + "," + std::to_string(ovR.right) + "," + std::to_string(ovR.bottom) + ")"
         + " virtualScreen=(" + std::to_string(vxs) + "," + std::to_string(vys)
         + "," + std::to_string(vsw) + "," + std::to_string(vsh) + ")"
         + " WindowFromPoint(center)=" + hwndStr(hit) + " cls=" + clsHit
         + " GetForegroundWindow=" + hwndStr(fgWin) + " cls=" + clsFg
         + (hit == g_overlay ? " [hit==overlay ✓]" : " [hit!=overlay ✗ 物理点击不会到达覆盖窗]"));

    // 5) 专属阻塞消息循环：GetMessage 等待消息，直到用户完成选择。
    // 可选超时（OCRQF_CAPTURE_TIMEOUT 秒，0=无超时）：用于自测/防挂死。
    const int timeoutSec = [&] {
        // P2-1：getenv 触发 C4996，改用 _dupenv_s
        char* buf = nullptr;
        size_t len = 0;
        if (_dupenv_s(&buf, &len, "OCRQF_CAPTURE_TIMEOUT") != 0 || !buf) return 0;
        int v = std::atoi(buf);
        free(buf);
        return v > 0 ? v : 0;
    }();
    const DWORD startTick = GetTickCount();
    MSG m;
    int loopIters = 0;
    while (!g_overlayDone && GetMessage(&m, nullptr, 0, 0)) {
        if (dbg() && loopIters++ < 20) dlog("msg=" + std::to_string((int)m.message) + " hwnd=" + hwndStr(m.hwnd));
        TranslateMessage(&m);
        DispatchMessage(&m);
        if (timeoutSec > 0 && (GetTickCount() - startTick) >= (DWORD)(timeoutSec * 1000)) {
            dlog("overlay timeout (" + std::to_string(timeoutSec) + "s) -> abort");
            g_overlayDone = true;
        }
    }
    dlog("message loop exited, g_overlayDone=" + std::to_string((int)g_overlayDone) + " iters=" + std::to_string(loopIters));

    // 6) 销毁覆盖窗口与资源。
    DestroyWindow(g_overlay);
    g_overlay = nullptr;
    SelectObject(g_ovDC, old);
    DeleteDC(g_ovDC);
    DeleteObject(g_ovBmp);
    g_ovDC = nullptr; g_ovBmp = nullptr; g_ovBuf = nullptr;

    // 7) 取消硬性短路：用户主动取消（Esc/右键）时，无论 g_selValid 状态如何，
    //    一律返回空、绝不进入识别。这是防止「拖动中取消仍识别」的最后一道保险——
    //    即使取消瞬间有残留事件把 g_selValid 重新置位，这里也会拦截。
    if (g_cancelled) {
        dlog("final: CANCELLED -> return empty, skip recognition (selValid="
             + std::to_string((int)g_selValid) + ")");
        return {};
    }

    dlog("final: g_selValid=" + std::to_string((int)g_selValid)
         + " selRect=(" + std::to_string(g_selRect.left) + "," + std::to_string(g_selRect.top)
         + "," + std::to_string(g_selRect.right) + "," + std::to_string(g_selRect.bottom) + ")");
    if (!g_selValid) return {};
    return regionToBmp(g_selRect.left, g_selRect.top,
                       g_selRect.right - g_selRect.left, g_selRect.bottom - g_selRect.top);
}

} // namespace ocr_qf
