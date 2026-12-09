// Auto-generated character dictionary for PP-OCRv6_tiny rec (CTC).
// Class index mapping at runtime: index 0 = blank, indices 1..6904 = this array, index 6905 = space.
//
// 2026-12-09 重构（R3）：原为 static const 内联数组（6915 行），随每个 include 它的编译单元
// 重复解析，拖慢编译。现改为「头文件 extern 声明 + char_dict.cpp 单一定义」，字典只编译一次。
// 数组元素自原文件原样迁移，未做任何改动。
#pragma once
#include <string>
namespace onnx_engine {

// 字典字符总数（运行时类索引 1..kCharDictSize 映射到 kCharDict[0..kCharDictSize-1]）。
extern const int kCharDictSize;

// 字符字典：数组下标即 CTC 类索引 - 1。定义在 char_dict.cpp（单编译单元，避免重复解析）。
extern const std::string kCharDict[];

} // namespace onnx_engine
