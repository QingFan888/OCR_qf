// core/cli_utils.hpp
// 命令行 / 共享小工具：路径解析、JSON 转义、文件与剪贴板读写。
// 供 CLI 入口（cli/main.cpp）及后续 DLL / HTTP 服务共用，
// 避免在多个目标里重复实现同样的工具函数。
#pragma once

#include <windows.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace ocr_qf {
namespace cli {

// ── 路径解析 ──
// 返回 exe 所在目录（以 '\\' 结尾）。相对路径统一按此目录解析，
// 保证 CLI 从任意工作目录启动都能找到内置引擎 / 模型。
std::string exeDir();

// 相对路径（非绝对、非盘符）拼到 base（exe 目录）前；绝对路径原样返回。
std::string resolvePath(const std::string& base, const std::string& value);

bool fileExists(const std::string& path);

// ── 文件读取 ──
bool readFileBytes(const std::string& path, std::vector<unsigned char>& out);
bool readFileText(const std::string& path, std::string& out);

// ── Python 解释器解析（2026-12-09 移除）──
// 原 resolveVenvPython 为 tiny 引擎（Python 子进程）服务；该路线移除后
// 不再有任何引擎需要 Python 解释器，函数与 paths.venv_python 配置键一并下线。
// 未来若新引擎需要外部解释器，重新引入时建议命名为 resolveEnginePython
// 并支持按引擎配置多解释器。

// ── 剪贴板读取（CLI 用；不依赖 EUI-NEO）──
// 从系统剪贴板取图片（CF_DIB → 包成 BMP）或文字（CF_UNICODETEXT → UTF-8）。
std::vector<unsigned char> clipboardBmp();
std::string clipboardText();

// ── JSON 序列化 ──
// 将字符串转义为合法 JSON 字符串字面量（不带外层引号），
// 处理 \、"、控制字符及 UTF-8 原文。
std::string jsonEscape(const std::string& s);
std::string jsonStr(const std::string& s);  // 带引号的完整 JSON 字符串

// 拼接 JSON 数组：elements 为已序列化的元素（逗号分隔），如 "[a, b, c]"。
std::string jsonArr(const std::string& elements);

// ── 标准输出（UTF-8 安全）──
// MSVC 默认 std::cout 走 locale 转换；直接 fputs UTF-8 字节更稳。
void print(const std::string& s);
void printJson(const std::string& json);  // 输出 JSON 并换行
} // namespace cli
} // namespace ocr_qf
