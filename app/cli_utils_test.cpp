// core/cli_utils 纯逻辑测试（P2-6）：
//   用例 1：jsonEscape 转义 \、"、控制字符（\n \r \t \b \f）与常规 ASCII。
//   用例 2：jsonStr 带外层引号，且内容与 jsonEscape 一致。
//   用例 3：jsonArr 拼接（空 / 单元素 / 多元素逗号分隔）。
//   用例 4：resolvePath 绝对路径原样、相对路径拼 base、空值处理。
// 注意：所有输入用显式字节构造，避免 MSVC 源文件编码干扰；
// 断言输出用精确字符串比较（转义结果必须逐字符确定）。
#include "core/cli_utils.hpp"

#include <cstdio>
#include <string>

static int g_fail = 0;
static void check(bool cond, const char* what) {
    printf("[%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_fail;
}
[[maybe_unused]] static void checkUnused() { check(true, "noop"); }
static void checkEq(const std::string& got, const std::string& want, const char* what) {
    bool ok = (got == want);
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("       got:  %s\n", got.c_str());
        printf("       want: %s\n", want.c_str());
        ++g_fail;
    }
}

int main() {
    printf("=== cli_utils (jsonEscape/jsonStr/jsonArr/resolvePath) test ===\n");

    // ── 用例 1：jsonEscape 基础转义 ──
    {
        // 普通 ASCII 原样
        checkEq(ocr_qf::cli::jsonEscape("hello"), "hello", "case1a: plain ASCII unchanged");
    }
    {
        // 反斜杠 → 双反斜杠
        checkEq(ocr_qf::cli::jsonEscape("a\\b"), "a\\\\b", "case1b: backslash doubled");
    }
    {
        // 双引号 → \"
        checkEq(ocr_qf::cli::jsonEscape("say \"hi\""), "say \\\"hi\\\"", "case1c: quote escaped");
    }
    {
        // 控制字符：\n \r \t 有短转义；\b \f 及其他 0x00~0x1F 走 \u00XX
        checkEq(ocr_qf::cli::jsonEscape("a\nb"), "a\\nb", "case1d: newline escaped");
        checkEq(ocr_qf::cli::jsonEscape("a\rb"), "a\\rb", "case1e: CR escaped");
        checkEq(ocr_qf::cli::jsonEscape("a\tb"), "a\\tb", "case1f: tab escaped");
        checkEq(ocr_qf::cli::jsonEscape("a\bb"), "a\\u0008b", "case1g: backspace -> \\u0008");
        checkEq(ocr_qf::cli::jsonEscape("a\fb"), "a\\u000cb", "case1h: formfeed -> \\u000c");
    }
    {
        // 其他控制字符（0x00~0x1F 中未短转义的）→ \u00XX
        unsigned char in[] = { 'a', 0x01, 'b' };
        checkEq(ocr_qf::cli::jsonEscape(std::string((const char*)in, 3)),
                "a\\u0001b", "case1i: ctrl 0x01 -> \\u0001");
    }
    {
        // 组合：引号 + 反斜杠 + 换行同时出现
        checkEq(ocr_qf::cli::jsonEscape("x\"\\\nz"),
                "x\\\"\\\\\\nz", "case1j: mixed quote/backslash/newline");
    }

    // ── 用例 2：jsonStr 带引号 ──
    {
        checkEq(ocr_qf::cli::jsonStr("hi"), "\"hi\"", "case2a: quoted plain");
        checkEq(ocr_qf::cli::jsonStr("a\nb"), "\"a\\nb\"", "case2b: quoted with newline");
        checkEq(ocr_qf::cli::jsonStr(""), "\"\"", "case2c: empty string -> \"\"");
    }

    // ── 用例 3：jsonArr ──
    {
        checkEq(ocr_qf::cli::jsonArr(""), "[]", "case3a: empty array");
        checkEq(ocr_qf::cli::jsonArr("1"), "[1]", "case3b: single element");
        checkEq(ocr_qf::cli::jsonArr("1,2,3"), "[1,2,3]", "case3c: multi elements");
    }

    // ── 用例 4：resolvePath ──
    {
        // 绝对路径（盘符）原样返回
        checkEq(ocr_qf::cli::resolvePath("C:\\base\\", "D:\\other\\x.dll"),
                "D:\\other\\x.dll", "case4a: absolute drive path unchanged");
        // UNC 路径原样返回
        checkEq(ocr_qf::cli::resolvePath("C:\\base\\", "\\\\server\\share\\x.dll"),
                "\\\\server\\share\\x.dll", "case4b: UNC path unchanged");
        // 相对路径拼 base
        checkEq(ocr_qf::cli::resolvePath("C:\\base\\", "models\\det.onnx"),
                "C:\\base\\models\\det.onnx", "case4c: relative path joined");
        // 空值原样返回
        checkEq(ocr_qf::cli::resolvePath("C:\\base\\", ""), "", "case4d: empty unchanged");
    }

    printf("=== %s (%d failures) ===\n", g_fail == 0 ? "ALL PASS" : "FAILURES", g_fail);
    return g_fail == 0 ? 0 : 1;
}