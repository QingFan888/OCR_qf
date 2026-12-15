// core/screen_grab/screen_grab.cpp
// 无头抓屏实现。声明与契约见 screen_grab.hpp。
//
// 实现原则（与 app/screen_capture.cpp 的差异）：
//   · 无全局状态：原模块用 20+ 个匿名命名空间全局变量承载一次截图会话的
//     中间状态（抓屏像素、选区、覆盖窗资源）。那是为「模态覆盖层 + 消息循环」
//     服务的，无头抓屏不需要——每次调用自建局部 GDI 资源并用 RAII 释放。
//   · RAII 包装 GDI 句柄：原模块在 6 个失败分支里手工 DeleteDC/DeleteObject，
//     早退路径有漏放风险。这里用 GdiGuard/DcGuard 统一析构释放。
//   · 纯函数与 Win32 入口分离：clampRect / regionToBmp / findWindowRect
//     不碰屏幕，可在无桌面会话的单元测试里跑（findWindowRect 除外，它枚举窗口）。
#include "core/screen_grab/screen_grab.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <cwctype>    // towlower：窗口标题大小写不敏感匹配

namespace ocr_qf {
namespace grab {

namespace {

// ── GDI 资源 RAII 包装 ──
// 为什么需要：原 app/screen_capture.cpp 在多个失败分支手工释放 GDI 对象，
// 新增失败路径时容易漏。RAII 保证「无论怎么返回都释放」。

// HDC 包装。区分两种来源因为释放方式不同：
//   · GetDC(nullptr) 取的屏幕 DC → ReleaseDC(nullptr, dc)
//   · CreateCompatibleDC 建的内存 DC → DeleteDC(dc)
// 用错会泄漏 GDI 对象（长时间运行的 HTTP 服务尤其致命）。
class DcGuard {
public:
    DcGuard() = default;
    // fromGetDC=true 表示句柄来自 GetDC（须用 ReleaseDC 归还）。
    explicit DcGuard(HDC dc, bool fromGetDC) : dc_(dc), fromGetDC_(fromGetDC) {}
    ~DcGuard() { reset(); }
    DcGuard(const DcGuard&) = delete;
    DcGuard& operator=(const DcGuard&) = delete;

    HDC get() const { return dc_; }
    bool valid() const { return dc_ != nullptr; }

    void reset() {
        if (!dc_) return;
        if (fromGetDC_) ReleaseDC(nullptr, dc_);
        else            DeleteDC(dc_);
        dc_ = nullptr;
    }

private:
    HDC dc_ = nullptr;
    bool fromGetDC_ = false;
};

// HBITMAP 包装。
class BmpGuard {
public:
    BmpGuard() = default;
    explicit BmpGuard(HBITMAP b) : bmp_(b) {}
    ~BmpGuard() { reset(); }
    BmpGuard(const BmpGuard&) = delete;
    BmpGuard& operator=(const BmpGuard&) = delete;

