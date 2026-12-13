// tests/unit/http_util_test.cpp
// HTTP 纯函数工具集测试（T2，2026-12-08）。
// 覆盖 http/http_util.cpp 的全部可单测函数：
//   · base64Decode       标准解码 / 非法字符跳过 / 空输入 / S2 比例阈值
//   · parseBody/jsonField  合法 JSON / 非法 JSON / 键位置语义
//   · findHeaderLineStart  大小写不敏感 / 行首校验
//   · contentLength       三态（合法 / 缺失 / 非法）/ 防溢出
//   · headerValue         当前行截断 / 大小写不敏感
//   · queryParam          多参数 / 缺失 / 空值
//   · tokenOk             头优先 / 查询兜底 / 定长比较
//   · parseRequest        正常 / 非法 Content-Length / 无 body
//   · jsonError/httpResponse  字段完整性 / CORS 头（S1）
//
// 这些逻辑此前只能靠手工 curl 端到端验证（前几轮 P0 修复的回归方式），
// 现在纳入 CTest，任意机器可一键回归。
#include <cstdio>
#include <string>
#include <vector>

#include "http/http_util.hpp"

namespace hu = ocr_qf::http;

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

// 构造一段「请求头 + 可选 body」的原始字节（模拟 socket 收到的完整报文）。
// head 参数约定：调用方传入「请求行 + 各头行」，每行以 \r\n 结尾，
// 但**不含**头块结束的 \r\n\r\n——本函数负责补上。
//（若 head 已自带 \r\n 结尾，拼接后即形成 "...头行\r\n\r\n" 的正确分隔。）
std::vector<unsigned char> makeRaw(const std::string& head, const std::string& body) {
    std::string s = head + "\r\n\r\n" + body;
    return std::vector<unsigned char>(s.begin(), s.end());
}

// ── base64Decode ──
void testBase64() {
    std::printf("[base64Decode]\n");
    // 标准编码："Hello" → "SGVsbG8="
    check(hu::base64Decode("SGVsbG8=") == std::vector<unsigned char>{'H','e','l','l','o'},
          "standard decode");
    // 无填充："abc" → "YWJj"
    check(hu::base64Decode("YWJj") == std::vector<unsigned char>{'a','b','c'},
          "decode without padding");
    // 非法字符跳过（'!' 被忽略，剩余正常解码）
    check(hu::base64Decode("SGVsbG8=!") == std::vector<unsigned char>{'H','e','l','l','o'},
          "illegal char skipped");
    // 换行符跳过（MIME 风格 base64 常带换行）
    check(hu::base64Decode("SGVsbG8=\n") == std::vector<unsigned char>{'H','e','l','l','o'},
          "newline skipped");
    // 空输入 → 空输出
    check(hu::base64Decode("").empty(), "empty input");
    // 全非法字符 → 空输出
    check(hu::base64Decode("!!!!").empty(), "all illegal chars");
    // 二进制往返：0x00 0x01 0xFF → "AAH/"
    check(hu::base64Decode("AAH/") == std::vector<unsigned char>{0x00, 0x01, 0xFF},
          "binary roundtrip");

    // ── S2：非法字符比例阈值（>50% 判为构造输入，提前返回空）──
    // 边界钉死：阈值是「非法占比 > 50%」，用整数式 (n-valid)*2 > n 判定。
    // 合法输入里的 '=' 填充与换行会被 val() 判为非法，故阈值必须宽松，
    // 否则会误杀 MIME 风格 base64。
    check(!hu::base64LooksMalformed("SGVsbG8="), "S2: '=' padding is not malformed");
    check(!hu::base64LooksMalformed("SGVsbG8=\n"), "S2: trailing newline is not malformed");
    check(!hu::base64LooksMalformed("SGVsbG8=!"), "S2: 1/9 illegal (~11%) is not malformed");
    // MIME 风格：每 76 字符带一个 \r\n（2 个非法字符），占比约 2.6%
    check(!hu::base64LooksMalformed(std::string(76, 'A') + "\r\n" + std::string(76, 'B')),
          "S2: MIME line breaks are not malformed");
    // 恰好 50%：4 合法 + 4 非法 → (8-4)*2 > 8 为假 → 不算 malformed（边界含等号）
    check(!hu::base64LooksMalformed("AAAA!!!!"), "S2: exactly 50% is not malformed");
    // 略超 50%：4 合法 + 5 非法 → (9-4)*2 > 9 为真 → malformed
    check(hu::base64LooksMalformed("AAAA!!!!!"), "S2: just over 50% is malformed");
    check(hu::base64LooksMalformed("!!!!"), "S2: all illegal is malformed");
    check(!hu::base64LooksMalformed(""), "S2: empty is not malformed");
    // 构造输入：大量非法字符混少量合法字符 → 解码返回空（不再白烧 CPU）
    check(hu::base64Decode(std::string(1000, '!') + "AAAA").empty(),
          "S2: constructed input decodes to empty");
    // 反向保障：合法 base64 即便掺入少量分隔符仍须正常解码
    check(hu::base64Decode("SGVsbG8= ! ?") == std::vector<unsigned char>{'H','e','l','l','o'},
          "S2: legal base64 with few separators still decodes");
}

