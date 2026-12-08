// core/ctc_decode.hpp
// CTC（Connectionist Temporal Classification）解码纯逻辑，从
// engines/onnx/ort_engine.cpp 的 OnnxEngine::ctcDecode 抽出（2026-12-08 重构）。
//
// 输入：rec 模型输出的概率矩阵 probs，形状 [T × (dictSize+2)]：
//   · T = 时间步；每行是一个 (dictSize+2) 维概率分布；
//   · 列 0 = blank（ignored_tokens=[0]）；
//   · 列 1..dictSize = 字典字符；列 dictSize+1 = 空格。
// 解码规则（与 PP-OCR 官方 CTCDecoder 逐行一致）：
//   1. 每步取 argmax（并列时取最小列号，与严格 > 比较一致）；
//   2. 与「上一步 argmax」相同的字符合并（CTC 的 is_remove_duplicate：
//      同一字符跨多个时间步只算一次，这是 CTC 路径展开的定义要求）；
//   3. blank 步不输出任何字符，但【必须重置 last_idx】——这是重复字符
//      能被正确保留的关键：a blank a 输出 "aa"。PaddleOCR 官方实现是
//      `if pred_idx == last_idx: continue`，blank 走正常赋值路径，因此
//      天然重置 last_idx；本实现用独立的 last_idx 变量承担同一职责。
//   4. 置信度 = 各保留字符选中概率的均值；无保留字符时为 0。
//
// 历史教训（2026-12-08 修复）：此前 blank 不重置 prev，导致「8 blank 8」
// 被判为相邻重复合并，识别 "888" 只输出 "8"、"777777" 只输出 "7"。
// 任何连续重复字符（叠字、重复数字、ll/oo）都会被吞成单个，且该缺陷
// 无法通过预处理规避——必须从解码层修正。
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
    // last_idx = 上一步的 argmax（含 blank），与 PaddleOCR CTCDecoder 的
    // last_idx 语义完全对应：blank 也写入 last_idx，从而「a blank a → aa」。
    int last_idx = -1;
    double confSum = 0.0;
    int confCnt = 0;
    for (int i = 0; i < t; ++i) {
        const float* row = probs + i * (dictSize + 2);
        int best = 0;
        float bestv = row[0];
        for (int c = 1; c <= dictSize + 1; ++c) {
            if (row[c] > bestv) { bestv = row[c]; best = c; }
        }
        const bool same = (best == last_idx);   // is_remove_duplicate
        last_idx = best;                        // blank 同样重置（关键修复点）
        if (best == 0 || same) continue;        // blank 不输出；重复步不重复输出
        text += charMapper(best);
        confSum += static_cast<double>(bestv);   // 选中字符最大概率
        ++confCnt;
    }
    double confidence = confCnt > 0 ? confSum / confCnt : 0.0;
    return {text, confidence};
}

} // namespace ocr_qf