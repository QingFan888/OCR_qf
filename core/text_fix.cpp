// core/text_fix.cpp
// l/1 混淆检测实现。判定：字符 '1' 的左右相邻字符都是 ASCII 字母时，
// 视为「疑似 l/1 混淆」（如 fu1Text、reco1gnize）。这样可避免误报：
//   · 独立数字（"1"、"42 1 5"）——'1' 两侧是空格/数字
//   · 版本号（v1.0、1.2）——'1' 一侧是 '.' 非字母
//   · 中文文本里的真实数字（"共 1 个"）——'1' 一侧是 UTF-8 多字节非 ASCII 字母
// 首尾的 '1'（无相邻字母）不触发。
#include "text_fix.hpp"

namespace ocr_qf {

namespace {
// 是否 ASCII 字母（a-z / A-Z）
inline bool isAsciiLetter(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
} // namespace

bool looksLikeOneForEll(const std::string& text) {
    const size_t n = text.size();
    for (size_t i = 0; i < n; ++i) {
        if (text[i] != '1') continue;
        // 左右相邻都须是 ASCII 字母（且不能是首尾字符）才算疑似混淆
        bool prevLetter = (i > 0) && isAsciiLetter(static_cast<unsigned char>(text[i - 1]));
        bool nextLetter = (i + 1 < n) && isAsciiLetter(static_cast<unsigned char>(text[i + 1]));
        if (prevLetter && nextLetter) return true;
    }
    return false;
}

} // namespace ocr_qf