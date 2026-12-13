// tests/unit/ctc_decode_test.cpp
// CTC 解码纯逻辑单元测试：ctcDecodeProbs（core/ctc_decode.hpp）。
// 不依赖 ONNX Runtime 与 OpenCV，可独立构建运行。
//
// 注意（本项目编码坑的教训）：期望值一律用显式 ASCII/数字构造，
// 断言标签用英文，避免 MSVC 源文件编码（GBK/UTF-8）差异干扰。
#include "core/ctc_decode.hpp"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace ocr_qf;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

// 测试用字典：dictSize=4，列 1..4 → 'a'..'d'，列 5 = 空格，列 0 = blank。
static const int kDS = 4;
static std::string testChar(int idx) {
    if (idx >= 1 && idx <= kDS) return std::string(1, char('a' + idx - 1));
    if (idx == kDS + 1) return " ";
    return "";
}

// 构造一行概率：默认全 0，然后对指定列置 1.0（其余列保持 0）。
static std::vector<float> mkRow(int dictSize, int col) {
    std::vector<float> row(dictSize + 2, 0.0f);
    row[col] = 1.0f;
    return row;
}

// 把多行拼接为 probs 缓冲。
static std::vector<float> mkProbs(const std::vector<std::vector<float>>& rows) {
    std::vector<float> buf;
    for (const auto& r : rows)
        buf.insert(buf.end(), r.begin(), r.end());
    return buf;
}

