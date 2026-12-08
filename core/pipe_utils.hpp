// core/pipe_utils.hpp
// 子进程管道 / HTTP 引擎共用的小工具（2026-12-08，P2-MAINT1 收敛）。
//
// 背景：base64 编码、UTF-8 码点追加、UTF-8→宽字符转换等函数曾在
// paddle/tiny/ai/translators 四个引擎里各复制一份（约 400 行重复）。
// 本模块把它们收敛为单一实现，各引擎改为引用。
//
// 注意：这些函数都是无状态纯函数，线程安全由调用方保证（引擎自身有 mutex）。
#pragma once
#include <string>
#include <vector>

namespace ocr_qf {

// ── base64 编码（PNG 字节 → ASCII，供子进程管道 / HTTP body 传输）──
std::string base64Encode(const std::vector<unsigned char>& data);

// ── UTF-8 码点追加（把码点 cp 编码为 UTF-8 字节追加到 out）──
// 用于 JSON \uXXXX 转义还原（手写 JSON 解析器不走 std::codecvt）。
void appendUtf8(std::string& out, unsigned int cp);

// ── UTF-8 字符串 → 宽字符（WinHTTP / CreateProcess 等 Win32 API 用）──
std::wstring utf8ToWide(const std::string& s);

} // namespace ocr_qf