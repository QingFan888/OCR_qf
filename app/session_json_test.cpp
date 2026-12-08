// core/session JSON 序列化测试（P2-6）：
//   用例 1：toJson 失败路径——精简错误 JSON（ok:false + input + error + error_code）。
//   用例 2：toJson 成功路径——完整字段顺序与取值（engine/original_text/blocks/
//           has_confidence/confidence/translated_text/各 ms 字段/timestamp）。
//   用例 3：has_confidence 语义（P1-4）——blocks 置信度全 0 时调用方应视为
//           「无置信度」；本测试验证 toJson 原样输出 has_confidence 字段，
//           且 blocks 的 confidence 按 %.4f 格式化。
//   用例 4：blocksToJson——多块逗号分隔、box 数组格式、文本转义。
//   用例 5：toTranslateJson——纯翻译结果字段。
// 注意：SessionResult 是纯数据结构，序列化无副作用，可直接构造断言。
#include "core/session.hpp"

#include <cstdio>
#include <string>

static int g_fail = 0;
static void check(bool cond, const char* what) {
    printf("[%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_fail;
}
static void checkHas(const std::string& s, const std::string& sub, const char* what) {
    bool ok = (s.find(sub) != std::string::npos);
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("       missing: %s\n", sub.c_str());
        printf("       in: %s\n", s.c_str());
        ++g_fail;
    }
}

int main() {
    printf("=== session (toJson/blocksToJson/toTranslateJson) test ===\n");

    // ── 用例 1：失败路径 ──
    {
        ocr_qf::SessionResult r;
        r.ok = false;
        r.input = "image";
        r.error = "OCR 引擎启动失败 (onnx)";
        r.error_code = 4;
        std::string j = ocr_qf::toJson(r);
        checkHas(j, "\"ok\":false", "case1a: ok=false");
        checkHas(j, "\"error_code\":4", "case1b: error_code=4");
        checkHas(j, "\"input\":\"image\"", "case1c: input field");
        // jsonEscape 只转义 <0x20 控制字符，中文 UTF-8 字节原样保留
        checkHas(j, "OCR 引擎启动失败", "case1d: error text preserved (UTF-8 passthrough)");
        // 失败路径不应含成功字段
        check(j.find("\"blocks\"") == std::string::npos, "case1e: no blocks on failure");
    }

    // ── 用例 2：成功路径字段 ──
    {
        ocr_qf::SessionResult r;
        r.ok = true;
        r.input = "image";
        r.engine = "onnx";
        r.translate_backend = "mymemory";
        r.original_text = "hello";
        r.has_confidence = true;
        r.confidence = 0.9123;
        r.translated_text = "你好";
        r.translation_ok = true;
        r.engine_start_ms = 12.5;
        r.ocr_ms = 100.0;
        r.translate_ms = 50.0;
        r.total_ms = 162.5;
        r.timestamp = "2026-12-08T12:00:00";
        std::string j = ocr_qf::toJson(r);
        checkHas(j, "\"ok\":true", "case2a: ok=true");
        checkHas(j, "\"engine\":\"onnx\"", "case2b: engine");
        checkHas(j, "\"translate_backend\":\"mymemory\"", "case2c: backend");
        checkHas(j, "\"original_text\":\"hello\"", "case2d: original_text");
        checkHas(j, "\"has_confidence\":true", "case2e: has_confidence=true");
        checkHas(j, "\"confidence\":0.9123", "case2f: confidence %.4f");
        checkHas(j, "\"translated_text\"", "case2g: translated_text present");
        checkHas(j, "\"translation_ok\":true", "case2h: translation_ok");
        checkHas(j, "\"engine_start_ms\":12.5", "case2i: engine_start_ms");
        checkHas(j, "\"ocr_ms\":100", "case2j: ocr_ms");
        checkHas(j, "\"translate_ms\":50", "case2k: translate_ms");
        checkHas(j, "\"total_ms\":162.5", "case2l: total_ms");
        checkHas(j, "\"timestamp\":\"2026-12-08T12:00:00\"", "case2m: timestamp");
    }

    // ── 用例 3：has_confidence=false（AI 引擎无置信度语义，P1-4）──
    {
        ocr_qf::SessionResult r;
        r.ok = true;
        r.input = "image";
        r.engine = "ai";
        r.has_confidence = false;
        r.confidence = 0.0;
        std::string j = ocr_qf::toJson(r);
        checkHas(j, "\"has_confidence\":false", "case3a: has_confidence=false");
        checkHas(j, "\"confidence\":0", "case3b: confidence=0");
    }

    // ── 用例 4：blocksToJson ──
    {
        std::vector<ocr_qf::OcrBlock> blocks;
        ocr_qf::OcrBlock b1;
        b1.text = "line1";
        b1.confidence = 0.85;
        b1.x = 1; b1.y = 2; b1.w = 30; b1.h = 40;
        ocr_qf::OcrBlock b2;
        b2.text = "line\"2";   // 含引号，验证转义
        b2.confidence = 0.5;
        b2.x = 5; b2.y = 6; b2.w = 70; b2.h = 80;
        blocks.push_back(b1);
        blocks.push_back(b2);
        std::string j = ocr_qf::blocksToJson(blocks);
        checkHas(j, "\"text\":\"line1\"", "case4a: first block text");
        checkHas(j, "\"confidence\":0.8500", "case4b: first block confidence %.4f");
        checkHas(j, "\"box\":[1,2,30,40]", "case4c: first block box");
        checkHas(j, "\"text\":\"line\\\"2\"", "case4d: quote escaped in text");
        checkHas(j, "\"box\":[5,6,70,80]", "case4e: second block box");
        // 两块之间应有逗号分隔（}{ 之间）
        check(j.find("},{") != std::string::npos, "case4f: comma between blocks");
    }
    {
        // 空 blocks → []
        check(ocr_qf::blocksToJson({}) == "[]", "case4g: empty blocks -> []");
    }

    // ── 用例 5：toTranslateJson ──
    {
        ocr_qf::SessionResult r;
        r.ok = true;
        r.translate_backend = "onlineapi";
        r.original_text = "abc";
        r.translated_text = "xyz";
        r.source_lang = "en";
        r.target_lang = "zh";
        r.translate_ms = 33.0;
        std::string j = ocr_qf::toTranslateJson(r);
        checkHas(j, "\"ok\":true", "case5a: ok");
        checkHas(j, "\"backend\":\"onlineapi\"", "case5b: backend");
        checkHas(j, "\"original_text\":\"abc\"", "case5c: original_text");
        checkHas(j, "\"translated_text\":\"xyz\"", "case5d: translated_text");
        checkHas(j, "\"source_lang\":\"en\"", "case5e: source_lang");
        checkHas(j, "\"target_lang\":\"zh\"", "case5f: target_lang");
        checkHas(j, "\"translate_ms\":33", "case5g: translate_ms");
    }

    printf("=== %s (%d failures) ===\n", g_fail == 0 ? "ALL PASS" : "FAILURES", g_fail);
    return g_fail == 0 ? 0 : 1;
}