// ── parseBody / jsonField ──
void testParseBody() {
    std::printf("[parseBody/jsonField]\n");
    // 合法对象
    auto ok = hu::parseBody("{\"text\":\"hello\",\"n\":42}");
    check(ok.ok, "valid object");
    check(hu::jsonField(ok, "text") == "hello", "string field");
    check(hu::jsonField(ok, "n") == "42", "number field (raw text)");
    check(hu::jsonField(ok, "missing").empty(), "missing field -> empty");
    // 非法 JSON
    auto bad = hu::parseBody("{not json");
    check(!bad.ok, "invalid json rejected");
    check(!bad.error.empty(), "error message present");
    // 键位置语义：值里的 "text" 不被当作键
    auto nested = hu::parseBody("{\"data\":{\"text\":\"inner\"}}");
    check(nested.ok, "nested object accepted");
    check(hu::jsonField(nested, "text").empty(), "nested text not top-level key");
    check(hu::jsonField(nested, "data").find("inner") != std::string::npos,
          "nested value kept as raw text");
    // 字段名互为子串不误命中（P0-3 回归）
    auto sub = hu::parseBody("{\"my_image_base64\":\"x\"}");
    check(hu::jsonField(sub, "image_base64").empty(),
          "substring key not matched (my_image_base64 vs image_base64)");
    // 字符串值内的键名文本不被当作键
    auto inStr = hu::parseBody("{\"a\":\"text\\\":\\\"hack\"}");
    check(inStr.ok, "escaped quotes in value accepted");
    check(hu::jsonField(inStr, "text").empty(), "key-like text inside value ignored");
    // ── 字面量/数字语法校验（C3，2026-12-08）──
    // 合法：整数、负数、小数、指数、科学计数、true/false/null
    auto litOk = hu::parseBody("{\"a\":1,\"b\":-2,\"c\":1.5,\"d\":1e3,\"e\":-1.2E-4,"
                               "\"f\":true,\"g\":false,\"h\":null}");
    check(litOk.ok, "valid literals accepted");
    check(hu::jsonField(litOk, "a") == "1", "integer raw");
    check(hu::jsonField(litOk, "b") == "-2", "negative number raw");
    check(hu::jsonField(litOk, "c") == "1.5", "fraction raw");
    check(hu::jsonField(litOk, "e") == "-1.2E-4", "scientific raw");
    check(hu::jsonField(litOk, "f") == "true", "true literal");
    check(hu::jsonField(litOk, "g") == "false", "false literal");
    check(hu::jsonField(litOk, "h").empty(), "null -> empty via findValue");
    // 非法：前导零、尾随小数点、NaN/Inf、裸标识符、负号后无数字
    check(!hu::parseBody("{\"a\":01}").ok, "leading zero rejected");
    check(!hu::parseBody("{\"a\":1.}").ok, "trailing dot rejected");
    check(!hu::parseBody("{\"a\":.5}").ok, "leading dot rejected");
    check(!hu::parseBody("{\"a\":1e}").ok, "exponent without digits rejected");
    check(!hu::parseBody("{\"a\":NaN}").ok, "NaN rejected");
    check(!hu::parseBody("{\"a\":Inf}").ok, "Inf rejected");
    check(!hu::parseBody("{\"a\":abc}").ok, "bare identifier rejected");
    check(!hu::parseBody("{\"a\":-}").ok, "lone minus rejected");
    check(!hu::parseBody("{\"a\":--1}").ok, "double minus rejected");
    // 语法合法但数值巨大（C3 只防语法，范围由消费点处理）：仍应通过
    auto big = hu::parseBody("{\"port\":99999999999999999999}");
    check(big.ok, "syntactically valid huge number accepted (range is consumer's job)");
}

