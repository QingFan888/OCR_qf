// core/ctc_decode.hpp
// CTC（Connectionist Temporal Classification）解码纯逻辑，从
// engines/onnx/ort_engine.cpp 的 OnnxEngine::ctcDecode 抽出（2026-12-08 重构）。
//
// 输入：rec 模型输出的概率矩阵 probs，形状 [T × (dictSize+2)]：
//   · T = 时间步；每行是一个 (dictSize+2) 维概率分布；
//   · 列 0 = blank（ignored_tokens=[0]）；
//   · 列 1..dictSize = 字典字符；列 dictSize+1 = 空格。
// 解码规则（与 PP-OCR 的 CTCDecoder 一致）：
//   1. 每步取 argmax（并列时取最小列号，与严格 > 比较一致）；
//   2. blank 步直接丢弃（blank 不重置 prev：a blank a → "a"，
//      与 torch CTCDecoder 的 prev_index 行为一致）；
//   3. 与前一保留字符相同的字符合并（去重，is_remove_duplicate 语义）；
//   4. 置信度 = 各保留字符选中概率的均值；无保留字符时为 0。
// 字符映射由调用方注入（charMapper），本头文件不依赖字典/ORT/OpenCV，
// 可独立单元测试（app/ctc_decode_test.cpp）。
#pragma once
#include <functional>
#include <string>

namespace ocr_qf {

// CTC 解码结果：文本 + 平均置信度。
struct CtcDecodeResult {
    std::string text;
    double confidence = 0.0;
};

// 对概率矩阵做 CTC 解码。
// probs：行主序 [T × (dictSize+2)]；t：时间步数；dictSize：字典大小
//（不含 blank 与 space 两列）；charMapper：列号 → 字符串（blank 列不会
// 传入，调用方保证）。行为与原 OnnxEngine::ctcDecode 逐行一致。
inline CtcDecodeResult ctcDecodeProbs(const float* probs, int t, int dictSize,
                                      const std::function<std::string(int)>& charMapper) {
    std::string text;
    int prev = -1;
    double confSum = 0.0;
    int confCnt = 0;
    for (int i = 0; i < t; ++i) {
        const float* row = probs + i * (dictSize + 2);
        int best = 0;
        float bestv = row[0];
        for (int c = 1; c <= dictSize + 1; ++c) {
            if (row[c] > bestv) { bestv = row[c]; best = c; }
        }
        if (best == 0) continue;                 // blank（ignored_tokens=[0]）
        if (best == prev) continue;              // is_remove_duplicate
        prev = best;
        text += charMapper(best);
        confSum += static_cast<double>(bestv);   // 选中字符最大概率
        ++confCnt;
    }
    double confidence = confCnt > 0 ? confSum / confCnt : 0.0;
    return {text, confidence};
}

} // namespace ocr_qf