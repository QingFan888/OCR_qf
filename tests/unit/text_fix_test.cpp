// l/1 混淆检测测试（纯逻辑）：
//   用例 1：字母间 '1'（fu1Text 等）→ 标记疑似混淆（true）。
//   用例 2：独立数字 / 版本号 / 中文里的 '1' → 不触发（false）。
//   用例 3：首尾 '1'（无相邻字母）→ 不触发（false）。
// 注意：所有输入用显式 ASCII/UTF-8 字节构造，避免 MSVC 源文件编码干扰。
#include "core/text_fix.hpp"

#include <cstdio>
#include <string>

static int g_fail = 0;
static void check(bool cond, const char* what) {
    printf("[%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_fail;
}

static std::string S(const unsigned char* b, size_t n) {
    return std::string((const char*)b, n);
}

int main() {
    printf("=== text_fix (l/1 detection) test ===\n");

    // 用例 1：字母间 '1' → 疑似混淆（true）
    {
        unsigned char in[] = { 'f','u','1','T','e','x','t' };            // fu1Text
        check(ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case1a: fu1Text flagged");
    }
    {
        unsigned char in[] = { 'r','e','c','o','1','g','n','i','z','e' }; // reco1gnize
        check(ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case1b: reco1gnize flagged");
    }
    {
        unsigned char in[] = { 'a','1','b' };                            // a1b
        check(ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case1c: a1b flagged");
    }

    // 用例 2：不应触发
    {
        unsigned char in[] = { '1' };                                    // 独立 1
        check(!ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case2a: standalone 1 not flagged");
    }
    {
        unsigned char in[] = { 'v','1','.','0' };                       // v1.0
        check(!ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case2b: version v1.0 not flagged");
    }
    {
        unsigned char in[] = { '4','2',' ','1',' ','5' };               // "42 1 5"
        check(!ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case2c: digits 42 1 5 not flagged");
    }
    {
        // 中文「共 1 个」：'1' 两侧是 UTF-8 多字节（非 ASCII 字母），不触发
        unsigned char in[] = { 0xE5,0x85,0xB1,' ','1',' ',0xE4,0xB8,0xAA };
        check(!ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case2d: Chinese-context 1 not flagged");
    }

    // 用例 3：首尾 '1' 不触发
    {
        unsigned char in[] = { '1','a','b','c' };                       // 1abc
        check(!ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case3a: leading 1 not flagged");
    }
    {
        unsigned char in[] = { 'a','b','c','1' };                       // abc1
        check(!ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case3b: trailing 1 not flagged");
    }

    // 用例 4：混合文本——含字母间 '1' 即触发
    {
        unsigned char in[] = { 'r','e','a','d','1','b','l','e',' ','t','e','x','t' }; // read1ble text
        check(ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case4: mixed text with letter-1 flagged");
    }
    {
        // 纯正常文本（无字母间 1）不触发
        unsigned char in[] = { 'h','e','l','l','o',' ','w','o','r','l','d' }; // hello world
        check(!ocr_qf::looksLikeOneForEll(S(in, sizeof(in))), "case5: clean text not flagged");
    }

    printf("=== %d failure(s) ===\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}