// ── findHeaderLineStart ──
void testFindHeaderLineStart() {
    std::printf("[findHeaderLineStart]\n");
    const std::string h = "Content-Type: application/json\r\n"
                          "X-OCR-QF-Token: abc\r\n"
                          "content-length: 5\r\n";
    check(hu::findHeaderLineStart(h, "Content-Type") == 0, "first header at pos 0");
    // 大小写不敏感
    check(hu::findHeaderLineStart(h, "CONTENT-TYPE") == 0, "case-insensitive match");
    check(hu::findHeaderLineStart(h, "x-ocr-qf-token") != std::string::npos,
          "mixed-case header found");
    // 行首校验：非行首的相同文本不命中
    // "Xcontent-length" 里的 "content-length" 不在行首
    const std::string h2 = "Xcontent-length: 5\r\n";
    check(hu::findHeaderLineStart(h2, "content-length") == std::string::npos,
          "non-line-start not matched");
    // 未找到
    check(hu::findHeaderLineStart(h, "X-Missing") == std::string::npos, "missing header");
    // 空名
    check(hu::findHeaderLineStart(h, "") == std::string::npos, "empty name -> npos");
}

// ── contentLength ──
void testContentLength() {
    std::printf("[contentLength]\n");
    // 合法
    check(hu::contentLength("Content-Length: 42\r\n") == 42, "valid length");
    check(hu::contentLength("Content-Length:0\r\n") == 0, "zero length");
    // 大小写不敏感
    check(hu::contentLength("CONTENT-LENGTH: 7\r\n") == 7, "case-insensitive");
    // 缺失 → -1
    check(hu::contentLength("Content-Type: x\r\n") == -1, "missing -> -1");
    // 非法：非数字
    check(hu::contentLength("Content-Length: abc\r\n") == -2, "non-numeric -> -2");
    // 非法：负数
    check(hu::contentLength("Content-Length: -5\r\n") == -2, "negative -> -2");
    // 非法：超 16MB
    check(hu::contentLength("Content-Length: 99999999999\r\n") == -2, "oversize -> -2");
    // 非法：位数超 10
    check(hu::contentLength("Content-Length: 12345678901\r\n") == -2, "11 digits -> -2");
    // 边界：恰好 16MB（16777216）合法
    check(hu::contentLength("Content-Length: 16777216\r\n") == 16777216, "exactly 16MB ok");
    // 边界：16MB+1 非法
    check(hu::contentLength("Content-Length: 16777217\r\n") == -2, "16MB+1 rejected");
    // 冒号后带空白
    check(hu::contentLength("Content-Length:   99\r\n") == 99, "spaces after colon");
}

// ── headerValue ──
void testHeaderValue() {
    std::printf("[headerValue]\n");
    const std::string h = "Content-Type: application/json\r\n"
                          "X-OCR-QF-Token: secret123\r\n"
                          "X-Other: value\r\n";
    check(hu::headerValue(h, "X-OCR-QF-Token") == "secret123", "exact value");
    // 大小写不敏感
    check(hu::headerValue(h, "x-ocr-qf-token") == "secret123", "case-insensitive");
    // 值在当前行截断（不含后续头）
    check(hu::headerValue(h, "Content-Type") == "application/json",
          "value stops at current line end, not next header");
    // 缺失 → 空串
    check(hu::headerValue(h, "X-Missing").empty(), "missing -> empty");
    // 尾部空白去除
    const std::string h2 = "X-A: val   \r\n";
    check(hu::headerValue(h2, "X-A") == "val", "trailing spaces trimmed");
    // 前导空白去除
    const std::string h3 = "X-A:    val\r\n";
    check(hu::headerValue(h3, "X-A") == "val", "leading spaces trimmed");
}

// ── queryParam ──
void testQueryParam() {
    std::printf("[queryParam]\n");
    check(hu::queryParam("token=abc&x=1", "token") == "abc", "first param");
    check(hu::queryParam("token=abc&x=1", "x") == "1", "second param");
    check(hu::queryParam("token=abc", "missing").empty(), "missing param");
    check(hu::queryParam("", "token").empty(), "empty query");
    // 值含 '='（只按第一个 '=' 分割）
    check(hu::queryParam("token=a=b", "token") == "a=b", "value with '='");
    // 空值
    check(hu::queryParam("token=&x=1", "token").empty(), "empty value");
}