    HBITMAP get() const { return bmp_; }
    bool valid() const { return bmp_ != nullptr; }
    void reset() { if (bmp_) { DeleteObject(bmp_); bmp_ = nullptr; } }

private:
    HBITMAP bmp_ = nullptr;
};

// 把 32 位无符号值写入 4 字节（小端），供 BMP 头拼装。
// 为什么不用 memcpy：BMP 头是多字段连续写入，逐字段 push_back 更贴近
// 原 regionToBmp 的写法，也更容易逐字段对照规范校验。
void pushU32(std::vector<unsigned char>& out, unsigned int v) {
    out.push_back(static_cast<unsigned char>(v & 0xFF));
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
    out.push_back(static_cast<unsigned char>((v >> 16) & 0xFF));
    out.push_back(static_cast<unsigned char>((v >> 24) & 0xFF));
}

// 把 16 位无符号值写入 2 字节（小端）。
// BITMAPINFOHEADER 里 biPlanes 与 biBitCount 是 **2 字节** 字段（WORD），
// 不是 4 字节。用 pushU32 写会让 DIB 头多出 4 字节、后续字段整体错位
// （实测：biBitCount 位置读到 1572864 这种垃圾值）。
void pushU16(std::vector<unsigned char>& out, unsigned int v) {
    out.push_back(static_cast<unsigned char>(v & 0xFF));
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
}

// UTF-8 → 小写宽字符（供窗口标题子串匹配）。
// 为什么不复用 core/pipe_utils.hpp 的 utf8ToWide：那会让 screen_grab 多一个
// 依赖（pipe_utils 属 engines 层工具）。本模块保持最小依赖面——只用 Win32 + 标准库。
// 解码范围：BMP（<= 3 字节）完整支持；4 字节代理对按原码点保留
// （towlower 对代理对无意义，表情符号标题不参与大小写折叠是可接受的）。
std::wstring toLowerWide(const std::string& utf8) {
    std::wstring out;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8.data());
    const size_t n = utf8.size();
    size_t i = 0;
    while (i < n) {
        unsigned int cp = 0;
        const unsigned char b0 = p[i];
        if (b0 < 0x80)                       { cp = b0; i += 1; }
        else if ((b0 & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((b0 & 0x1F) << 6) | (p[i + 1] & 0x3F); i += 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((b0 & 0x0F) << 12) | ((p[i + 1] & 0x3F) << 6) | (p[i + 2] & 0x3F); i += 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((b0 & 0x07) << 18) | ((p[i + 1] & 0x3F) << 12)
               | ((p[i + 2] & 0x3F) << 6) | (p[i + 3] & 0x3F); i += 4;
        } else { i += 1; continue; }   // 非法字节：跳过（宽容处理，不报错）
        out.push_back(static_cast<wchar_t>(cp));
    }
    std::transform(out.begin(), out.end(), out.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return out;
}

} // namespace

// ── clampRect ──
bool clampRect(int x, int y, int w, int h, int screenW, int screenH,
               int& ox, int& oy, int& ow, int& oh) {
    // 宽高非正 → 非法（调用方报 err::kBadRect）。
    // 先判这一条再做钳制：w=0 钳制后仍是 0，若不先拦会返回 true + 空区域，
    // 调用方拿着空 bmp 却以为成功。
    if (w <= 0 || h <= 0) return false;
    // 屏幕尺寸非正（无桌面会话 / 远程会话异常）→ 同样非法。
    if (screenW <= 0 || screenH <= 0) return false;

    // 左上角钳到 >= 0
    const int cx = std::max(0, x);
    const int cy = std::max(0, y);
    // 右下角钳到 <= 屏幕尺寸，再反推宽高
    const int cx2 = std::min(screenW, x + w);
    const int cy2 = std::min(screenH, y + h);
    const int cw = cx2 - cx;
    const int ch = cy2 - cy;
    // 完全在屏幕外（矩形整体位于负侧或超出右/下边界）→ 钳制后宽高 <= 0
    if (cw <= 0 || ch <= 0) return false;

    ox = cx; oy = cy; ow = cw; oh = ch;
    return true;
}

// ── findWindowRect ──
namespace {
// EnumWindows 回调上下文：收集「标题含子串 + 可见 + 非工具窗 + 非自身进程
// + 非零尺寸」的最顶层窗口。EnumWindows 按 Z 序从顶往下回调，故第一个命中
// 即是最顶层目标，立即返回 FALSE 停止枚举。
struct WindowPick {
    const std::wstring* needle;        // 标题子串（已转小写）
    DWORD selfPid;                     // 自身进程 ID（跳过，避免截到自己的弹窗）
    bool found = false;
    int x = 0, y = 0, w = 0, h = 0;
};

BOOL CALLBACK pickProc(HWND hwnd, LPARAM lp) {
    auto* pick = reinterpret_cast<WindowPick*>(lp);

    // 跳过不可见窗口
    if (!IsWindowVisible(hwnd)) return TRUE;
    // 跳过工具窗（托盘图标、悬浮条等，不是用户想截的目标）
    const LONG_PTR ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0) return TRUE;
    // 跳过自身进程的窗口
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == pick->selfPid) return TRUE;
    // 零尺寸窗口跳过（GetWindowRect 失败同样跳过）
    RECT r;
    if (!GetWindowRect(hwnd, &r)) return TRUE;
    const int rw = r.right - r.left;
    const int rh = r.bottom - r.top;
    if (rw <= 0 || rh <= 0) return TRUE;