int main() {
    // case1: t=0 → 空文本、置信度 0
    {
        auto r = ctcDecodeProbs(nullptr, 0, kDS, testChar);
        check(r.text.empty() && r.confidence == 0.0, "case1: t=0 -> empty");
    }

    // case2: 全 blank（每行只有列 0 置 1）→ 空文本
    {
        auto buf = mkProbs({mkRow(kDS, 0), mkRow(kDS, 0), mkRow(kDS, 0)});
        auto r = ctcDecodeProbs(buf.data(), 3, kDS, testChar);
        check(r.text.empty() && r.confidence == 0.0, "case2: all blank -> empty");
    }

    // case3: 单字符
    {
        auto buf = mkProbs({mkRow(kDS, 1)});   // 'a'
        auto r = ctcDecodeProbs(buf.data(), 1, kDS, testChar);
        check(r.text == "a" && r.confidence > 0.99, "case3: single char");
    }

    // case4: 无 blank 分隔的同列连续步合并（a a a → "a"）。
    //        这是 CTC 路径展开的定义要求：同一字符跨多帧只算一次。
    {
        auto buf = mkProbs({mkRow(kDS, 1), mkRow(kDS, 1), mkRow(kDS, 1)});
        auto r = ctcDecodeProbs(buf.data(), 3, kDS, testChar);
        check(r.text == "a", "case4: consecutive same-col steps merged");
    }

    // case5: blank 重置 last_idx（a a blank a a → "aa"）。
    //        这是 2026-12-08 的修复点：此前 blank 不重置 prev，导致
    //        "aa" 被误吞成 "a"。PP-OCR 官方 CTCDecoder 行为即为此。
    {
        auto buf = mkProbs({mkRow(kDS, 1), mkRow(kDS, 1), mkRow(kDS, 0),
                            mkRow(kDS, 1), mkRow(kDS, 1)});
        auto r = ctcDecodeProbs(buf.data(), 5, kDS, testChar);
        check(r.text == "aa", "case5: blank resets last_idx -> 'aa'");
    }

    // case6: 多字符序列 "ab"
    {
        auto buf = mkProbs({mkRow(kDS, 1), mkRow(kDS, 2)});
        auto r = ctcDecodeProbs(buf.data(), 2, kDS, testChar);
        check(r.text == "ab", "case6: sequence ab");
    }

    // case7: blank 穿插（blank a blank b blank → "ab"）
    {
        auto buf = mkProbs({mkRow(kDS, 0), mkRow(kDS, 1), mkRow(kDS, 0),
                            mkRow(kDS, 2), mkRow(kDS, 0)});
        auto r = ctcDecodeProbs(buf.data(), 5, kDS, testChar);
        check(r.text == "ab", "case7: blanks interspersed");
    }

    // case8: 空格列（dictSize+1）
    {
        auto buf = mkProbs({mkRow(kDS, 1), mkRow(kDS, kDS + 1), mkRow(kDS, 2)});
        auto r = ctcDecodeProbs(buf.data(), 3, kDS, testChar);
        check(r.text == "a b", "case8: space column mapped");
    }

    // case9: 置信度 = 选中概率均值
    {
        // 行1：列 1 = 0.8（argmax，其余 0.2 均分不影响）
        // 行2：列 2 = 0.6
        // 期望均值 (0.8 + 0.6)/2 = 0.7
        std::vector<float> r1(kDS + 2, 0.2f); r1[1] = 0.8f;
        std::vector<float> r2(kDS + 2, 0.2f); r2[2] = 0.6f;
        auto buf = mkProbs({r1, r2});
        auto r = ctcDecodeProbs(buf.data(), 2, kDS, testChar);
        check(r.text == "ab" && std::abs(r.confidence - 0.7) < 1e-6,
              "case9: confidence = mean of selected probs");
    }

    // case10: 并列 argmax 取最小列号（严格 > 比较）
    {
        std::vector<float> row(kDS + 2, 0.0f);
        row[2] = 0.5f; row[3] = 0.5f;   // 列 2 与 3 并列
        auto buf = mkProbs({row});
        auto r = ctcDecodeProbs(buf.data(), 1, kDS, testChar);
        check(r.text == "b", "case10: tie -> smallest column index");
    }

    // case11: blank 与字符并列时 blank 胜出（列 0 也是 0.5，但严格 > 使列 0 保持）
    {
        std::vector<float> row(kDS + 2, 0.0f);
        row[0] = 0.5f; row[1] = 0.5f;   // blank 与 'a' 并列，bestv 初始 row[0]
        auto buf = mkProbs({row});
        auto r = ctcDecodeProbs(buf.data(), 1, kDS, testChar);
        check(r.text.empty(), "case11: blank wins tie (init bestv=row[0])");
    }

    // case12: 长序列（50 组「a + blank」交替 → "a"*50）。
    //         修复前该序列会被全部合并成单个 "a"，此处锁定修复后语义。
    {
        std::vector<std::vector<float>> rows;
        for (int i = 0; i < 50; ++i) {
            rows.push_back(mkRow(kDS, 1));   // 'a'
            rows.push_back(mkRow(kDS, 0));   // blank（重置 last_idx）
        }
        auto buf = mkProbs(rows);
        auto r = ctcDecodeProbs(buf.data(), 100, kDS, testChar);
        check(r.text == std::string(50, 'a'),
              "case12: 50x(a+blank) -> 50 'a'");
    }

    // case13: 置信度只统计保留字符（blank 步不计入）
    {
        // 行1：列 1 = 0.9；行2：全 0（argmax 落列 0 = blank）
        std::vector<float> r1(kDS + 2, 0.0f); r1[1] = 0.9f;
        std::vector<float> r2(kDS + 2, 0.0f);
        auto buf = mkProbs({r1, r2});
        auto r = ctcDecodeProbs(buf.data(), 2, kDS, testChar);
        check(r.text == "a" && std::abs(r.confidence - 0.9) < 1e-6,
              "case13: confidence excludes blank steps");
    }

    // case14: 字典大小参数化（dictSize=1 的小字典）
    {
        auto mapper = [](int idx) {
            if (idx == 1) return std::string("x");
            if (idx == 2) return std::string(" ");
            return std::string();
        };
        auto buf = mkProbs({mkRow(1, 1), mkRow(1, 1), mkRow(1, 2)});
        auto r = ctcDecodeProbs(buf.data(), 3, 1, mapper);
        check(r.text == "x ", "case14: dictSize parameterized (x + space)");
    }

    // case15: 真实回归场景——"888" 三个 8（每字符后跟 blank 帧）。
    //         修复前只输出 "8"（blank 不重置 prev 导致全部合并）。
    //         列号用字典中 '8' 的实际位置无关，这里用 testChar 的列 1 代表
    //         「同一个字符」，重点验证重复次数不被吞。
    {
        std::vector<std::vector<float>> rows;
        for (int i = 0; i < 3; ++i) {
            rows.push_back(mkRow(kDS, 1));   // '8'（此处以列 1 代表）
            rows.push_back(mkRow(kDS, 0));   // blank
        }
        auto buf = mkProbs(rows);
        auto r = ctcDecodeProbs(buf.data(), 6, kDS, testChar);
        check(r.text == "aaa", "case15: 3x(x+blank) -> 3 chars (888 regression)");
    }

    // case16: 真实回归场景——"777777" 六个 7（字符帧 + blank 帧交替）。
    {
        std::vector<std::vector<float>> rows;
        for (int i = 0; i < 6; ++i) {
            rows.push_back(mkRow(kDS, 1));
            rows.push_back(mkRow(kDS, 0));
        }
        auto buf = mkProbs(rows);
        auto r = ctcDecodeProbs(buf.data(), 12, kDS, testChar);
        check(r.text == std::string(6, 'a'),
              "case16: 6x(x+blank) -> 6 chars (777777 regression)");
    }

    // case17: 混合串——"QingFan888" 形态（前段各字符不同，末尾三个同字符）。
    //         验证修复后既保留不同字符序列，也保留末尾被 blank 分隔的重复字符。
    {
        // 用列 1..4 = a..d 模拟 6 个字符帧：a b c d d d，每帧后跟 blank。
        // 末尾三个 d 各有 blank 分隔 → 三个独立 d，故期望 "abcddd"（6 字符）
        std::vector<std::vector<float>> rows;
        const int cols[] = { 1, 2, 3, 4, 4, 4 };
        for (int i = 0; i < 6; ++i) {
            rows.push_back(mkRow(kDS, cols[i]));
            rows.push_back(mkRow(kDS, 0));
        }
        auto buf = mkProbs(rows);
        auto r = ctcDecodeProbs(buf.data(), 12, kDS, testChar);
        check(r.text == "abcddd", "case17: abc + blank-separated ddd -> 'abcddd'");
    }

    // case18: 无 blank 的直接重复仍合并（"aaaa" 四帧同列 → "a"）。
    //         确保修复没有把 is_remove_duplicate 语义一并破坏。
    {
        auto buf = mkProbs({mkRow(kDS, 1), mkRow(kDS, 1),
                            mkRow(kDS, 1), mkRow(kDS, 1)});
        auto r = ctcDecodeProbs(buf.data(), 4, kDS, testChar);
        check(r.text == "a", "case18: 4 consecutive same-col -> single 'a'");
    }

    std::printf("\n%s (%d failures)\n", g_fail == 0 ? "ALL PASS" : "FAILURES", g_fail);
    return g_fail == 0 ? 0 : 1;
}