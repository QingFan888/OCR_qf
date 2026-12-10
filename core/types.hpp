// core/types.hpp
// 公共类型定义（统一契约）
#pragma once
#include <algorithm>
#include <cmath>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace ocr_qf {

// 单个识别文本块
struct OcrBlock {
    std::string text;       // 识别文本
    double confidence = 0.0; // 置信度 [0,1]
    int x = 0, y = 0, w = 0, h = 0; // 外接矩形
    // 低置信块 AI 复核标记（2026-12-10 新增）：true 表示本块文本已被
    // AI 视觉模型重读并替换（见 engines/ai/ai_engine.cpp recognizeRegions）。
    // AI 不返回数值置信度，复核块 confidence 统一置 0（无置信度语义），
    // UI 据此标记「AI 复核过」供人工核对——幻觉风险下用户必须能看出
    // 哪些块是 AI 改的。默认 false，onnx/CLI/HTTP 路径不受影响。
    bool reviewedByAI = false;
};

// 拼接分段结果：与 fullText() 的拼接逻辑完全一致，但额外返回每段的
// 文本与对应的识别块索引（-1 表示分隔符段，如纯换行）。
// 供 UI 按块着色：仅对问题块（低置信度/l-1 混淆嫌疑）渲染警示色。
// 必须定义在 OcrResult 之前（OcrResult::buildSegmented 返回该类型）。
struct SegmentedText {
    struct Seg {
        std::string text;   // 段文本（含段首换行/空格前缀）
        int blockIndex = -1; // 对应的 OcrBlock 索引；分隔符段为 -1
    };
    std::vector<Seg> segs;
};

// OCR 识别结果
struct OcrResult {
    bool ok = false;                 // 是否成功
    std::vector<OcrBlock> blocks;    // 识别块列表（已按阅读顺序排序）
    std::string error;               // 错误描述（ok=false 时）

