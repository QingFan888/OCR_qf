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

#ifdef _WIN32
#define OQR_API __declspec(dllexport)
#else
#define OQR_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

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
