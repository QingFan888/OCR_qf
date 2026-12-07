// core/text_fix.hpp
// OCR 文本后处理：检测 l（小写 L）与 1（数字一）的常见混淆。
// 策略：不自动替换（无法确定原图是单个 l 还是被吞的 ll），而是
//       标记「疑似 l/1 混淆」的文本块，交由 UI 黄色高亮提示人工审核。
// 纯逻辑、无外部依赖，GUI / CLI / DLL 共用，可单元测试。
#pragma once
#include <string>

namespace ocr_qf {

// 检测文本中是否存在「疑似 l/1 混淆」：即字符 '1' 的左右相邻字符都是
// ASCII 字母（如 fu1Text、reco1gnize）。这类 '1' 极可能是字母 l 的误识。
// 返回 true 表示疑似混淆、需人工审核；false 表示无嫌疑（独立数字、版本号、
// 中文语境里的 '1' 等均不触发）。
bool looksLikeOneForEll(const std::string& text);

} // namespace ocr_qf