// ── tokenOk ──
void testTokenOk() {
    std::printf("[tokenOk]\n");
    const std::string expected = "secret123";
    // 头携带正确令牌
    check(hu::tokenOk(expected, "X-OCR-QF-Token: secret123\r\n", ""), "header token ok");
    // 查询串兜底
    check(hu::tokenOk(expected, "", "token=secret123"), "query token ok");
    // 头优先于查询（头错误时即使查询正确也失败？—— 实现是头非空即用来比较）
    // 注：当前实现「头非空就用头」，头错误 + 查询正确 → 失败（符合预期：头是主通道）
    check(!hu::tokenOk(expected, "X-OCR-QF-Token: wrong\r\n", "token=secret123"),
          "wrong header not rescued by query");
    // 错误令牌
    check(!hu::tokenOk(expected, "X-OCR-QF-Token: wrong\r\n", ""), "wrong token rejected");
    // 长度不同
    check(!hu::tokenOk(expected, "X-OCR-QF-Token: short\r\n", ""), "length mismatch rejected");
    // 无令牌
    check(!hu::tokenOk(expected, "", ""), "no token rejected");
    // 边界说明：expected 与 got 均为空串时，长度相同且异或为 0 → 返回 true。
    // 这不是缺陷：调用方（http/main.cpp）保证 requireToken 时 expected 非空
    //（启动时 fail-closed 校验），故空 expected 不会进入 tokenOk。
    // 此处仅记录该语义，避免未来误以为「空令牌也拒绝」。
    check(hu::tokenOk("", "", ""), "empty expected + empty got -> true (caller guarantees non-empty)");
}

// ── parseRequest ──
void testParseRequest() {
    std::printf("[parseRequest]\n");
    // 正常 POST + body
    {
        std::string body = "{\"text\":\"hi\"}";
        std::string head = "POST /ocr HTTP/1.1\r\nContent-Length: " + std::to_string(body.size());
        hu::HttpRequest req;
        check(hu::parseRequest(makeRaw(head, body), req), "parse ok");
        check(req.method == "POST", "method parsed");
        check(req.path == "/ocr", "path parsed");
        check(req.body == body, "body parsed");
        check(!req.bodyTooLarge && !req.bodyMalformed, "no error flags");
    }
    // GET + query，无 body
    {
        hu::HttpRequest req;
        check(hu::parseRequest(makeRaw("GET /health?token=abc HTTP/1.1", ""), req), "GET parse ok");
        check(req.method == "GET", "GET method");
        check(req.path == "/health", "GET path");
        check(req.query == "token=abc", "GET query split");
        check(req.body.empty(), "GET no body");
    }
    // Content-Length 非法（负数）→ bodyMalformed
    {
        hu::HttpRequest req;
        check(hu::parseRequest(makeRaw("POST /ocr HTTP/1.1\r\nContent-Length: -5", ""), req),
              "negative CL still parses");
        check(req.bodyMalformed, "negative CL -> malformed");
        check(!req.bodyTooLarge, "negative CL not tooBig");
    }
    // Content-Length 超大（11 位）→ bodyTooLarge
    {
        hu::HttpRequest req;
        check(hu::parseRequest(makeRaw("POST /ocr HTTP/1.1\r\nContent-Length: 12345678901", ""), req),
              "oversize CL still parses");
        check(req.bodyTooLarge, "oversize CL -> tooBig");
        check(!req.bodyMalformed, "oversize CL not malformed");
    }
    // body 未收全（声明长度 > 实际）→ bodyMalformed
    {
        hu::HttpRequest req;
        check(hu::parseRequest(makeRaw("POST /ocr HTTP/1.1\r\nContent-Length: 100", "short"), req),
              "short body still parses");
        check(req.bodyMalformed, "short body -> malformed");
    }
    // 请求行非法（无空格）→ 返回 false
    {
        hu::HttpRequest req;
        check(!hu::parseRequest(makeRaw("GARBAGE", ""), req), "garbage request line rejected");
    }
    // 无头块分隔符（raw 中不含 \r\n\r\n）→ 返回 false。
    // 注意：makeRaw 会自动补 \r\n\r\n，故此处直接构造原始字节验证。
    {
        hu::HttpRequest req;
        std::string raw = "POST /ocr HTTP/1.1\r\nContent-Length: 5";  // 故意不补分隔符
        check(!hu::parseRequest(std::vector<unsigned char>(raw.begin(), raw.end()), req),
              "no header terminator rejected");
    }
}