    // 标题匹配（大小写不敏感子串，支持中文标题如「记事本」）
    wchar_t title[512] = {};
    const int n = GetWindowTextW(hwnd, title, static_cast<int>(sizeof(title) / sizeof(title[0])) - 1);
    if (n <= 0) return TRUE;   // 无标题窗口不参与匹配
    std::wstring lowerTitle(title);
    std::transform(lowerTitle.begin(), lowerTitle.end(), lowerTitle.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    if (lowerTitle.find(*pick->needle) == std::wstring::npos) return TRUE;

    // 命中：矩形钳制到屏幕内（与 app/screen_capture.cpp:190 pickWindowRect 同策略，
    // 避免窗口部分在屏外时返回越界矩形导致后续 BitBlt 裁剪异常）
    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    int ox, oy, ow, oh;
    if (!clampRect(r.left, r.top, rw, rh, sw, sh, ox, oy, ow, oh)) return TRUE;

    pick->found = true;
    pick->x = ox; pick->y = oy; pick->w = ow; pick->h = oh;
    return FALSE;   // 停止枚举
}
} // namespace

bool findWindowRect(const std::string& titleSubstring, int& x, int& y, int& w, int& h) {
    if (titleSubstring.empty()) return false;   // 空标题不做「匹配所有」的歧义解释

    const std::wstring needle = toLowerWide(titleSubstring);
    if (needle.empty()) return false;

    WindowPick pick;
    pick.needle = &needle;
    pick.selfPid = GetCurrentProcessId();
    EnumWindows(pickProc, reinterpret_cast<LPARAM>(&pick));

    if (!pick.found) return false;
    x = pick.x; y = pick.y; w = pick.w; h = pick.h;
    return true;
}

// ── regionToBmp ──
std::vector<unsigned char> regionToBmp(const unsigned char* dib,
                                       int dibW, int dibH,
                                       int x, int y, int w, int h,
                                       int dibStride) {
    std::vector<unsigned char> bmp;
    if (!dib || dibW <= 0 || dibH <= 0) return bmp;

    // 区域钳制到 DIB 范围内（与 clampRect 同语义，但基准是 DIB 尺寸而非屏幕）
    int ox, oy, ow, oh;
    if (!clampRect(x, y, w, h, dibW, dibH, ox, oy, ow, oh)) return bmp;

    // 行字节数与 4 字节对齐（BMP 规范：每行起始地址必须是 4 的倍数）
    const int rowBytes = ow * 3;
    const int paddedRow = (rowBytes + 3) & ~3;

    // 源行跨度 = dibStride（未传则 dibW*3）；GetDIBits 对齐 DIB 须传 paddedRow。
    const int srcStride = (dibStride > 0) ? dibStride : dibW * 3;
    std::vector<unsigned char> rows(static_cast<size_t>(paddedRow) * oh);
    for (int row = 0; row < oh; ++row) {
        const unsigned char* src = dib + static_cast<size_t>(oy + row) * srcStride
                                       + static_cast<size_t>(ox) * 3;
        std::memcpy(rows.data() + static_cast<size_t>(row) * paddedRow, src,
                    static_cast<size_t>(rowBytes));
    }

    // ── BITMAPFILEHEADER（14 字节）──
    // 规范布局（Microsoft BMP 文件头）：
    //   offset 0..1   bfType      'B','M'（2 字节，解码器靠它识别格式）
    //   offset 2..5   bfSize      整个文件字节数（4 字节）
    //   offset 6..9   bfReserved1 + bfReserved2（各 2 字节，必须为 0）
    //   offset 10..13 bfOffData   像素区偏移（4 字节，= 14 + 40 = 54）
    // 合计 14 字节。漏写 bfSize 会让后续所有字段前移 4 字节，
    // DIB 头整体错位，解码器读到垃圾宽高。
    const unsigned int fileSize = 14 + 40 + static_cast<unsigned int>(paddedRow) * oh;
    bmp.reserve(fileSize);
    bmp.push_back('B'); bmp.push_back('M');   // bfType（必须在前 2 字节）
    pushU32(bmp, fileSize);                   // bfSize（整个文件字节数）
    pushU32(bmp, 0);                          // bfReserved1 + bfReserved2（4 字节零）
    pushU32(bmp, 54);                         // bfOffData = 14(文件头) + 40(DIB 头)

    // ── BITMAPINFOHEADER（40 字节）──
    // 字段宽度严格按规范：biSize/biWidth/biHeight/biCompression/biSizeImage/
    // biXPelsPerMeter/biYPelsPerMeter/biClrUsed/biClrImportant 是 4 字节（DWORD），
    // biPlanes 与 biBitCount 是 **2 字节**（WORD）。
    // 合计 9*4 + 2*2 = 40 字节。用错宽度会让 DIB 头错位、解码器读垃圾值。
    pushU32(bmp, 40);                   // biSize（必须在首字段，否则解码器偏移错位）
    pushU32(bmp, static_cast<unsigned int>(ow));
    // biHeight 写负数：像素自上而下。grabFullScreen 用 biHeight=-h 取 DIB，
    // 写正数会被解码器当成自下而上 → 截图上下翻转。
    pushU32(bmp, static_cast<unsigned int>(-oh));
    pushU16(bmp, 1);                    // biPlanes（WORD，2 字节）
    pushU16(bmp, 24);                   // biBitCount（WORD，2 字节）
    pushU32(bmp, 0);                    // biCompression = BI_RGB
    pushU32(bmp, static_cast<unsigned int>(paddedRow) * oh);   // biSizeImage
    pushU32(bmp, 0);                    // biXPelsPerMeter
    pushU32(bmp, 0);                    // biYPelsPerMeter
    pushU32(bmp, 0);                    // biClrUsed
    pushU32(bmp, 0);                    // biClrImportant

    bmp.insert(bmp.end(), rows.begin(), rows.end());
    return bmp;
}

// ── grabFullScreen ──
bool grabFullScreen(std::vector<unsigned char>& outDib, int& outW, int& outH) {
    outDib.clear();
    outW = 0; outH = 0;

    DcGuard screen(GetDC(nullptr), /*fromGetDC=*/true);
    if (!screen.valid()) return false;

    const int w = GetSystemMetrics(SM_CXSCREEN);
    const int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return false;

    BmpGuard bmp(CreateCompatibleBitmap(screen.get(), w, h));
    if (!bmp.valid()) return false;

    DcGuard mem(CreateCompatibleDC(screen.get()), /*fromGetDC=*/false);
    if (!mem.valid()) return false;

    // 选入位图并保存旧对象（析构时恢复，避免 GDI 对象泄漏到 DC）
    HBITMAP const old = static_cast<HBITMAP>(SelectObject(mem.get(), bmp.get()));

    const BOOL bltOk = BitBlt(mem.get(), 0, 0, w, h, screen.get(), 0, 0, SRCCOPY);

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // 负高度 = 自上而下（与 regionToBmp 的 biHeight 约定一致）
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    std::vector<unsigned char> buf(static_cast<size_t>(w) * h * 3);
    const int got = GetDIBits(mem.get(), bmp.get(), 0, h, buf.data(), &bi, 0);

    SelectObject(mem.get(), old);   // 恢复旧对象（必须在 DeleteDC 前）

    if (!bltOk || got == 0) return false;

    outDib = std::move(buf);
    outW = w; outH = h;
    return true;
}

// ── grabScreenRegion ──
Shot grabScreenRegion(const Request& req) {
    Shot shot;

    // Source::Monitor 第一版不实现（docs/decisions-capture-capability.md §9 决定 1）。
    // 明确报错而非静默回落主屏：装样子支持比不支持更坑——用户以为截到了副屏，
    // 实际拿到主屏，且没有任何提示。
    if (req.source == Source::Monitor) {
        shot.error_code = err::kTargetNotFound;
        shot.error = "monitor 源未实现（多显示器支持待后续版本）";
        return shot;
    }

    // 1) 确定目标区域
    int x = 0, y = 0, w = 0, h = 0;
    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);

