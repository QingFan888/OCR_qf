// http/http_util.cpp
// HTTP 服务纯函数工具集实现（见 http_util.hpp 的抽取说明）。
// 全部函数只依赖标准库与 core/cli_utils、core/json_parse，
// 可独立链接进测试目标做自动化验证（T2）。
#include "http_util.hpp"

#include <cctype>
#include <stdexcept>   // std::stoi（statusLineFor 解析 error_code）
#include <string>

namespace ocr_qf {
namespace http {

// ── base64 解码 ──
// S2（2026-12-08）：非法字符比例阈值。
// 旧实现对非法字符一律静默跳过，不报告任何错误：恶意构造的输入
//（例如 16MB 请求体里塞满非法字符）会让调用方白烧一遍 CPU 解码，
// 最终只得到空结果或残缺结果。现改为：非法字符占比超过阈值即提前
// 返回空，让上层回 400「解码失败」，而不是继续解码。
//
// 阈值取 50%（宽松）的理由：合法的 base64 在 MIME 传输中会带换行
//（\r\n，每 76 字符一个），且尾部有 '=' 填充；这些都被 val() 判为
// 非法字符。若阈值太紧会误杀合法输入——现有测试就要求
// "SGVsbG8=!"（单个 '!'）与 "SGVsbG8=\n" 仍须正常解码。
// 50% 意味着「一半以上字符都不是 base64」，这只可能是构造输入。
bool base64LooksMalformed(const std::string& in) {
    if (in.empty()) return false;
    auto isB64 = [](char c) -> bool {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '+' || c == '/';
    };
    size_t valid = 0;
    for (char c : in) if (isB64(c)) ++valid;
    // 非法数 * 2 > 总数  ⇔  非法占比 > 50%
    return (in.size() - valid) * 2 > in.size();
}

std::vector<unsigned char> base64Decode(const std::string& in) {
    // 提前拦截明显构造的输入（见 base64LooksMalformed 的阈值说明）
    if (base64LooksMalformed(in)) return {};

    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;  // '=' 或换行 → 忽略
    };
    std::vector<unsigned char> out;
    int buf = 0, bits = 0;
    for (char c : in) {
        int v = val(c);
        if (v < 0) continue;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<unsigned char>((buf >> bits) & 0xFF));
        }
    }
    return out;
}

// ── JSON 请求体 ──
ParsedBody parseBody(const std::string& body) {
    ParsedBody r;
    auto pr = ocr_qf::json::parseFlatObject(body);
    if (!pr.valid) {
        r.error = pr.error;
        return r;
    }
    r.ok = true;
    r.values = std::move(pr.values);
    return r;
}

std::string jsonField(const ParsedBody& body, const std::string& key) {
    return ocr_qf::json::findValue(body.values, key);
}

// ── HTTP 头解析 ──
size_t findHeaderLineStart(const std::string& headers, const std::string& name) {
    if (name.empty()) return std::string::npos;
    for (size_t p = 0; p + name.size() <= headers.size(); ++p) {
        // 行首校验：p == 0 或前一字符是 '\n'
        if (p != 0 && headers[p - 1] != '\n') continue;
        // 大小写不敏感比对
        bool hit = true;
        for (size_t k = 0; k < name.size(); ++k) {
            if (static_cast<char>(tolower(static_cast<unsigned char>(headers[p + k])))
                != static_cast<char>(tolower(static_cast<unsigned char>(name[k])))) {
                hit = false; break;
            }
        }
        if (hit) return p;
    }
    return std::string::npos;
}

long contentLength(const std::string& headers) {
    const size_t p = findHeaderLineStart(headers, "content-length");
    if (p == std::string::npos) return -1;   // 头缺失
    const size_t colon = headers.find(':', p);
    if (colon == std::string::npos) return -2;
    // 跳过冒号后的空白，取纯数字串再转换（atol 会静默接受 "12abc"）
    size_t i = colon + 1;
    while (i < headers.size() && (headers[i] == ' ' || headers[i] == '\t')) ++i;
    if (i >= headers.size() || !isdigit(static_cast<unsigned char>(headers[i]))) return -2;
    size_t j = i;
    while (j < headers.size() && isdigit(static_cast<unsigned char>(headers[j]))) ++j;
    const std::string num = headers.substr(i, j - i);
    // 防溢出：位数超过 10 位必然超出 16MB 上限，直接判非法
    if (num.size() > 10) return -2;
    long v = 0;
    for (char c : num) v = v * 10 + (c - '0');
    if (v < 0) return -2;                                  // 溢出回绕
    if (static_cast<unsigned long long>(v) > kMaxBodyBytes) return -2;
    return v;
}

std::string headerValue(const std::string& headers, const std::string& name) {
    const size_t p = findHeaderLineStart(headers, name);
    if (p == std::string::npos) return {};
    const size_t colon = headers.find(':', p + name.size());
    if (colon == std::string::npos) return {};
    size_t i = colon + 1;
    while (i < headers.size() && (headers[i] == ' ' || headers[i] == '\t')) ++i;
    // 值结束于当前行末尾（\r 或 \n），而非 headers 末尾——headers 包含后续所有头
    size_t j = i;
    while (j < headers.size() && headers[j] != '\r' && headers[j] != '\n') ++j;
    // 去掉尾部空白
    while (j > i && (headers[j - 1] == ' ' || headers[j - 1] == '\t')) --j;
    return headers.substr(i, j - i);
}

std::string queryParam(const std::string& query, const std::string& name) {
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string kv = (amp == std::string::npos) ? query.substr(pos)
                                                   : query.substr(pos, amp - pos);
        size_t eq = kv.find('=');
        if (eq != std::string::npos && kv.substr(0, eq) == name) return kv.substr(eq + 1);
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return {};
}

