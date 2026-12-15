// core/screen_grab/screen_grab.hpp
// ─────────────────────────────────────────────────────────────────────────────
// 无头抓屏模块（headless screen grab）。
//
// 背景（2026-12-09，docs/decisions-capture-capability.md）：
// GUI 版有「截图 → 识别」入口，但 CLI / HTTP / DLL 三个非 GUI 入口只能接收
// 「已存在的图片」。根因不是能力缺失——app/screen_capture.cpp 零 EUI-NEO 依赖，
// 输出 BMP 字节正好是 core/session 的入参格式——而是没人把它接进非 GUI 目标。
//
// 本模块是「第一步：无头抓屏」的产物：从 app/screen_capture.cpp 提取
// grabScreen / regionToBmp 两个函数为可独立单测的纯函数，并提供无交互的
// 抓屏入口（整屏 / 指定窗口 / 指定矩形），供 CLI / HTTP / DLL 共用。
//
// 与 app/screen_capture.cpp 的分工：
//   · 本模块：**无交互**抓屏。调用即返回，不等任何人操作。
//   · app/screen_capture.cpp：**有交互**框选（全屏覆盖层 + 鼠标拖拽 + 取消），
//     必须在独立线程上调用（覆盖窗由调用线程创建并泵送消息）。
//   第二步（方案 §5.1）会把 screen_capture.cpp 搬进本目录并复用这里的函数。
//
// 设计约束：
//   · 零 EUI-NEO 依赖，只依赖 Win32（user32 / gdi32）+ 标准库；
//   · 不依赖 core/session（避免循环依赖）——调用方自己把 Shot::bmp 喂给
//     runOcrAndTranslate；
//   · 纯函数（clampRect / regionToBmp / findWindowRect）无全局状态，线程安全；
//     grabScreenRegion 内部亦无共享状态（每次调用自建 GDI 资源并释放）。
// ─────────────────────────────────────────────────────────────────────────────
#pragma once

#include <string>
#include <vector>

namespace ocr_qf {
namespace grab {

// ── 抓屏范围 ──
enum class Source {
    Full,      // 整个主屏（GetSystemMetrics(SM_CXSCREEN/SM_CYSCREEN)）
    Window,    // 按窗口标题匹配，取该窗口矩形（含边框）
    Rect,      // 指定屏幕矩形（越界部分自动钳制，见 clampRect）
    Monitor,   // 指定显示器序号 —— 第一版未实现，传入即报 error_code=8
};

// 错误码（与 docs/decisions-capture-capability.md §4.4 一致）。
// CLI 把 7/8/9 统一映射为进程退出码 8；HTTP 映射为 500/400。
namespace err {
inline constexpr int kOk              = 0;  // 成功
inline constexpr int kGrabFailed      = 7;  // 抓屏 API 层失败（GetDC/BitBlt/GetDIBits）
inline constexpr int kTargetNotFound  = 8;  // 目标未找到（窗口标题无匹配 / Monitor 未实现）
inline constexpr int kBadRect         = 9;  // 矩形非法（w<=0 / h<=0 / 钳制后为空）
} // namespace err

// ── 抓屏请求 ──
struct Request {
    Source source = Source::Full;
    std::string windowTitle;          // Source::Window：标题子串匹配（大小写不敏感）
    int x = 0, y = 0, w = 0, h = 0;   // Source::Rect：屏幕坐标与尺寸
    int monitorIndex = 0;             // Source::Monitor：第一版未实现
    bool includeCursor = false;       // 是否把光标画进结果（默认不含，与 GUI 现行为一致）
};

// ── 抓屏结果 ──
// 为什么不用「返回空 vector 表示失败」：现有 app/screen_capture.cpp 的
// captureScreenRegion() 就是这么做的，调用方无法区分「用户取消」「抓屏失败」
// 「屏幕为 0」。无头场景下三者处理完全不同（取消→退出码 8，API 失败→7，
// 空屏→警告），必须带 error_code。
struct Shot {
    bool ok = false;
    std::vector<unsigned char> bmp;   // BMP 文件字节，可直接喂 runOcrAndTranslate
    int width = 0, height = 0;        // 实际抓到的尺寸（钳制后）
    std::string error;                // 失败原因（人可读，供 JSON error 字段）
    int error_code = err::kOk;        // 见 namespace err
};

// ── 主入口：按 Request 抓屏 ──
// 无交互、不阻塞、无全局状态；每次调用自建 GDI 资源并在返回前全部释放。
// 失败时 ok=false + error_code + error 文案；成功时 bmp 非空。
Shot grabScreenRegion(const Request& req);

// ── 纯函数（可单测，无窗口交互）──

// 把任意矩形钳制到 [0,0,screenW,screenH] 内。
// 返回 true 表示钳制后仍有有效区域（ox/oy/ow/oh 为钳制结果）；
// 返回 false 表示完全在外或宽高非正（调用方应报 err::kBadRect）。
// 例：(-100,-100,500,500) 在 1920x1080 屏上 → ox=0,oy=0,ow=400,oh=400,true。
bool clampRect(int x, int y, int w, int h, int screenW, int screenH,
               int& ox, int& oy, int& ow, int& oh);

// 按窗口标题子串（大小写不敏感）查找最顶层的可见顶层窗口，取其矩形（含边框）。
// 跳过：不可见窗口、工具窗（WS_EX_TOOLWINDOW）、自身进程窗口、零尺寸窗口。
// 找不到返回 false（调用方应报 err::kTargetNotFound）。
// title 为空时直接返回 false（不做「匹配所有」的歧义解释）。
bool findWindowRect(const std::string& titleSubstring, int& x, int& y, int& w, int& h);

// 从 24 位 DIB 裸像素（自上而下，行跨度 dibW*3）裁剪出指定区域并编码为
// BMP 文件字节（24 位、biHeight 为负 = 自上而下、行按 4 字节对齐）。
// 与 app/screen_capture.cpp:105 的 regionToBmp 同算法，提取为可测函数。
// 区域越界时自动钳制到 DIB 范围内；钳制后为空返回空 vector。
// dibStride = 源 DIB 行跨度（字节）；0 = 默认 dibW*3（未对齐 DIB）。
// GetDIBits 产出的 DIB 行按 4 字节对齐，未对齐宽度须显式传 paddedRow。
std::vector<unsigned char> regionToBmp(const unsigned char* dib,
                                       int dibW, int dibH,
                                       int x, int y, int w, int h,
                                       int dibStride = 0);

// 抓取整个主屏为 24 位 DIB 裸像素（自上而下）。
// 与 app/screen_capture.cpp:151 的 grabScreen 同实现，但不写全局状态
// （尺寸经 outW/outH 返回，像素经 outDib 返回），故可安全并发调用。
// 失败返回 false（outDib 保持为空）。
bool grabFullScreen(std::vector<unsigned char>& outDib, int& outW, int& outH);

} // namespace grab
} // namespace ocr_qf
