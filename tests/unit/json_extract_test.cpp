// tests/unit/json_extract_test.cpp
// core/json_extract 的单元测试（M1，2026-12-08）：验证从四处引擎重复实现
// 收敛后的单一提取逻辑，语义与旧实现（ai/translators/tiny/paddle）一致。
//
// 验证目标：
//   1. jsonExtractString：键匹配、转义还原（\n \t \r \uXXXX）、空白跳过、
//      键不存在/值非字符串时返回空；
//   2. jsonExtractNumber：无引号数字、引号包裹数字（MyMemory 形式）、
//      键不存在/无数字时返回 -1；
//   3. jsonExtractArray：数组原文提取（含嵌套方括号配对）、键不存在返回空；
//   4. jsonParseBlocks：text/score/box 提取、外接矩形、缺失字段回落。
//
// 注意：断言标签用英文，避免 MSVC 源文件编码差异干扰。
#include "core/json_extract.hpp"
#include <cmath>
#include <cstdio>
#include <string>

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);

    // ── 用例 1：jsonExtractString 基本提取 ──
    {
        check(ocr_qf::jsonExtractString("{\"content\":\"hello\"}", "content") == "hello",
              "case1: basic string extraction");
        check(ocr_qf::jsonExtractString("{\"text\":\"abc\",\"score\":0.9}", "text") == "abc",
              "case1b: first key wins");
        check(ocr_qf::jsonExtractString("{\"a\":\"x\",\"b\":\"y\"}", "b") == "y",
              "case1c: second key");
        check(ocr_qf::jsonExtractString("{\"content\":123}", "content") == "",
              "case1d: non-string value -> empty");
        check(ocr_qf::jsonExtractString("{\"other\":\"v\"}", "content") == "",
              "case1e: missing key -> empty");
        check(ocr_qf::jsonExtractString("{}", "content") == "",
              "case1f: empty object -> empty");
        check(ocr_qf::jsonExtractString("", "content") == "",
              "case1g: empty input -> empty");
    }

    // ── 用例 2：jsonExtractString 空白跳过（键冒号后空格/tab）──
    {
        check(ocr_qf::jsonExtractString("{\"content\": \"spaced\"}", "content") == "spaced",
              "case2: space after colon skipped");
        check(ocr_qf::jsonExtractString("{\"content\":\t\"tabbed\"}", "content") == "tabbed",
              "case2b: tab after colon skipped");
        check(ocr_qf::jsonExtractString("{\"content\":  \"multi\"}", "content") == "multi",
              "case2c: multiple spaces skipped");
    }

    // ── 用例 3：jsonExtractString 转义还原 ──
    {
        check(ocr_qf::jsonExtractString("{\"t\":\"a\\nb\"}", "t") == "a\nb",
              "case3: \\n -> newline");
        check(ocr_qf::jsonExtractString("{\"t\":\"a\\tb\"}", "t") == "a\tb",
              "case3b: \\t -> tab");
        check(ocr_qf::jsonExtractString("{\"t\":\"a\\rb\"}", "t") == "a\rb",
              "case3c: \\r -> CR");
        check(ocr_qf::jsonExtractString("{\"t\":\"a\\\\b\"}", "t") == "a\\b",
              "case3d: \\\\ -> backslash");
        check(ocr_qf::jsonExtractString("{\"t\":\"a\\\"b\"}", "t") == "a\"b",
              "case3e: \\\" -> quote");
        check(ocr_qf::jsonExtractString("{\"t\":\"a\\xb\"}", "t") == "axb",
              "case3f: unknown escape -> literal char");
    }

    // ── 用例 4：jsonExtractString \uXXXX（UTF-8 输出）──
    {
        // \u4f60 = 你（U+4F60），UTF-8 为 E4 BD A0
        check(ocr_qf::jsonExtractString("{\"t\":\"\\u4f60\\u597d\"}", "t") == "\xe4\xbd\xa0\xe5\xa5\xbd",
              "case4: \\uXXXX -> UTF-8 (nihao)");
        // \u0041 = 'A'
        check(ocr_qf::jsonExtractString("{\"t\":\"\\u0041\"}", "t") == "A",
              "case4b: \\u0041 -> A");
        // 混合：中文 + ASCII（用相邻字符串字面量拆分，避免 \u4f60b / \xa0b
        // 被 MSVC 当成超出范围的十六进制转义序列）
        check(ocr_qf::jsonExtractString("{\"t\":\"a\\u4f60" "b\"}", "t") == "a\xe4\xbd\xa0" "b",
              "case4c: mixed ascii + \\uXXXX");
    }

    // ── 用例 5：jsonExtractNumber 无引号数字 ──
    {
        check(ocr_qf::jsonExtractNumber("{\"code\":100}", "code") == 100,
              "case5: plain integer");
        check(ocr_qf::jsonExtractNumber("{\"code\": 200}", "code") == 200,
              "case5b: space skipped");
        check(ocr_qf::jsonExtractNumber("{\"code\":\t403}", "code") == 403,
              "case5c: tab skipped");
        check(ocr_qf::jsonExtractNumber("{\"code\":0}", "code") == 0,
              "case5d: zero");
    }

    // ── 用例 6：jsonExtractNumber 引号包裹数字（MyMemory 形式）──
    {
        check(ocr_qf::jsonExtractNumber("{\"responseStatus\":\"403\"}", "responseStatus") == 403,
              "case6: quoted number");
        check(ocr_qf::jsonExtractNumber("{\"responseStatus\": \"429\"}", "responseStatus") == 429,
              "case6b: quoted with space");
        check(ocr_qf::jsonExtractNumber("{\"responseStatus\":\"200\"}", "responseStatus") == 200,
              "case6c: quoted 200");
    }

    // ── 用例 7：jsonExtractNumber 缺失/非法 ──
    {
        check(ocr_qf::jsonExtractNumber("{\"other\":1}", "code") == -1,
              "case7: missing key -> -1");
        check(ocr_qf::jsonExtractNumber("{\"code\":\"abc\"}", "code") == -1,
              "case7b: non-digit -> -1");
        check(ocr_qf::jsonExtractNumber("{\"code\":null}", "code") == -1,
              "case7c: null -> -1");
        check(ocr_qf::jsonExtractNumber("{}", "code") == -1,
              "case7d: empty object -> -1");
    }

    // ── 用例 8：jsonExtractArray 数组原文提取 ──
    {
        check(ocr_qf::jsonExtractArray("{\"data\":[1,2,3]}", "data") == "[1,2,3]",
              "case8: simple array");
        check(ocr_qf::jsonExtractArray("{\"data\":[{\"a\":1},{\"b\":2}]}", "data") == "[{\"a\":1},{\"b\":2}]",
              "case8b: array of objects");
        // 嵌套方括号配对
        check(ocr_qf::jsonExtractArray("{\"data\":[[1,2],[3,4]]}", "data") == "[[1,2],[3,4]]",
              "case8c: nested arrays");
        check(ocr_qf::jsonExtractArray("{\"data\": []}", "data") == "[]",
              "case8d: empty array");
        check(ocr_qf::jsonExtractArray("{\"other\":1}", "data") == "",
              "case8e: missing key -> empty");
        check(ocr_qf::jsonExtractArray("{}", "data") == "",
              "case8f: empty object -> empty");
    }

    // ── 用例 9：jsonParseBlocks 完整块解析（PaddleOCR 协议）──
    {
        const std::string arr = "[{\"text\":\"hello\",\"score\":0.95,\"box\":[[10,20],[50,20],[50,40],[10,40]]},"
                                "{\"text\":\"world\",\"score\":0.8,\"box\":[[5,5],[15,5],[15,15],[5,15]]}]";
        auto blocks = ocr_qf::jsonParseBlocks(arr);
        check(blocks.size() == 2, "case9: two blocks parsed");
        if (blocks.size() == 2) {
            check(blocks[0].text == "hello", "case9b: block0 text");
            check(std::fabs(blocks[0].confidence - 0.95) < 1e-9, "case9c: block0 score");
            check(blocks[0].x == 10 && blocks[0].y == 20 && blocks[0].w == 40 && blocks[0].h == 20,
                  "case9d: block0 bbox");
            check(blocks[1].text == "world", "case9e: block1 text");
            check(std::fabs(blocks[1].confidence - 0.8) < 1e-9, "case9f: block1 score");
            check(blocks[1].x == 5 && blocks[1].y == 5 && blocks[1].w == 10 && blocks[1].h == 10,
                  "case9g: block1 bbox");
        }
    }

    // ── 用例 10：jsonParseBlocks 缺失字段回落 ──
    {
        auto blocks = ocr_qf::jsonParseBlocks("[{\"text\":\"only\"}]");
        check(blocks.size() == 1 && blocks[0].text == "only", "case10: text only");
        if (!blocks.empty()) {
            check(blocks[0].confidence == 0.0, "case10b: missing score -> 0.0");
            check(blocks[0].x == 0 && blocks[0].y == 0 && blocks[0].w == 0 && blocks[0].h == 0,
                  "case10c: missing box -> all zero");
        }
        // 空数组
        check(ocr_qf::jsonParseBlocks("[]").empty(), "case10d: empty array -> no blocks");
        // 非法输入（无花括号）
        check(ocr_qf::jsonParseBlocks("garbage").empty(), "case10e: garbage -> no blocks");
    }

    // ── 用例 11：jsonParseBlocks 含转义文本 ──
    {
        auto blocks = ocr_qf::jsonParseBlocks("[{\"text\":\"a\\nb\",\"score\":0.5}]");
        check(blocks.size() == 1 && blocks[0].text == "a\nb", "case11: escaped text in block");
    }

    // ── 用例 12：jsonParseBlocks 非矩形 box（取外接矩形）──
    {
        // box 点非顺序排列，验证 min/max 外接矩形
        auto blocks = ocr_qf::jsonParseBlocks("[{\"text\":\"t\",\"box\":[[30,40],[10,20],[50,60]]}]");
        check(blocks.size() == 1, "case12: unsorted box parsed");
        if (!blocks.empty()) {
            check(blocks[0].x == 10 && blocks[0].y == 20, "case12b: min corner");
            check(blocks[0].w == 40 && blocks[0].h == 40, "case12c: extent (50-10, 60-20)");
        }
    }

    std::printf("\n=== %d failure(s) ===\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}