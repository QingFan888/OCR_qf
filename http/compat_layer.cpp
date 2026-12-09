// http/compat_layer.cpp
// 外部客户端兼容层实现（2026-12-09，方案 3「标准化」）。
// 纯函数实现，依赖仅限标准库 + core/cli_utils + core/json_parse，
// 不碰 Winsock / 引擎 / OpenCV，故可零依赖单测（见 app/compat_layer_test.cpp）。
#include "http/compat_layer.hpp"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "core/cli_utils.hpp"
#include "core/json_parse.hpp"

namespace ocr_qf {
namespace compat {
namespace {

using cli::jsonStr;

// 把浮点数格式化为 JSON 数字文本（不带多余尾零之外的科学计数法）。
// Umi 契约里 time / timestamp 是 double，直接 std::to_string 会得到
// "0.320000" 这类六位小数——合法但难看，故统一保留 3 位小数。
std::string num3(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    return std::string(buf);
}

// 在 JSON 文本中定位 "key" 并返回其后的字符串值（已解码）。
// 仅用于「原始 JSON 文本片段」内部的二次提取（如 messages 数组里的
// image_url.url）——顶层字段一律走 core/json_parse 的扁平解析，
// 不在这里重复实现键位置判定。
// 返回空串表示未找到。
std::string findStringIn(const std::string& text, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = text.find(pat, pos)) != std::string::npos) {
        size_t i = pos + pat.size();
        // 跳过键与值之间的空白与冒号
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t'
                                || text[i] == '\r' || text[i] == '\n')) ++i;
        if (i < text.size() && text[i] == ':') {
            ++i;
            while (i < text.size() && (text[i] == ' ' || text[i] == '\t'
                                    || text[i] == '\r' || text[i] == '\n')) ++i;
            if (i < text.size() && text[i] == '"') {
                // 复用 json_parse 的字符串解码：借扁平解析器解一个完整字符串值。
                // parseFlatObject 要求输入是完整 JSON 值，字符串本身就是合法值，
                // 故可直接借用（避免在本文件重写 \uXXXX 解码逻辑）。
                std::string decoded;
                size_t j = i + 1;
                bool closed = false;
                std::string lit = "\"";
                while (j < text.size()) {
                    const char c = text[j];
                    if (c == '\\') { lit += c; if (j + 1 < text.size()) { lit += text[j + 1]; j += 2; } else ++j; continue; }
                    if (c == '"') { lit += '"'; closed = true; ++j; break; }
                    lit += c;
                    ++j;
                }
                if (!closed) return {};   // 字符串未闭合，视为未找到
                auto r = json::parseFlatObject(lit);
                if (r.valid && !r.values.empty()) return r.values.begin()->second;
                // 兜底：解析失败时返回原始字面量内容（去首尾引号）
                return lit.substr(1, lit.size() - 2);
            }
        }
        pos += pat.size();
    }
    return {};
}

} // namespace

// ══════════════════ Umi-OCR 兼容 ══════════════════

std::string toUmiJson(int code, const std::string& data, double timeSec,
                      double ts, const std::string& format) {
    std::string j = "{";
    j += "\"code\":" + std::to_string(code) + ",";
    // data 字段：text 格式下是字符串；dict 格式下调用方已传入对象文本
    // （形如 {"text":...,"blocks":[...]}），此处原样嵌入，不再加引号。
    if (format == "dict" && !data.empty() && data.front() == '{') {
        j += "\"data\":" + data + ",";
    } else {
        j += "\"data\":" + jsonStr(data) + ",";
    }
    j += "\"time\":" + num3(timeSec) + ",";
    j += "\"timestamp\":" + num3(ts);
    j += "}";
    return j;
}

std::string sessionToUmiJson(bool ok, const std::string& text,
                             const std::string& blocksJson,
                             double totalMs, double startTsUnix,
                             const std::string& error,
                             const std::string& format) {
    if (!ok) {
        // 引擎失败：Umi 契约里 data 为错误原因字符串，code 非 100/101。
        // 103 是本项目扩展码（Umi 只区分成功/无文本/失败），便于客户端区分
        // 「图里没字」与「引擎挂了」。
        return toUmiJson(kUmiEngineError, error.empty() ? std::string("识别失败") : error,
                         totalMs / 1000.0, startTsUnix, "text");
    }
    if (text.empty()) {
        // 无文本：Umi 用 101，data 为空串（text 格式）或空对象（dict 格式）。
        if (format == "dict") {
            return toUmiJson(kUmiNoText, std::string("{\"text\":\"\",\"blocks\":[]}"),
                             totalMs / 1000.0, startTsUnix, "dict");
        }
        return toUmiJson(kUmiNoText, std::string(), totalMs / 1000.0, startTsUnix, "text");
    }
    if (format == "dict") {
        // dict 格式：{"text":..., "blocks":[...]}——StarPie 兼容此形态。
        std::string obj = "{";
        obj += "\"text\":" + jsonStr(text) + ",";
        obj += "\"blocks\":" + (blocksJson.empty() ? std::string("[]") : blocksJson);
        obj += "}";
        return toUmiJson(kUmiOk, obj, totalMs / 1000.0, startTsUnix, "dict");
    }
    return toUmiJson(kUmiOk, text, totalMs / 1000.0, startTsUnix, "text");
}

