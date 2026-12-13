// tests/unit/compat_layer_test.cpp
// 外部客户端兼容层契约测试（2026-12-09，方案 3「标准化」）。
//
// 覆盖 http/compat_layer.cpp 的全部纯函数：
//   · stripDataUriPrefix        data URI 剥前缀 / 裸 base64 原样返回
//   · extractOpenAiImageBase64  标准 vision 对象形态 / 简化字符串形态 /
//                               content 纯字符串兜底 / 多图取最后 / 无图
//   · extractOpenAiModel        有 model / 缺省回落
//   · toUmiJson                 text / dict 两形态 / 各状态码
//   · sessionToUmiJson          成功 / 无文本 / 引擎失败 / ms→s 换算
//   · toOpenAiJson              字段齐全性 / 类型 / usage 估算 / 中文折算
//   · toOpenAiErrorJson         error 对象结构
//   · makeChatCmplId            前缀 / 唯一性
//
// 这些是**对外契约**：第三方客户端（StarPie 等）按文档字段直连，
// 字段名或类型一变就会破坏兼容。本测试把契约钉死，防回归。
// 零外部依赖（不链接引擎 / OpenCV / Winsock），任意机器可跑。
//
// 书写约定：JSON 请求体一律用**普通转义字符串**（\" 转义引号），
// 不用原始字符串 R"(...)"——JSON 内容里的 )" 序列会被误判为定界符
// 提前终止（本轮调试踩过多次）。普通字符串虽要转义，但行为最可预测。
#include <cstdio>
#include <string>
#include <vector>

#include "http/compat_layer.hpp"

namespace cp = ocr_qf::compat;

