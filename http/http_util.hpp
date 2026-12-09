// http/http_util.hpp
// HTTP 服务的纯函数工具集（无 socket / 无全局状态，可独立单测）。
//
// 从 http/main.cpp 抽取（T2 预备 + S1 配套，2026-12-08）：
// 这些函数只依赖标准库与 core/cli_utils，不依赖 Winsock / 引擎 / 配置，
// 因此可以链接进独立的测试目标 http_util_test 做自动化验证
//（此前这些逻辑只能靠手工 curl 端到端验证，回归成本高）。
//
// 抽取内容：
//   · base64Decode        base64 解码（非法字符跳过）
//   · ParsedBody/parseBody/jsonField  请求体 JSON 解析封装
//   · findHeaderLineStart  头行定位（行首 + 大小写不敏感，RFC 7230）
//   · contentLength        Content-Length 三态解析（>=0 / -1 / -2）
//   · headerValue          取指定头的值（当前行内截断）
//   · queryParam           查询串参数提取
//   · tokenOk              令牌校验（定长 XOR 防时序侧信道）
//   · HttpRequest/parseRequest  原始字节 → 请求结构
//   · jsonError/httpResponse   响应构造（含 CORS 预检头）
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "core/cli_utils.hpp"
#include "core/json_parse.hpp"

namespace ocr_qf {
namespace http {

// ── 请求体上限 ──
// 一张 4K 截图 PNG 约 2~8MB，base64 后约 ×1.37；16MB 已覆盖极端场景。
// 超限直接 413，避免单请求吃掉过多内存（2026-12-08，P0-2）。
constexpr size_t kMaxBodyBytes = 16ull * 1024 * 1024;

// ── base64 解码 ──
// 非法字符（含 '=' 与换行）静默跳过；返回解码后的字节序列。
// 注意：不做严格 base64 校验（本项目请求体由本程序生成，宽容处理即可）。
std::vector<unsigned char> base64Decode(const std::string& in);

// S2（2026-12-08）：判断输入是否「明显不是 base64」——非法字符占比 > 50%。
// 供 base64Decode 提前拦截构造输入使用，也单独导出供测试钉住边界。
// 判定式用整数运算 (n - valid) * 2 > n，避免浮点比较。
bool base64LooksMalformed(const std::string& in);

// ── JSON 请求体 ──
// 旧的「子串查找」实现（json.find("\"" + key + "\"")）存在正确性缺陷：
// 字段名互为子串时会误命中（"my_image_base64" 里的 "image_base64"）、
// 字符串值内部的同名文本也会被当作键。现改用 core/json_parse.hpp 的
// 递归下降解析器，只认「处于对象键位置」的键（P0-3）。
struct ParsedBody {
    bool ok = false;              // 语法是否合法（false → 400）
    std::unordered_map<std::string, std::string> values;
    std::string error;            // 解析失败原因（记日志用，不回客户端）
};

ParsedBody parseBody(const std::string& body);

// 从已解析的请求体中取字段（未找到或 null → 空串）。
std::string jsonField(const ParsedBody& body, const std::string& key);

// ── HTTP 头解析 ──
// 在 headers 中大小写不敏感地查找以 name 开头、且位于行首的子串。
// 返回起始位置；未找到返回 npos。
// 注意：HTTP 头名按 RFC 7230 大小写不敏感，客户端实际发送的可能是
// "Content-Length" / "CONTENT-LENGTH" 等任意大小写组合。
// 实现：逐位置扫描，在每个位置做大小写不敏感比对 + 行首校验。
//（不能用 std::string::find 做候选定位——它是精确匹配，大小写不同就找不到。）
size_t findHeaderLineStart(const std::string& headers, const std::string& name);

// 解析 Content-Length。
// 返回值三态：
//   >=0  合法长度（0 表示无请求体）；
//   -1   缺失（无 Content-Length 头）——按「无 body」处理；
//   -2   声明了但非法（非数字 / 负数 / 超 16MB 上限）——调用方回 400/413。
//
// 旧实现用 atol 且不校验范围：负值与超大值都会原样进入后续长度计算，
// 其中 len + hdrEnd + 4 为负时转 size_t 会变成巨大值（P0-2 的 UB 来源）。
long contentLength(const std::string& headers);

// 从请求头文本中取指定头的值（大小写不敏感，值去首尾空白）。
// 用于提取 X-OCR-QF-Token 等自定义头；未找到返回空串。
std::string headerValue(const std::string& headers, const std::string& name);

// 从查询串中提取指定参数（极简：按 & 分割，取 name= 后的原文，不做 URL 解码——
// 令牌由命令行/配置提供，不含需要转义的字符）。
std::string queryParam(const std::string& query, const std::string& name);

// 令牌校验：请求头 X-OCR-QF-Token 优先，其次查询串 ?token=。
// 比较用「定长逐字节」而非 std::string==，避免长度泄露之外的时序侧信道
//（本地服务威胁模型下这不是强需求，但成本为零）。
bool tokenOk(const std::string& expected, const std::string& headers,
             const std::string& query);

// ── 请求结构 ──
struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;          // path 中 '?' 之后的部分（用于 ?token= 兜底）
    std::string headers;        // 原始请求头（用于 X-OCR-QF-Token 校验）
    std::string body;
    // Content-Length 非法（负数 / 超上限 / 非数字）时置位，调用方回 413/400。
    bool bodyTooLarge = false;
    bool bodyMalformed = false;
};

// 从原始字节中分离请求行 + headers + body。
// 返回 false 表示请求行格式非法（无法解析 method/target）。
bool parseRequest(const std::vector<unsigned char>& raw, HttpRequest& req);

// ── 响应构造 ──
std::string jsonError(const std::string& msg, int code);

// 从错误响应体提取 error_code 并映射为 HTTP 状态行（2026-12-09 修复）。
// 业务路由（/ocr、/ocr_translate、/translate）此前只设响应体、状态行恒为
// "200 OK"，导致缺字段（400）/ 引擎失败（500）/ 翻译失败（502）的响应
// 对按状态码判断的客户端不友好。非错误体（无 "ok":false）原样返回 statusLine。
std::string statusLineFor(const std::string& statusLine, const std::string& body);

// 构造完整 HTTP/1.1 响应（含 CORS 头）。
// S1（2026-12-08）：带 Access-Control-Allow-Methods/Headers/Max-Age，
// 使 OPTIONS 预检能通过浏览器校验（否则前端带自定义头的跨域 POST 会被拦）。
// 认证走自定义头 X-OCR-QF-Token 或 ?token= 查询参数，不使用 Cookie /
// HTTP 认证，故 Allow-Origin 用 * 不构成凭据泄露。
std::string httpResponse(const std::string& statusLine, const std::string& body);

} // namespace http
} // namespace ocr_qf