// ══════════════════ OpenAI 兼容 ══════════════════

std::string stripDataUriPrefix(const std::string& uri) {
    // data URI 形态：data:[<mediatype>][;base64],<data>
    // 只认「以 data: 开头且含逗号」的输入；其余原样返回（宽容处理裸 base64，
    // 部分客户端会省略前缀直接发 base64）。
    if (uri.rfind("data:", 0) != 0) return uri;
    const size_t comma = uri.find(',');
    if (comma == std::string::npos) return uri;
    return uri.substr(comma + 1);
}

std::string extractOpenAiImageBase64(const std::string& requestJson) {
    // 实现策略：**纯字符串扫描**，不依赖 core/json_parse 的嵌套解析能力。
    //
    // 为什么不用 parseFlatObject：它对嵌套结构（messages 数组里套 content
    // 数组再套 image_url 对象）的 depth 计数有缺陷——数组以 depth=-1 起算，
    // 内部的 { 会让计数错位，导致「尾部存在多余数据」误报（2026-12-09 实测）。
    // 该解析器的设计目标是「扁平请求体键值提取」（见 json_parse.hpp 注释），
    // OpenAI 请求体是深层嵌套的，超出其范围。故这里自己扫描。
    //
    // 扫描规则：
    //   1. 定位 "image_url" 键（大小写敏感，OpenAI 规范如此）；
    //   2. 跳过冒号与空白，看值的首字符：
    //      · '{' → 对象形态，截取匹配的 '}' 后在其中找 "url" 的值；
    //      · '"' → 字符串形态（简化写法），直接取该字符串值；
    //   3. 值若是 data URI 则剥前缀；
    //   4. 多图时取**最后一张**（OCR 单图语义，与客户端「最新图为准」直觉一致）。
    //
    // 字符串值的提取复用 findStringIn（它内部借 parseFlatObject 解单个字符串
    // 值——单字符串是 parseFlatObject 能处理的形态，不涉及嵌套）。

    const std::string key = "\"image_url\"";
    std::string lastFound;
    size_t pos = 0;
    while ((pos = requestJson.find(key, pos)) != std::string::npos) {
        size_t i = pos + key.size();
        // 跳过键与值之间的空白与冒号
        while (i < requestJson.size() && requestJson[i] != ':') ++i;
        if (i >= requestJson.size()) { pos += key.size(); continue; }
        ++i;
        while (i < requestJson.size() && (requestJson[i] == ' ' || requestJson[i] == '\n'
                                       || requestJson[i] == '\r' || requestJson[i] == '\t')) ++i;
        if (i >= requestJson.size()) { pos += key.size(); continue; }

        if (requestJson[i] == '{') {
            // 对象形态：{"url": "..."}。截取到匹配的右花括号。
            int depth = 1;
            size_t j = i + 1;
            bool inStr = false;
            while (j < requestJson.size() && depth > 0) {
                const char c = requestJson[j];
                if (inStr) {
                    if (c == '\\') ++j;
                    else if (c == '"') inStr = false;
                } else if (c == '"') inStr = true;
                else if (c == '{') ++depth;
                else if (c == '}') --depth;
                ++j;
            }
            const std::string objText = requestJson.substr(i, j - i);
            const std::string url = findStringIn(objText, "url");
            if (!url.empty()) lastFound = stripDataUriPrefix(url);
            pos = (j > pos) ? j : pos + key.size();
            continue;
        }
        if (requestJson[i] == '"') {
            // 简化形态："image_url": "data:..."（直接字符串）
            const std::string val = findStringIn(requestJson.substr(i), "");
            // findStringIn 需要键名，这里改用直接扫描：从 i 开始取字符串字面量
            size_t j = i + 1;
            std::string lit = "\"";
            bool closed = false;
            while (j < requestJson.size()) {
                const char c = requestJson[j];
                if (c == '\\') { lit += c; if (j + 1 < requestJson.size()) { lit += requestJson[j + 1]; j += 2; } else ++j; continue; }
                if (c == '"') { lit += '"'; closed = true; ++j; break; }
                lit += c;
                ++j;
            }
            (void)val;
            if (closed) {
                // 解单个字符串字面量：借 parseFlatObject（单字符串是合法 JSON 值）
                auto r = json::parseFlatObject(lit);
                if (r.valid && !r.values.empty()) {
                    lastFound = stripDataUriPrefix(r.values.begin()->second);
                } else {
                    // 兜底：直接去掉首尾引号
                    lastFound = stripDataUriPrefix(lit.substr(1, lit.size() - 2));
                }
            }
            pos = (j > pos) ? j : pos + key.size();
            continue;
        }
        pos += key.size();
    }
    if (!lastFound.empty()) return lastFound;

    // 兜底：部分客户端把图放在 content 为纯字符串的 message 里
    //（{"role":"user","content":"data:image/png;base64,XXX"}）。
    const size_t cpos = requestJson.rfind("\"content\"");
    if (cpos != std::string::npos) {
        std::string c = findStringIn(requestJson.substr(cpos), "content");
        if (!c.empty() && c.find("base64,") != std::string::npos) {
            return stripDataUriPrefix(c);
        }
    }
    return {};
}

