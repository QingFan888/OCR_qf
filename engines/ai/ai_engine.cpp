// engines/ai/ai_engine.cpp
// AI OCR 引擎：OpenAI 兼容 vision 接口（支持 OpenAI/豆包/Kimi/智谱/Ollama）
#include "ai_engine.hpp"
#include <windows.h>
#include <winhttp.h>
#include <sstream>
#include <cstdlib>

#pragma comment(lib, "winhttp.lib")

namespace ocr_qf {
namespace {

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

void appendUtf8(std::string& out, unsigned int cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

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

std::string base64Encode(const std::vector<unsigned char>& data) {
    static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < data.size(); i += 3) {
        unsigned int v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out += tbl[(v >> 18) & 63]; out += tbl[(v >> 12) & 63];
        out += tbl[(v >> 6) & 63];  out += tbl[v & 63];
    }
    if (i < data.size()) {
        unsigned int v = data[i] << 16;
        if (i + 1 < data.size()) v |= data[i + 1] << 8;
        out += tbl[(v >> 18) & 63]; out += tbl[(v >> 12) & 63];
        out += (i + 1 < data.size()) ? tbl[(v >> 6) & 63] : '=';
        out += '=';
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
    DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                  SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                  SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
    WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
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
    b.confidence = 1.0;
    r.blocks.push_back(b);
    r.ok = true;
    return r;
}

} // namespace ocr_qf