    switch (req.source) {
    case Source::Full:
        x = 0; y = 0; w = sw; h = sh;
        break;
    case Source::Window: {
        if (req.windowTitle.empty()) {
            shot.error_code = err::kTargetNotFound;
            shot.error = "window 源缺少标题（--capture-window 需带标题参数）";
            return shot;
        }
        if (!findWindowRect(req.windowTitle, x, y, w, h)) {
            shot.error_code = err::kTargetNotFound;
            shot.error = "未找到标题包含 '" + req.windowTitle + "' 的可见窗口";
            return shot;
        }
        break;
    }
    case Source::Rect:
        if (!clampRect(req.x, req.y, req.w, req.h, sw, sh, x, y, w, h)) {
            shot.error_code = err::kBadRect;
            shot.error = "矩形非法或完全在屏幕外: (" + std::to_string(req.x) + ","
                       + std::to_string(req.y) + "," + std::to_string(req.w) + ","
                       + std::to_string(req.h) + ")，屏幕 " + std::to_string(sw) + "x"
                       + std::to_string(sh);
            return shot;
        }
        break;
    case Source::Monitor:
        break;   // 已在函数开头拦截，此处不可达
    }

    if (w <= 0 || h <= 0) {
        shot.error_code = err::kBadRect;
        shot.error = "目标区域宽高非正";
        return shot;
    }

    // 2) 抓整屏（BitBlt 只能按屏抓，区域裁剪在编码阶段做）
    std::vector<unsigned char> dib;
    int dibW = 0, dibH = 0;
    if (!grabFullScreen(dib, dibW, dibH)) {
        shot.error_code = err::kGrabFailed;
        shot.error = "BitBlt/GetDIBits 抓屏失败（无桌面会话？远程会话限制？）";
        return shot;
    }

    // 3) 裁剪 + 编码 BMP
    // 整屏请求时直接对全幅编码（省去一次钳制判断）；区域请求时按目标矩形裁剪。
    shot.bmp = regionToBmp(dib.data(), dibW, dibH, x, y, w, h);
    if (shot.bmp.empty()) {
        shot.error_code = err::kBadRect;
        shot.error = "裁剪后区域为空";
        return shot;
    }

    shot.ok = true;
    shot.width = w;
    shot.height = h;
    shot.error_code = err::kOk;
    return shot;
}

} // namespace grab
} // namespace ocr_qf
