// core/json_extract.hpp
// 引擎层 JSON 字段提取工具（2026-12-08，M1 收敛）。
//
// 背景：ai_engine / translators / tiny_engine / paddle_engine 四处各有一份
// 「从 JSON 文本提取字符串/数字值」的简化实现（jsonString / jsonGetString /
// jsonStr / jsonGetNumber / jsonCode），逻辑几乎相同但细节有差异（空格/tab
// 跳过、转义分支写法），维护时改一漏一。本模块把它们收敛为单一实现。
//
// 与 core/json_parse.hpp 的分工：
//   · json_parse.hpp：完整递归下降解析器，面向「用户输入/HTTP 请求体」，
//     严格区分键位置、拒绝非法 JSON、深度限制——正确性优先；
//   · 本文件：面向「己方协议响应」（AI vision 接口、MyMemory、PaddleOCR-json
//     子进程输出），格式可控但可能含嵌套/数组，只做「找第一个匹配键」的
//     宽松提取——容错优先，语义与旧实现完全一致（不改变任何解析行为）。
//
// 所有函数均为无状态纯函数，线程安全由调用方保证。
#pragma once
#include <string>
#include <vector>
#include "types.hpp"

namespace ocr_qf {

// ── 字符串值提取 ──
// 在 json 中查找 "key": 后的字符串值并解码返回。
// 支持转义：\n \t \r 与 \uXXXX（输出 UTF-8）；其余 \x 原样输出 x。
// 键后空白（空格/tab）跳过；值不以引号开头或键不存在时返回空串。
// 注意：取**第一个**匹配键（与旧实现一致）；嵌套对象中的同名字段不参与
//（己方协议响应中 content/text 等键只出现在目标层级）。
std::string jsonExtractString(const std::string& json, const std::string& key);

// ── 数字值提取 ──
// 在 json 中查找 "key": 后的整数值。兼容两种形式：
//   "responseStatus": 200   （无引号数字）
//   "responseStatus": "403" （引号包裹的数字，MyMemory 异常时返回字符串）
// 键后空白（空格/tab）跳过；无数字或键不存在时返回 -1。
int jsonExtractNumber(const std::string& json, const std::string& key);

// ── 数组原文提取 ──
// 在 json 中查找 "key": 后的数组，返回方括号及其内容的原文（含 []）。
// 按深度计数找到配对的 ]；找不到时返回空串。
// 用于 PaddleOCR-json 协议的 {"code":100,"data":[...]} 中取 data 数组。
std::string jsonExtractArray(const std::string& json, const std::string& key);

// ── 块数组解析（tiny/paddle 子进程协议共用）──
// 解析形如 [{"text":"...","score":0.9,"box":[[x1,y1],[x2,y2],...]}, ...]
// 的 JSON 数组文本，返回 OcrBlock 列表。
//   · text：字符串值解码（含 \uXXXX）；
//   · score：浮点置信度（缺失/非法时为 0.0）；
//   · box：取所有点的外接矩形（x,y 为左上角，w,h 为宽高）；无 box 时全 0。
std::vector<OcrBlock> jsonParseBlocks(const std::string& arrayText);

} // namespace ocr_qf