    // 按阅读顺序重排识别块：行聚类 → 行内按 x 排序 → 行按 y 排序。
    // 应在组装完 blocks 后调用一次；重复调用是幂等的。
    void sortInReadingOrder() {
        if (blocks.size() < 2) return;
        // 每块的中线与高度（中线 = y + h/2）
        std::vector<double> mid(blocks.size()), bh(blocks.size());
        for (size_t i = 0; i < blocks.size(); ++i) {
            mid[i] = blocks[i].y + blocks[i].h * 0.5;
            bh[i] = std::max(1, blocks[i].h);
        }
        // 并查集：中线距离 <= 0.5*max(h_i,h_j) 视为同一行
        // （0.5 倍行高可同时容忍上下相邻行与同排大小字混排）
        std::vector<int> parent(blocks.size());
        for (size_t i = 0; i < parent.size(); ++i) parent[i] = static_cast<int>(i);
        std::function<int(int)> find = [&](int a) {
            while (parent[a] != a) { parent[a] = parent[parent[a]]; a = parent[a]; }
            return a;
        };
        for (size_t i = 0; i < blocks.size(); ++i)
            for (size_t j = i + 1; j < blocks.size(); ++j) {
                double tol = 0.5 * std::max(bh[i], bh[j]);
                if (std::fabs(mid[i] - mid[j]) <= tol) {
                    int ra = find(static_cast<int>(i)), rb = find(static_cast<int>(j));
                    if (ra != rb) parent[ra] = rb;
                }
            }
        // 按行分组（保持组内原始顺序）
        std::vector<std::vector<size_t>> rows;
        std::vector<int> rowOf(blocks.size(), -1);
        for (size_t i = 0; i < blocks.size(); ++i) {
            int r = find(static_cast<int>(i));
            if (rowOf[r] < 0) { rowOf[r] = static_cast<int>(rows.size()); rows.push_back({}); }
            rows[rowOf[r]].push_back(i);
        }
        // 行排序键：行的最小中线
        std::vector<std::pair<double, size_t>> keys;
        keys.reserve(rows.size());
        for (size_t r = 0; r < rows.size(); ++r) {
            double ymin = mid[rows[r].front()];
            for (size_t idx : rows[r]) ymin = std::min(ymin, mid[idx]);
            keys.push_back({ymin, r});
        }
        std::sort(keys.begin(), keys.end());
        // 依新行序重建 blocks；行内按 x 排序（x 相同按 y）
        std::vector<OcrBlock> out;
        out.reserve(blocks.size());
        for (auto& kv : keys) {
            std::vector<size_t>& row = rows[kv.second];
            std::stable_sort(row.begin(), row.end(), [&](size_t a, size_t b) {
                if (blocks[a].x != blocks[b].x) return blocks[a].x < blocks[b].x;
                return blocks[a].y < blocks[b].y;
            });
            // ── 跨块行合并（行内独立进行）──
            // 分块检测会把同一行切成多个水平不重叠的块（各占一块）。
            // 这里把同一行内水平不重叠的相邻块合并成单块，还原完整行：
            //  - 西文（含字母数字）块间补一个空格；中文直拼。
            //  - 垂直投影有重叠的块（同段续行/上下行）不合并，交给 fullText 处理。
            // 合并后块数减少，fullText 每行只产生一次换行，避免行被拆碎。
            // 关键：合并必须在「本行」范围内进行（rowOut），不能跨行累积到 out，
            // 否则上一行末尾会与下一行开头误合并。
            std::vector<OcrBlock> rowOut;
            rowOut.reserve(row.size());
            for (size_t idx : row) {
                if (!rowOut.empty()) {
                    OcrBlock& prev = rowOut.back();
                    const OcrBlock& cur = blocks[idx];
                    int pH = std::max(1, prev.h), cH = std::max(1, cur.h);
                    double pMid = prev.y + prev.h * 0.5;
                    double cMid = cur.y + cur.h * 0.5;
                    bool sameRowMid = std::fabs(pMid - cMid) <= 0.5 * std::max(pH, cH);
                    // 水平关系：分块检测把同一行切开时，两半的水平投影必然有交集
                    //（边界区文字被两块各检出一部分，框必然重叠）。
                    // 判据：中线接近 + 水平投影有交集 → 视为「同一行的两半」可合并。
                    // 完全分离（无交集）的两块是不同文字，不合并。
                    bool overlapX = std::max(prev.x, cur.x) < std::min(prev.x + prev.w, cur.x + cur.w);
                    if (sameRowMid && overlapX) {
                        // 同一行、水平有交集 → 合并到 prev。
                        // cur.text 可能自带前导空格（分块边界处 det 框略偏），
                        // 合并时先去掉，避免与补的空格叠加成双空格。
                        std::string curText = cur.text;
                        size_t ns = curText.find_first_not_of(' ');
                        curText = (ns == std::string::npos) ? std::string() : curText.substr(ns);
                        bool latin = hasLatin(prev.text) || hasLatin(curText);
                        prev.text += (latin ? " " : "") + curText;
                        int x0 = std::min(prev.x, cur.x);
                        int x1 = std::max(prev.x + prev.w, cur.x + cur.w);
                        int y0 = std::min(prev.y, cur.y);
                        int y1 = std::max(prev.y + prev.h, cur.y + cur.h);
                        prev.x = x0; prev.y = y0;
                        prev.w = x1 - x0; prev.h = y1 - y0;
                        // 置信度取两块均值（近似）
                        prev.confidence = (prev.confidence + cur.confidence) * 0.5;
                        continue;
                    }
                }
                rowOut.push_back(blocks[idx]);
            }
            for (auto& m : rowOut) out.push_back(std::move(m));
        }
        blocks.swap(out);
    }

    // 拼接全部文本块为纯文本：
    //  - 行内相邻块水平间距 <= 0.35*行高 → 无空格直拼（中文）
    //    或补一个空格（西文，块内含字母数字）
    //  - 同段续行：中线距 <= 2.0*行高（段内行距常见 1~2 倍行高）
    //    且垂直投影重叠（段内行几乎同列，段间通常错位）→ 直拼
    //    且上一段不是以换行结尾（即上一块是「新行起点」，禁止续行误拼）
    //  - 否则换行
    std::string fullText() const { return fullTextOf(buildSegmented()); }

