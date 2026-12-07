// core/block_dedup.hpp
// 分块检测后的「文本级重复框」去重纯逻辑。
//
// 背景：dedupByIou 只能消解「框重叠」的重复检出（IoU 贪心 NMS）。
// 但分块滑窗下还有一类漏网：同一行文字被分块边界切开时，两个块
// 可能各自检出一部分，rec 后产生**两个不重叠但文本相近**的框——
// 例如一行 "Hello World" 被切成 "Hello" 与 "World"，或同一小段
// 文字被两块重复识别。这类框 IoU=0，NMS 无法合并，需要文本级去重。
//
// 判定条件（两条都满足才算重复）：
//   1. 文本相同（空白字符归一化后比较）
//   2. 几何近似：中心点距离 < max(w,h) * centerFactor（同一行文字
//      被切开时中心点相近；真正不同的两处同名文字中心距离通常更远）
//
// 保留策略：优先保留置信度高的；置信度相同保留文本更长（更完整）的。
// 本头文件不依赖 OpenCV/ORT，可单独单元测试。
#pragma once
#include "types.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace ocr_qf {

// 中心点距离系数：两框中心距离 < max(w,h) * centerFactor 视为几何近似。
// 0.8 为经验值：分块边界切开同一行时，两块检出的框中心通常相距不超过
// 单框尺寸的 0.8 倍；而真正不同的两处同名文字（如页眉标题与正文）
// 中心距离远大于该值。
constexpr double kBlockDedupCenterFactor = 0.8;

// 文本归一化：去掉首尾空白、连续空白合并为单个空格，用于比较。
// 分块边界处 rec 输出可能带尾随空格，归一化后避免"相同文本"漏判。
inline std::string normalizeBlockText(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            prevSpace = true;
        } else {
            if (prevSpace && !out.empty()) out.push_back(' ');
            out.push_back(c);
            prevSpace = false;
        }
    }
    return out;
}

// 两框几何近似判定：中心点距离 < max(w,h) * centerFactor。
// 空框（w<=0 或 h<=0）视为不参与比较（返回 false）。
inline bool blocksGeomNear(const OcrBlock& a, const OcrBlock& b,
                           double centerFactor = kBlockDedupCenterFactor) {
    if (a.w <= 0 || a.h <= 0 || b.w <= 0 || b.h <= 0) return false;
    double cax = a.x + a.w * 0.5, cay = a.y + a.h * 0.5;
    double cbx = b.x + b.w * 0.5, cby = b.y + b.h * 0.5;
    double dx = cax - cbx, dy = cay - cby;
    double dist = std::sqrt(dx * dx + dy * dy);
    double ref = std::max(std::max(a.w, a.h), std::max(b.w, b.h));
    return dist < ref * centerFactor;
}

// 文本级去重（原地修改 blocks，返回保留框的下标——按原顺序）。
// 对每对「文本相同 + 几何近似」的框，保留更优者：
//   - 置信度高者胜
//   - 置信度相同 → 文本更长（更完整）者胜
//   - 仍相同 → 保留先出现者（下标小者）
// 注意：该函数在 sortInReadingOrder 之前调用（此时 blocks 与 polys
// 一一对应），去重后再排序。
inline std::vector<size_t> dedupByText(const std::vector<OcrBlock>& blocks,
                                       double centerFactor = kBlockDedupCenterFactor) {
    std::vector<size_t> kept;
    kept.reserve(blocks.size());
    for (size_t i = 0; i < blocks.size(); ++i) {
        std::string ti = normalizeBlockText(blocks[i].text);
        if (ti.empty()) { kept.push_back(i); continue; }  // 空文本不参与去重
        bool drop = false;
        for (size_t k : kept) {
            if (ti != normalizeBlockText(blocks[k].text)) continue;  // 文本不同
            if (!blocksGeomNear(blocks[i], blocks[k], centerFactor)) continue;  // 几何不近似
            // 判定保留谁：i 替换 k，或丢弃 i
            if (blocks[i].confidence > blocks[k].confidence
                || (blocks[i].confidence == blocks[k].confidence
                    && blocks[i].text.size() > blocks[k].text.size())) {
                // i 更优：用 i 替换 k（kept 中记录的是原下标，替换即可）
                kept.erase(std::find(kept.begin(), kept.end(), k));
                kept.push_back(i);
            }
            drop = true;
            break;
        }
        if (!drop) kept.push_back(i);
    }
    // 恢复原顺序（kept 可能被替换打乱）
    std::sort(kept.begin(), kept.end());
    return kept;
}

} // namespace ocr_qf