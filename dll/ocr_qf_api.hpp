// dll/ocr_qf_api.hpp
// OCR_qf DLL 导出接口（C ABI，宿主语言无关：C/C++/C#/Python ctypes 均可调用）。
//
// 设计：
//   - 纯 C 接口（extern "C"），避免 C++ 名字修饰，任何语言可链接。
//   - 引擎常驻：ocr_qf_init 后 OCR 引擎懒加载并常驻（首次 ocr 调用约 2–10s，之后复用）。
//   - 线程安全：内部用互斥锁保护引擎；多线程调用同一句柄安全。
//   - 结果以 JSON 字符串返回（与 CLI / HTTP 输出字段一致），调用方自行解析。
//   - 返回值即错误码（0=成功），另有 ocr_qf_last_error() 取错误描述。
//
// 典型调用序列：
//   ocr_qf_init(NULL);                 // NULL = 读 exe/DLL 目录 config.ini
//   char buf[65536]; size_t len;
//   ocr_qf_ocr_file("shot.png", 0, NULL, buf, sizeof(buf), &len);
//   ocr_qf_translate("你好", "auto", "en", buf, sizeof(buf), &len);
//   ocr_qf_shutdown();

#pragma once
#include <cstddef>

// 返回值 / 错误码（与 CLI 退出码体系一致）
#define OQR_OK              0   // 成功
#define OQR_ERR_PARAM       2   // 参数错误（空指针、缓冲区过小、未初始化）
#define OQR_ERR_ENGINE      4   // OCR 引擎启动失败
#define OQR_ERR_OCR         5   // OCR 识别失败
#define OQR_ERR_TRANSLATE   6   // 翻译失败（识别结果仍在 out 缓冲区中）
#define OQR_ERR_INPUT       7   // 输入读取失败（文件不存在等）
#define OQR_ERR_CAPTURE     8   // 抓屏失败（2026-12-09：抓屏 API 失败 / 窗口未找到 / 矩形非法）
                                // 与 7 的区分：7 是「你给我的输入我读不到」，
                                // 8 是「你要我现场抓，我抓不到」。

// ── 抓屏源类型（2026-12-09，无头抓屏）──
// 与 core/screen_grab/screen_grab.hpp 的 grab::Source 一一对应，
// 但用 int 常量而非 C++ enum：本头是纯 C ABI，宿主语言（C#/Python ctypes）
// 只需传整数。值必须与 grab::Source 的枚举顺序一致（实现里有 static_assert 校验）。
#define OQR_CAPTURE_FULL     0   // 整个主屏
#define OQR_CAPTURE_WINDOW   1   // 按窗口标题匹配（取最顶层可见窗口）
#define OQR_CAPTURE_RECT     2   // 指定屏幕矩形
#define OQR_CAPTURE_MONITOR  3   // 指定显示器序号 —— 第一版未实现，返回 OQR_ERR_CAPTURE

#ifdef _WIN32
#define OQR_API __declspec(dllexport)
#else
#define OQR_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ── 抓屏请求（C 结构体，字段平铺，无 std 类型）──
// 与 core/screen_grab/screen_grab.hpp 的 grab::Request 对应。
// 注意：本结构体按值传递（不是指针），大小固定，便于跨语言封送。
typedef struct OqrCaptureRequest {
    int source;          // OQR_CAPTURE_* 之一
    const char* window;  // source==OQR_CAPTURE_WINDOW 时的标题子串（UTF-8，可为 NULL）
    int x, y, w, h;      // source==OQR_CAPTURE_RECT 时的屏幕坐标与尺寸
    int monitor;         // source==OQR_CAPTURE_MONITOR 时的显示器序号（第一版未实现）
} OqrCaptureRequest;

// ── 生命周期 ──
// 初始化：加载配置并准备引擎上下文。config_path 为 NULL 时读
// DLL 所在目录的 config.ini（与 CLI 的 exe 目录约定一致）。
// 成功返回 0；配置文件缺失时用内置默认路径（仍返回 0）。
OQR_API int ocr_qf_init(const char* config_path);

// 释放引擎与全部资源。调用后需重新 ocr_qf_init 才能再次使用。
// 可重复调用（未初始化时为空操作）。
OQR_API void ocr_qf_shutdown(void);

