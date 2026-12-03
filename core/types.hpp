// core/types.hpp
// 公共类型定义（统一契约）
#pragma once
#include <string>
#include <vector>

namespace ocr_qf {

// 单个识别文本块
struct OcrBlock {
    std::string text;       // 识别文本
    double confidence = 0.0; // 置信度 [0,1]
    int x = 0, y = 0, w = 0, h = 0; // 外接矩形
};

// OCR 识别结果
struct OcrResult {
    bool ok = false;                 // 是否成功
    std::vector<OcrBlock> blocks;    // 识别块列表
    std::string error;               // 错误描述（ok=false 时）

    // 拼接全部文本块为纯文本（块间换行）
    std::string fullText() const {
        std::string s;
        for (const auto& b : blocks) {
            if (!s.empty()) s += "\n";
            s += b.text;
        }
        return s;
    }
};

// 翻译结果
struct TranslateResult {
    bool ok = false;       // 是否成功
    std::string text;      // 译文（ok=true）
    std::string error;     // 错误描述（ok=false）
};

} // namespace ocr_qf