bool tokenOk(const std::string& expected, const std::string& headers,
             const std::string& query) {
    std::string got = headerValue(headers, "X-OCR-QF-Token");
    if (got.empty()) got = queryParam(query, "token");
    if (got.size() != expected.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < got.size(); ++i)
        diff |= static_cast<unsigned char>(got[i] ^ expected[i]);
    return diff == 0;
}

// ── 请求解析 ──
bool parseRequest(const std::vector<unsigned char>& raw, HttpRequest& req) {
    std::string s(reinterpret_cast<const char*>(raw.data()), raw.size());
    size_t hdrEnd = s.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) return false;
    std::string head = s.substr(0, hdrEnd);
    std::string body = s.substr(hdrEnd + 4);

    size_t lineEnd = head.find("\r\n");
    std::string line = (lineEnd == std::string::npos) ? head : head.substr(0, lineEnd);
    size_t sp1 = line.find(' ');
    if (sp1 == std::string::npos) return false;
    size_t sp2 = line.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) return false;
    req.method = line.substr(0, sp1);
    const std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    // 拆分 path 与 query（GET /health?token=xxx 形态）
    const size_t qm = target.find('?');
    if (qm == std::string::npos) {
        req.path = target;
    } else {
        req.path = target.substr(0, qm);
        req.query = target.substr(qm + 1);
    }
    std::string headers = (lineEnd == std::string::npos) ? std::string()
                                                         : head.substr(lineEnd + 2);
    req.headers = headers;

    // Content-Length：-1 缺失（无 body）；-2 声明了但非法
    const long len = contentLength(headers);
    if (len == -2) {
        // 声明了 Content-Length 但值非法：区分「超大」与「畸形」以便回准确状态码。
        // 判据：数字位数超过 10 位（必然超出 16MB）视为超大，其余为畸形。
        bool tooBig = false;
        const size_t p = findHeaderLineStart(headers, "content-length");
        if (p != std::string::npos) {
            const size_t c2 = headers.find(':', p);
            if (c2 != std::string::npos) {
                size_t d = c2 + 1;
                while (d < headers.size() && (headers[d] == ' ' || headers[d] == '\t')) ++d;
                size_t e = d;
                while (e < headers.size() && isdigit(static_cast<unsigned char>(headers[e]))) ++e;
                tooBig = (e - d) > 10;
            }
        }
        req.bodyTooLarge = tooBig;
        req.bodyMalformed = !tooBig;
        req.body = body;   // 收下已到达数据，交由调用方回错误码
        return true;
    }
    if (len > 0) {
        if (static_cast<long>(body.size()) < len) {
            req.bodyMalformed = true;   // body 未收全（recvAll 已保证收满才会到这）
            req.body = body;
            return true;
        }
        req.body = body.substr(0, static_cast<size_t>(len));
    } else {
        req.body = body;
    }
    return true;
}

// ── 响应构造 ──
std::string jsonError(const std::string& msg, int code) {
    std::string j = "{\"ok\":false,\"error\":" + ocr_qf::cli::jsonStr(msg)
              + ",\"error_code\":" + std::to_string(code) + "}";
    return j;
}

std::string statusLineFor(const std::string& statusLine, const std::string& body) {
    // 仅处理错误响应体（jsonError 产物：以 {"ok":false 开头、含 "error_code":）。
    // 成功体（{"ok":true...}）不含该模式，直接沿用调用方状态行。
    const std::string marker = "\"error_code\":";
    const size_t pos = body.find(marker);
    if (body.rfind("{\"ok\":false", 0) != 0 || pos == std::string::npos) return statusLine;
    // error_code 是整数值，紧跟冒号后的数字串即状态码（400/401/404/413/500/502...）。
    int code = 0;
    try {
        code = std::stoi(body.substr(pos + marker.size()));
    } catch (const std::exception&) {
        return statusLine;   // 解析失败不改变原状态行（防御性）
    }
    switch (code) {
        case 400: return "400 Bad Request";
        case 401: return "401 Unauthorized";
        case 404: return "404 Not Found";
        case 413: return "413 Payload Too Large";
        case 500: return "500 Internal Server Error";
        case 502: return "502 Bad Gateway";
        case 503: return "503 Service Unavailable";
        default:  return (code >= 400 && code < 600)
                       ? std::to_string(code)          // 非常见码原样透出
                       : statusLine;                  // 非法码不篡改
    }
}

std::string httpResponse(const std::string& statusLine, const std::string& body) {
    std::string r = "HTTP/1.1 " + statusLine + "\r\n";
    r += "Content-Type: application/json; charset=utf-8\r\n";
    r += "Access-Control-Allow-Origin: *\r\n";
    // CORS 预检相关头（S1，2026-12-08）：Allow-Methods/Headers/Max-Age 供
    // OPTIONS 预检使用；普通响应也带上无副作用（浏览器只在预检时读取）。
    // 说明：本服务认证走自定义头 X-OCR-QF-Token 或 ?token= 查询参数，
    // 不使用 Cookie / HTTP 认证，故 Allow-Origin 用 * 不构成凭据泄露——
    // 浏览器「带凭据请求」(withCredentials) 才禁用 *，本服务不适用该模式。
    r += "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";
    r += "Access-Control-Allow-Headers: Content-Type, X-OCR-QF-Token\r\n";
    r += "Access-Control-Max-Age: 86400\r\n";
    r += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    r += "Connection: close\r\n\r\n";
    r += body;
    return r;
}

} // namespace http
} // namespace ocr_qf