// ── OCR ──
// 识别图片字节（PNG/BMP）。do_translate 非 0 时附带翻译；
// target_lang 为 NULL 或 "" 时用配置默认目标语言。
// 结果 JSON 写入 out（UTF-8，不带结尾 NUL 的字节长度见 *out_len）；
// *out_len 返回 JSON 实际长度（可能大于 out_size，此时 out 被截断）。
// 返回值：0 成功；4 引擎启动失败；5 OCR 失败；6 翻译失败（识别 JSON 仍写入）；
// 7 数据为空。未初始化返回 2。
OQR_API int ocr_qf_ocr_image(const unsigned char* data, size_t data_len,
                             int do_translate, const char* target_lang,
                             char* out, size_t out_size, size_t* out_len);

// 便捷封装：读取图片文件并识别（路径规则与 CLI 一致：相对路径按 DLL 目录解析）。
// 返回值同上；文件读取失败返回 7。
OQR_API int ocr_qf_ocr_file(const char* path,
                            int do_translate, const char* target_lang,
                            char* out, size_t out_size, size_t* out_len);

// ── 抓屏（2026-12-09，无头抓屏）──
// 抓屏到内存：按 req 指定的范围截图，BMP 字节写入 out。
// 调用方自己决定拿去干什么（可再喂给 ocr_qf_ocr_image，或直接存文件）。
//
// 参数：
//   req      抓屏请求（按值传递）。source 决定范围；window/x/y/w/h 按 source 取用。
//   out      输出缓冲区（BMP 文件字节，UTF-8 无关——是二进制）。
//   out_size 缓冲区容量（字节）。
//   out_len  实际写入的字节数（可能大于 out_size，此时 out 被截断）。
//
// 返回值：
//   0  成功
//   2  参数错误（req 为 NULL、out 为 NULL、out_len 为 NULL、source 未知）
//   8  抓屏失败（BitBlt 失败 / 窗口未找到 / 矩形非法 / monitor 未实现）
//      详细原因见 ocr_qf_last_error()。
//
// 注意：本函数**不需要** ocr_qf_init——抓屏与 OCR 引擎无关，
// 未初始化时也可调用（便于「只截图不识别」的轻量场景）。
OQR_API int ocr_qf_capture(const OqrCaptureRequest* req,
                           unsigned char* out, size_t out_size, size_t* out_len);

// 抓屏 + 识别一步到位：内部走 ocr_qf_capture + ocr_qf_ocr_image。
// do_translate / target_lang 语义同 ocr_qf_ocr_image。
// 结果 JSON 写入 out（与 ocr_qf_ocr_image 同格式），input 字段为 "capture:<source>"。
//
// 返回值：
//   0  成功
//   2  参数错误 / 未初始化（识别需要引擎，故本函数要求先 ocr_qf_init）
//   4  引擎启动失败
//   5  OCR 识别失败
//   6  翻译失败（识别 JSON 仍写入 out）
//   8  抓屏失败（此时 out 不含 JSON，详情见 ocr_qf_last_error()）
OQR_API int ocr_qf_capture_ocr(const OqrCaptureRequest* req,
                               int do_translate, const char* target_lang,
                               char* out, size_t out_size, size_t* out_len);

// ── 翻译 ──
// 纯文本翻译。src_lang/tgt_lang 为 NULL 或 "" 时用配置默认。
// 成功返回 0；OQR_ERR_TRANSLATE 表示上游翻译服务失败（错误详情见
// ocr_qf_last_error()）。未初始化返回 OQR_ERR_PARAM。
OQR_API int ocr_qf_translate(const char* text, const char* src_lang,
                             const char* tgt_lang,
                             char* out, size_t out_size, size_t* out_len);

// ── 杂项 ──
// 版本 JSON（如 {"tool":"ocr_qf_dll","version":"v1.0.3"}），写入 out。
// 版本号来自 kAppVersion（config/app_config.hpp），与 GUI/CLI 同源。
OQR_API int ocr_qf_version(char* out, size_t out_size);

// 最近一次错误描述（UTF-8）。指针仅在下次调用前有效，需自行拷贝。
OQR_API const char* ocr_qf_last_error(void);

#ifdef __cplusplus
} // extern "C"
#endif