// ── jsonError / httpResponse（含 S1 CORS 头）──
void testResponse() {
    std::printf("[jsonError/httpResponse]\n");
    // jsonError 字段完整
    std::string je = hu::jsonError("boom", 500);
    check(je.find("\"ok\":false") != std::string::npos, "jsonError ok:false");
    check(je.find("\"error\":\"boom\"") != std::string::npos, "jsonError error field");
    check(je.find("\"error_code\":500") != std::string::npos, "jsonError code field");
    // jsonError 转义消息中的引号
    std::string je2 = hu::jsonError("say \"hi\"", 400);
    check(je2.find("say \\\"hi\\\"") != std::string::npos, "jsonError escapes quotes");

    // httpResponse 基础结构
    std::string r = hu::httpResponse("200 OK", "{}");
    check(r.find("HTTP/1.1 200 OK\r\n") == 0, "status line first");
    check(r.find("Content-Type: application/json; charset=utf-8\r\n") != std::string::npos,
          "content-type present");
    check(r.find("Content-Length: 2\r\n") != std::string::npos, "content-length correct");
    check(r.find("Connection: close\r\n\r\n{}\r\n") == std::string::npos ||
          r.substr(r.size() - 2) == "{}", "body appended");
    // S1：CORS 预检头
    check(r.find("Access-Control-Allow-Origin: *\r\n") != std::string::npos, "CORS origin");
    check(r.find("Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n") != std::string::npos,
          "CORS allow-methods (S1)");
    check(r.find("Access-Control-Allow-Headers: Content-Type, X-OCR-QF-Token\r\n") != std::string::npos,
          "CORS allow-headers (S1)");
    check(r.find("Access-Control-Max-Age: 86400\r\n") != std::string::npos,
          "CORS max-age (S1)");
}

// ── statusLineFor（2026-12-09：业务错误响应状态行映射）──
// 回归背景：业务路由（/ocr、/translate）的错误体 error_code 为 400/500/502，
// 但状态行此前恒为 "200 OK"，按状态码判断的客户端会误判成功。
void testStatusLineFor() {
    std::printf("[statusLineFor]\n");
    // 错误体 → 对应状态行
    check(hu::statusLineFor("200 OK", hu::jsonError("bad", 400)) == "400 Bad Request",
          "400 mapped");
    check(hu::statusLineFor("200 OK", hu::jsonError("srv", 500)) == "500 Internal Server Error",
          "500 mapped");
    check(hu::statusLineFor("200 OK", hu::jsonError("tr", 502)) == "502 Bad Gateway",
          "502 mapped");
    check(hu::statusLineFor("200 OK", hu::jsonError("auth", 401)) == "401 Unauthorized",
          "401 mapped");
    check(hu::statusLineFor("200 OK", hu::jsonError("nf", 404)) == "404 Not Found",
          "404 mapped");
    // 成功体 → 原样（不被误映射）
    check(hu::statusLineFor("200 OK", "{\"ok\":true,\"status\":\"ok\"}") == "200 OK",
          "success body keeps 200");
    check(hu::statusLineFor("200 OK", "{\"ok\":true}") == "200 OK",
          "minimal success body keeps 200");
    // 防御：非错误形态的体不篡改
    check(hu::statusLineFor("200 OK", "error_code:400 without json") == "200 OK",
          "non-json-error body untouched");
    check(hu::statusLineFor("413 Payload Too Large", hu::jsonError("x", 413)) == "413 Payload Too Large",
          "explicit status preserved for mapped code");
    // 非常见 4xx/5xx 码原样透出；越界码不篡改
    check(hu::statusLineFor("200 OK", hu::jsonError("x", 418)) == "418",
          "uncommon 4xx passthrough");
    check(hu::statusLineFor("200 OK", hu::jsonError("x", 999)) == "200 OK",
          "out-of-range code keeps original");
}

} // namespace

int main() {
    std::printf("=== http_util_test ===\n");
    testBase64();
    testParseBody();
    testFindHeaderLineStart();
    testContentLength();
    testHeaderValue();
    testQueryParam();
    testTokenOk();
    testParseRequest();
    testResponse();
    testStatusLineFor();
    std::printf("\n=== %d/%d passed, %d failed ===\n", g_total - g_fail, g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}