std::string extractOpenAiModel(const std::string& requestJson) {
    auto flat = json::parseFlatObject(requestJson);
    if (!flat.valid) return "ocr-qf";
    auto it = flat.values.find("model");
    if (it == flat.values.end() || it->second.empty()) return "ocr-qf";
    return it->second;
}

std::string toOpenAiJson(const std::string& id, const std::string& model,
                         long long created, const std::string& content,
                         double ms) {
    // usage 的 token 估算：OCR 无 token 概念，这里按字符粗略折算，
    // 只为让客户端的用量展示不为零。规则：
    //   · 多字节字符（UTF-8 首字节 >= 0xC0，含 CJK）按 1 字符 ≈ 1 token
    //   · 单字节字符按 4 字符 ≈ 1 token（OpenAI 英文经验值）
    // 估算只影响 usage 数字，不影响 content，文档中须标明。
    size_t single = 0, multi = 0;
    size_t i = 0;
    while (i < content.size()) {
        const unsigned char c = static_cast<unsigned char>(content[i]);
        if (c >= 0xC0) {
            // 多字节序列：按首字节判断长度，一次性跳过整个码点。
            // 注意防御性边界：截断的 UTF-8 不会越界（content 来自已解码字符串）。
            const size_t len = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
            ++multi;
            i += (i + len <= content.size()) ? len : 1;
        } else {
            ++single;
            ++i;
        }
    }
    const size_t tokens = multi + (single + 3) / 4;

    // prompt_tokens：图片按 OpenAI 的粗略惯例给固定估算（low detail 85）。
    // 本服务不解析图片分辨率，故用常量；completion_tokens 用识别文本估算。
    const long long promptTokens = 85;
    const long long completionTokens = static_cast<long long>(tokens);

    std::string j = "{";
    j += "\"id\":" + jsonStr(id) + ",";
    j += "\"object\":\"chat.completion\",";
    j += "\"created\":" + std::to_string(created) + ",";
    j += "\"model\":" + jsonStr(model) + ",";
    j += "\"choices\":[{";
    j += "\"index\":0,";
    j += "\"message\":{\"role\":\"assistant\",\"content\":" + jsonStr(content) + "},";
    j += "\"finish_reason\":\"stop\"";
    j += "}],";
    j += "\"usage\":{";
    j += "\"prompt_tokens\":" + std::to_string(promptTokens) + ",";
    j += "\"completion_tokens\":" + std::to_string(completionTokens) + ",";
    j += "\"total_tokens\":" + std::to_string(promptTokens + completionTokens);
    j += "},";
    // 非标准扩展字段：标注这是 OCR 结果而非模型生成，便于客户端/用户区分。
    // OpenAI 客户端会忽略未知字段，故不影响兼容性。
    j += "\"ocr_ms\":" + num3(ms) + ",";
    j += "\"ocr_engine\":true";
    j += "}";
    return j;
}

std::string toOpenAiErrorJson(const std::string& message, const std::string& type,
                              const std::string& code) {
    std::string j = "{\"error\":{";
    j += "\"message\":" + jsonStr(message) + ",";
    j += "\"type\":" + jsonStr(type.empty() ? std::string("invalid_request_error") : type) + ",";
    j += "\"code\":" + jsonStr(code) + ",";
    // param 字段 OpenAI 规范里可空，给 null 更符合惯例
    j += "\"param\":null";
    j += "}}";
    return j;
}

std::string makeChatCmplId() {
    // 8 位十六进制：用 time + 一个递增计数器混合，避免同秒内重复。
    // 不引入 <random>（避免全局种子问题），够用即可——id 只需唯一性便于日志排查。
    static unsigned int seq = 0;
    const unsigned long long mix =
        static_cast<unsigned long long>(std::time(nullptr)) * 131u
        + static_cast<unsigned long long>(++seq) * 7919u;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "chatcmpl-%08x", static_cast<unsigned int>(mix & 0xFFFFFFFFu));
    return std::string(buf);
}

} // namespace compat
} // namespace ocr_qf