    // 返回分段拼接结果（文本 + 每段块索引映射），fullText() 的内部实现。
    // 拼接规则：
    //  - 行内相邻块水平间距 <= 0.35*行高 → 直拼（中文）或补空格（西文）
    //  - 同段续行：中线距 <= 2.0*行高 且垂直投影重叠 且上一段不以换行结尾 → 直拼
    //  - 否则换行（换行符并入下一段的段首，块文本不丢）
    SegmentedText buildSegmented() const {
        SegmentedText out;
        if (blocks.empty()) return out;
        // 每块中线与高度
        std::vector<double> mid(blocks.size()), bh(blocks.size());
        for (size_t i = 0; i < blocks.size(); ++i) {
            mid[i] = blocks[i].y + blocks[i].h * 0.5;
            bh[i] = std::max(1, blocks[i].h);
        }
        // 第一块：无分隔前缀
        out.segs.push_back({blocks[0].text, 0});
        for (size_t i = 1; i < blocks.size(); ++i) {
            const OcrBlock& p = blocks[i - 1];
            const OcrBlock& q = blocks[i];
            double h = std::max(bh[i - 1], bh[i]);
            double dm = std::fabs(mid[i] - mid[i - 1]);
            bool sameRow = dm <= 0.5 * h;
            std::string prefix;                 // 本段前缀（空格或换行）
            if (sameRow) {
                // 同一视觉行：看水平间距
                int gap = q.x - (p.x + p.w);
                if (gap <= 0) {
                    // 负 gap（区间重叠）。轻微重叠 → 直拼；
                    // 但分块检测把一行切成左右两块时，两块中线几乎相同、
                    // 区间却深度交叠（gap 远小于 0，量级接近块宽），
                    // 这种「伪同行」必须换行，否则直拼会粘连重复文字。
                    // 判据：重叠深度超过较大块宽的 1/4 → 视为分块伪同行。
                    int overlapDepth = -(gap);               // >0 表示重叠像素数
                    int bigW = std::max(p.w, q.w);
                    if (overlapDepth > bigW / 4) {
                        prefix = "\n";                       // 分块伪同行：换行
                    } else {
                        prefix.clear();                      // 轻微重叠：直拼
                    }
                } else if (gap > static_cast<int>(0.35 * h)) {
                    prefix = "\n";                           // 大间距：换行后接文本
                } else if (hasLatin(q.text)) {
                    prefix = " ";                            // 西文词间补空格
                }
            } else if (dm <= 2.0 * h) {
                // 同段续行判定（三重条件，防跨行误拼）：
                //  1) 垂直投影重叠：两块 [y, y+h) 区间有交集
                //  2) 上一段不以换行结尾：上一块若是「新行起点」（前一段带 \n），
                //     说明它属于新的一行/段，当前块即使几何上接近也不能续行直拼。
                //     分块检测把一行切成多段后，各段是独立行起点，必须逐行换行。
                //  3) 满足以上两条才直拼，否则换行。
                bool overlapY = std::max(p.y, q.y) < std::min(p.y + p.h, q.y + q.h);
                bool prevLineStart = !out.segs.empty() && out.segs.back().text.find('\n') != std::string::npos;
                prefix = (overlapY && !prevLineStart) ? std::string() : std::string("\n");
            } else {
                prefix = "\n";                               // 段间距大：换段
            }
            out.segs.push_back({prefix + q.text, static_cast<int>(i)});
        }
        return out;
    }

    // 由分段结果拼出纯文本（等价于旧版 fullText()）
    std::string fullTextOf(const SegmentedText& seg) const {
        std::string s;
        for (const auto& g : seg.segs) s += g.text;
        return s;
    }

private:
    // 是否含 ASCII 字母或数字（用于西文词间空格判定）
    static bool hasLatin(const std::string& t) {
        for (unsigned char c : t)
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                return true;
        return false;
    }
};

// 翻译结果
struct TranslateResult {
    bool ok = false;       // 译文（ok=true）
    std::string text;      // 译文（ok=false 时）
    std::string error;     // 错误描述
};

} // namespace ocr_qf