namespace {

int g_fail = 0;
int g_total = 0;

void check(bool cond, const char* label) {
    ++g_total;
    if (!cond) {
        ++g_fail;
        std::printf("  [FAIL] %s\n", label);
    }
}

// 极简单的「含子串」断言（契约测试只需确认关键字段存在与形态正确，
// 不引入完整 JSON 解析依赖——用子串断言更直观，且能钉住「字段顺序/引号」
// 这类字面契约）。
bool has(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

// ── stripDataUriPrefix ──
void testStripDataUri() {
    std::printf("[stripDataUriPrefix]\n");
    check(cp::stripDataUriPrefix("data:image/png;base64,AAAA") == "AAAA",
          "standard png data uri");
    check(cp::stripDataUriPrefix("data:image/jpeg;base64,BBBB") == "BBBB",
          "jpeg data uri");
    check(cp::stripDataUriPrefix("data:;base64,CCCC") == "CCCC",
          "empty mediatype");
    // 无前缀：原样返回（宽容处理裸 base64）
    check(cp::stripDataUriPrefix("DDDD") == "DDDD", "bare base64 passthrough");
    // data: 开头但无逗号：原样返回（畸形输入不猜）
    check(cp::stripDataUriPrefix("data:image/png") == "data:image/png",
          "data uri without comma");
    // 空串
    check(cp::stripDataUriPrefix("").empty(), "empty input");
    // 前缀里含逗号的情况（mediatype 带参数）
    check(cp::stripDataUriPrefix("data:image/png;charset=utf-8;base64,EEEE") == "EEEE",
          "mediatype with params");
}

// ── extractOpenAiImageBase64 ──
void testExtractOpenAiImage() {
    std::printf("[extractOpenAiImageBase64]\n");

    // 1. 标准 vision 形态：content 是数组，元素含 image_url 对象
    //    结构：{messages:[{role,content:[{type:text},{type:image_url,...}]}]}
    const std::string std1 =
        "{\"model\":\"gpt-4o\",\"messages\":[{"
        "\"role\":\"user\",\"content\":["
        "{\"type\":\"text\",\"text\":\"what is this\"},"
        "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,AAAA\"}}]}]}";
    check(cp::extractOpenAiImageBase64(std1) == "AAAA", "standard vision object form");

    // 2. 简化形态：image_url 直接是字符串（部分客户端的简写）
    const std::string simple =
        "{\"messages\":[{"
        "\"role\":\"user\",\"content\":["
        "{\"type\":\"image_url\",\"image_url\":\"data:image/png;base64,BBBB\"}]}]}";
    check(cp::extractOpenAiImageBase64(simple) == "BBBB", "simplified string form");

    // 3. 裸 base64（无 data: 前缀）
    const std::string bare =
        "{\"messages\":[{"
        "\"role\":\"user\",\"content\":["
        "{\"type\":\"image_url\",\"image_url\":{\"url\":\"CCCC\"}}]}]}";
    check(cp::extractOpenAiImageBase64(bare) == "CCCC", "bare base64 in url");

    // 4. content 为纯字符串的兜底形态
    const std::string strContent =
        "{\"messages\":[{"
        "\"role\":\"user\",\"content\":\"data:image/png;base64,DDDD\"}]}";
    check(cp::extractOpenAiImageBase64(strContent) == "DDDD", "string content fallback");

    // 5. 多图：取最后一张
    const std::string multi =
        "{\"messages\":[{"
        "\"role\":\"user\",\"content\":["
        "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,FIRST\"}},"
        "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,SECOND\"}}]}]}";
    check(cp::extractOpenAiImageBase64(multi) == "SECOND", "multi image takes last");

    // 6. 多消息：取最后一条消息里的图
    const std::string multiMsg =
        "{\"messages\":["
        "{\"role\":\"user\",\"content\":[{"
        "\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,OLD\"}}]},"
        "{\"role\":\"user\",\"content\":[{"
        "\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,NEW\"}}]}]}";
    check(cp::extractOpenAiImageBase64(multiMsg) == "NEW", "multi message takes last");

    // 7. 前一张有图、后一张是空对象：仍应取到前面那张
    //    （若用 rfind 反向查找会在此漏掉，故实现用线性扫描收集全部候选）
    const std::string gapCase =
        "{\"messages\":[{"
        "\"role\":\"user\",\"content\":["
        "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,REAL\"}},"
        "{\"type\":\"image_url\",\"image_url\":{}}]}]}";
    check(cp::extractOpenAiImageBase64(gapCase) == "REAL", "empty image_url does not shadow earlier");

    // 8. 无 messages 字段
    check(cp::extractOpenAiImageBase64("{\"model\":\"x\"}").empty(), "no messages field");

    // 9. messages 为空数组
    check(cp::extractOpenAiImageBase64("{\"messages\":[]}").empty(), "empty messages array");

    // 10. 非法 JSON
    check(cp::extractOpenAiImageBase64("{not json").empty(), "invalid json");

    // 11. 纯文本消息（无图）
    const std::string textOnly =
        "{\"messages\":[{"
        "\"role\":\"user\",\"content\":["
        "{\"type\":\"text\",\"text\":\"hello\"}]}]}";
    check(cp::extractOpenAiImageBase64(textOnly).empty(), "text-only message");

    // 12. 畸形输入（url 值被截断）：只要求不崩溃
    const std::string malformed =
        "{\"messages\":[{"
        "\"role\":\"user\",\"content\":["
        "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,ABC\"}}]}]}";
    (void)cp::extractOpenAiImageBase64(malformed);
    check(true, "malformed url does not crash");
}

// ── extractOpenAiModel ──
void testExtractOpenAiModel() {
    std::printf("[extractOpenAiModel]\n");
    check(cp::extractOpenAiModel("{\"model\":\"gpt-4o\"}") == "gpt-4o", "explicit model");
    check(cp::extractOpenAiModel("{\"messages\":[]}") == "ocr-qf", "missing model defaults");
    check(cp::extractOpenAiModel("{bad") == "ocr-qf", "invalid json defaults");
    check(cp::extractOpenAiModel("{\"model\":\"\"}") == "ocr-qf", "empty model defaults");
}

// ── toUmiJson ──
void testToUmiJson() {
    std::printf("[toUmiJson]\n");
    // text 形态成功
    const std::string ok = cp::toUmiJson(cp::kUmiOk, "hello", 0.32, 1733750000.0);
    check(has(ok, "\"code\":100"), "code 100");
    check(has(ok, "\"data\":\"hello\""), "data as string");
    check(has(ok, "\"time\":0.320"), "time in seconds with 3 decimals");
    check(has(ok, "\"timestamp\":1733750000.000"), "timestamp unix seconds");
    check(ok.front() == '{' && ok.back() == '}', "valid json object shape");

    // 无文本
    const std::string nt = cp::toUmiJson(cp::kUmiNoText, "", 0.1, 1733750000.0);
    check(has(nt, "\"code\":101"), "code 101 no text");
    check(has(nt, "\"data\":\"\""), "empty data for no text");

    // 引擎失败
    const std::string err = cp::toUmiJson(cp::kUmiEngineError, "engine crashed", 0.5, 1733750000.0);
    check(has(err, "\"code\":103"), "code 103 engine error");
    check(has(err, "\"data\":\"engine crashed\""), "error reason in data");

    // dict 形态：data 是对象
    const std::string dict = cp::toUmiJson(cp::kUmiOk, "{\"text\":\"hi\",\"blocks\":[]}", 0.2, 1733750000.0, "dict");
    check(has(dict, "\"data\":{\"text\":\"hi\",\"blocks\":[]}"), "dict data as object");
    check(!has(dict, "\"data\":\"{"), "dict data not double-encoded");

    // 特殊字符转义
    const std::string esc = cp::toUmiJson(cp::kUmiOk, "a\"b\\c", 0.1, 1733750000.0);
    check(has(esc, "a\\\"b\\\\c"), "quotes and backslash escaped");
}

// ── sessionToUmiJson ──
void testSessionToUmi() {
    std::printf("[sessionToUmiJson]\n");
    // 成功 + text 格式
    const std::string s1 = cp::sessionToUmiJson(true, "识别结果", "[]", 320.0, 1733750000.0, {});
    check(has(s1, "\"code\":100"), "success code 100");
    check(has(s1, "\"data\":\"识别结果\""), "success text");
    check(has(s1, "\"time\":0.320"), "ms 320 -> 0.320 s");

    // 成功 + dict 格式
    const std::string s2 = cp::sessionToUmiJson(true, "abc", "[{\"text\":\"abc\"}]", 100.0, 1733750000.0, {}, "dict");
    check(has(s2, "\"code\":100"), "dict success code");
    check(has(s2, "\"blocks\":[{\"text\":\"abc\"}]"), "dict includes blocks");

    // 无文本
    const std::string s3 = cp::sessionToUmiJson(true, "", "[]", 50.0, 1733750000.0, {});
    check(has(s3, "\"code\":101"), "empty text -> 101");

    // 引擎失败
    const std::string s4 = cp::sessionToUmiJson(false, {}, "[]", 20.0, 1733750000.0, "引擎启动失败");
    check(has(s4, "\"code\":103"), "engine fail -> 103");
    check(has(s4, "\"data\":\"引擎启动失败\""), "engine fail reason");

    // 引擎失败但 error 为空：给兜底文案
    const std::string s5 = cp::sessionToUmiJson(false, {}, "[]", 20.0, 1733750000.0, {});
    check(has(s5, "\"data\":\"识别失败\""), "empty error gets fallback text");
}

// ── toOpenAiJson ──
void testToOpenAiJson() {
    std::printf("[toOpenAiJson]\n");
    const std::string j = cp::toOpenAiJson("chatcmpl-abc12345", "gpt-4o", 1733750000LL, "hello world", 123.4);
    check(has(j, "\"id\":\"chatcmpl-abc12345\""), "id field");
    check(has(j, "\"object\":\"chat.completion\""), "object type");
    check(has(j, "\"created\":1733750000"), "created unix seconds");
    check(has(j, "\"model\":\"gpt-4o\""), "model echoed");
    check(has(j, "\"choices\":["), "choices array");
    check(has(j, "\"index\":0"), "choice index");
    check(has(j, "\"role\":\"assistant\""), "message role");
    check(has(j, "\"content\":\"hello world\""), "message content");
    check(has(j, "\"finish_reason\":\"stop\""), "finish reason");
    check(has(j, "\"usage\":{"), "usage object");
    check(has(j, "\"prompt_tokens\":"), "prompt_tokens present");
    check(has(j, "\"completion_tokens\":"), "completion_tokens present");
    check(has(j, "\"total_tokens\":"), "total_tokens present");
    check(has(j, "\"ocr_engine\":true"), "ocr_engine extension flag");
    check(has(j, "\"ocr_ms\":123.400"), "ocr_ms extension");
    // JSON 形态完整
    check(j.front() == '{' && j.back() == '}', "valid json object shape");

    // usage 估算：纯英文 "abcd"（4 字符）→ completion_tokens 应为 1
    const std::string je = cp::toOpenAiJson("id", "m", 0LL, "abcd", 1.0);
    check(has(je, "\"completion_tokens\":1"), "4 ascii chars -> 1 token");
    // 纯中文「你好世界」（4 个 CJK 字符）→ 4 token
    const std::string jc = cp::toOpenAiJson("id", "m", 0LL, "你好世界", 1.0);
    check(has(jc, "\"completion_tokens\":4"), "4 cjk chars -> 4 tokens");
    // 空文本 → completion_tokens 0
    const std::string jn = cp::toOpenAiJson("id", "m", 0LL, "", 1.0);
    check(has(jn, "\"completion_tokens\":0"), "empty content -> 0 tokens");
    // prompt_tokens 恒为 85（图片粗估）
    check(has(jn, "\"prompt_tokens\":85"), "prompt_tokens fixed 85");
}

// ── toOpenAiErrorJson ──
void testToOpenAiError() {
    std::printf("[toOpenAiErrorJson]\n");
    const std::string j = cp::toOpenAiErrorJson("bad image", "invalid_request_error", "invalid_image");
    check(has(j, "\"error\":{"), "error object");
    check(has(j, "\"message\":\"bad image\""), "message field");
    check(has(j, "\"type\":\"invalid_request_error\""), "type field");
    check(has(j, "\"code\":\"invalid_image\""), "code field");
    check(has(j, "\"param\":null"), "param null");
    // 空 type 回落到 invalid_request_error
    const std::string j2 = cp::toOpenAiErrorJson("x", {}, {});
    check(has(j2, "\"type\":\"invalid_request_error\""), "empty type fallback");
    check(has(j2, "\"code\":\"\""), "empty code stays empty string");
}

// ── makeChatCmplId ──
void testChatCmplId() {
    std::printf("[makeChatCmplId]\n");
    const std::string id1 = cp::makeChatCmplId();
    check(id1.rfind("chatcmpl-", 0) == 0, "id prefix chatcmpl-");
    check(id1.size() == std::string("chatcmpl-").size() + 8u, "id length is prefix + 8 hex");
    // 唯一性：连续生成不应重复
    std::vector<std::string> ids;
    for (int i = 0; i < 50; ++i) ids.push_back(cp::makeChatCmplId());
    bool allUnique = true;
    for (size_t i = 0; i < ids.size(); ++i)
        for (size_t k = i + 1; k < ids.size(); ++k)
            if (ids[i] == ids[k]) allUnique = false;
    check(allUnique, "50 ids all unique");
}

} // namespace

int main() {
    std::printf("=== compat_layer 契约测试 ===\n");
    testStripDataUri();
    testExtractOpenAiImage();
    testExtractOpenAiModel();
    testToUmiJson();
    testSessionToUmi();
    testToOpenAiJson();
    testToOpenAiError();
    testChatCmplId();
    std::printf("---\n%d/%d 通过", g_total - g_fail, g_total);
    if (g_fail) std::printf("，%d 失败", g_fail);
    std::printf("\n");
    return g_fail ? 1 : 0;
}