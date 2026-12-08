// engines/ai/ai_engine.cpp
// AI OCR 引擎：OpenAI 兼容 vision 接口（支持 OpenAI/豆包/Kimi/智谱/Ollama）
#include "ai_engine.hpp"
#include "../../core/pipe_utils.hpp"
#include <windows.h>
#include <winhttp.h>
#include <sstream>
#include <cstdlib>

#pragma comment(lib, "winhttp.lib")

namespace ocr_qf {
namespace {

// 注：base64Encode / appendUtf8 / utf8ToWide 已收敛到 core/pipe_utils
//（P2-MAINT1，消除 paddle/tiny/ai/translators 四处重复），本文件只保留
// AI 协议特有的 JSON 提取与 URL 解析。

// 提取 JSON 字符串值（支持 \uXXXX；注意匹配最后一个 message.content 更简单，这里取第一个 content）
std::string jsonString(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\":";
    size_t p = json.find(pat);
    if (p == std::string::npos) return "";
    p += pat.size();
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
    if (p >= json.size() || json[p] != '"') return "";
    ++p;
    std::string out;
    while (p < json.size()) {
        char c = json[p];
        if (c == '"') break;
        if (c == '\\' && p + 1 < json.size()) {
            char n = json[p + 1];
            if (n == 'u' && p + 5 < json.size()) {
                appendUtf8(out, static_cast<unsigned int>(
                    std::strtoul(json.substr(p + 2, 4).c_str(), nullptr, 16)));
                p += 6; continue;
            }
            out += (n == 'n' ? '\n' : n == 't' ? '\t' : n == 'r' ? '\r' : n);
            p += 2; continue;
        }
        out += c; ++p;
    }
    return out;
}

struct Url { std::wstring host, path; INTERNET_PORT port; bool https; };

Url parseUrl(const std::string& url) {
    Url u{ L"", L"/", 80, true };
    size_t p = url.find("://");
    std::string rest = (p == std::string::npos) ? url : url.substr(p + 3);
    u.https = url.compare(0, 5, "https") == 0;
    size_t slash = rest.find('/');
    std::string auth = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    u.path = utf8ToWide((slash == std::string::npos) ? "/" : rest.substr(slash));
    size_t colon = auth.find(':');
    std::string host = (colon == std::string::npos) ? auth : auth.substr(0, colon);
    u.port = (colon == std::string::npos)
        ? (u.https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT)
        : static_cast<INTERNET_PORT>(std::atoi(auth.c_str() + colon + 1));
    u.host = utf8ToWide(host);
    return u;
}

} // namespace

bool AIEngine::start(const AppConfig& cfg) { cfg_ = cfg; return true; }
void AIEngine::stop() {}
std::string AIEngine::name() const { return "ai"; }

OcrResult AIEngine::recognize(const std::vector<unsigned char>& pngBytes) {
    OcrResult r;
    if (cfg_.ai_api_url.empty()) { r.error = "AI API 地址未配置"; return r; }
    std::string b64 = base64Encode(pngBytes);
    // OpenAI 兼容 vision 请求体
    std::string body = "{\"model\":\"" + cfg_.ai_model
        + "\",\"messages\":[{\"role\":\"system\",\"content\":\"You are an OCR engine. "
          "Output only the recognized text, no explanation.\"},"
          "{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"Recognize text:\"},"
          "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,"
        + b64 + "\"}}]}],\"max_tokens\":2000}";
    Url u = parseUrl(cfg_.ai_api_url);
    HINTERNET hOpen = WinHttpOpen(L"OCR_qf/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hOpen) { r.error = "WinHttpOpen 失败"; return r; }
    HINTERNET hConn = WinHttpConnect(hOpen, u.host.c_str(), u.port, 0);
    if (!hConn) { WinHttpCloseHandle(hOpen); r.error = "WinHttpConnect 失败"; return r; }
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", u.path.c_str(), nullptr,
                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                    u.https ? WINHTTP_FLAG_SECURE : 0);
    if (!hReq) {
        WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        r.error = "WinHttpOpenRequest 失败"; return r;
    }
    WinHttpSetTimeouts(hReq, 60000, 60000, 60000, 60000);
    // P0-SEC1：默认严格校验 TLS 证书（请求携带 Bearer api_key，
    // 旧代码无条件忽略证书错误可被中间人截获）。仅当用户显式配置
    // security.allow_invalid_cert=1（企业代理/自签场景）且目标是 HTTPS
    // 时才放宽。
    if (cfg_.allow_invalid_cert && u.https) {
        DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                      SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                      SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
        WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
    }
    std::string headers = "Content-Type: application/json\r\n";
    if (!cfg_.ai_api_key.empty()) headers += "Authorization: Bearer " + cfg_.ai_api_key + "\r\n";
    std::wstring wh = utf8ToWide(headers);
    DWORD bodyLen = static_cast<DWORD>(body.size());
    BOOL sent = WinHttpSendRequest(hReq, wh.c_str(), static_cast<DWORD>(wh.size()),
                    const_cast<char*>(body.data()), bodyLen, bodyLen, 0);
    if (!sent || !WinHttpReceiveResponse(hReq, nullptr)) {
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
        r.error = "HTTP 请求失败"; return r;
    }
    std::string resp;
    char buf[8192]; DWORD n = 0;
    while (WinHttpReadData(hReq, buf, sizeof(buf), &n) && n > 0) resp.append(buf, n);
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hOpen);
    std::string text = jsonString(resp, "content");
    if (text.empty()) { r.error = "AI 响应无 content"; return r; }
    OcrBlock b;
    b.text = text;
    // P1-4：OpenAI 兼容 vision 接口不返回数值置信度。旧实现硬编码
    // confidence=1.0，导致下游「低置信度警示」永远不触发（0.75 阈值
    // 形同虚设）。改为 0.0 表示「无置信度」，由 session 层按
    // has_confidence=false 处理（与剪贴板纯文本输入语义一致）。
    b.confidence = 0.0;
    r.blocks.push_back(b);
    r.ok = true;
    return r;
}

} // namespace ocr_qf