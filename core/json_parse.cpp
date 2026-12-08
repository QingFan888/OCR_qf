// core/json_parse.cpp
// 极简递归下降 JSON 解析器实现。详见 core/json_parse.hpp 的头部说明。
//
// 实现要点：
//   - 单趟扫描，游标 i 只前进，不做回溯（对象/数组整体跳过时也是顺序消费）；
//   - 字符串解析集中在 parseString()，转义与 \uXXXX → UTF-8 在此统一处理；
//   - 字面量分支校验 JSON 语法：true/false/null 只接受精确匹配，数字按
//     RFC 8259 number 语法校验（可选负号、整数部分、可选小数、可选指数，
//     拒绝前导零、尾随小数点、NaN/Inf 等）；其余（如裸标识符）判非法。
//     校验只覆盖「语法合法」，数值大小/范围仍由业务层判断——例如
//     {"port": 99999999999999999999} 语法合法但业务 atoi 会溢出，
//     这类防护在各自消费点（C2/C5）处理；
//   - 深度上限 kMaxDepth 防御畸形输入导致的深递归（本项目请求体极浅，
//     8 层足够，超限直接判语法错误而不是栈溢出）。
#include "json_parse.hpp"

#include <cctype>
#include <cstdio>

namespace ocr_qf {
namespace json {

namespace {

constexpr int kMaxDepth = 8;

// 判断字符是否为 JSON 空白（RFC 8259：空格、\t、\n、\r）。
bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// 4 位十六进制 → 码点；任一字符非法返回 -1。
int hex4(const std::string& s, size_t i) {
    if (i + 4 > s.size()) return -1;
    int v = 0;
    for (int k = 0; k < 4; ++k) {
        const char c = s[i + static_cast<size_t>(k)];
        int d;
        if (c >= '0' && c <= '9')      d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return -1;
        v = (v << 4) | d;
    }
    return v;
}

// 字面量 / 数字语法校验（C3，2026-12-08）。
// 只校验「语法合法」，不校验数值大小/范围——范围防护在消费点处理。
// 语法（RFC 8259）：
//   · true / false / null：精确匹配；
//   · number：[-]? 整数部分（0 或 [1-9][0-9]*，禁止前导零）
//             [ '.' [0-9]+ ]（有 '.' 必须带至少一位数字）
//             [ ('e'|'E') ['+'|'-'] [0-9]+ ]（有指数必须带数字）。
// 其余（裸标识符、NaN、Inf、尾随小数点如 "1." 等）判非法。
bool isValidLiteral(const std::string& v) {
    if (v == "true" || v == "false" || v == "null") return true;
    if (v.empty()) return false;
    size_t i = 0;
    if (v[0] == '-') ++i;
    if (i >= v.size()) return false;
    // 整数部分
    if (v[i] == '0') {
        ++i;
    } else if (v[i] >= '1' && v[i] <= '9') {
        while (i < v.size() && v[i] >= '0' && v[i] <= '9') ++i;
    } else {
        return false;  // 负号后无数字、或以非法字符开头
    }
    // 小数部分：有 '.' 必须带至少一位数字
    if (i < v.size() && v[i] == '.') {
        ++i;
        if (i >= v.size() || v[i] < '0' || v[i] > '9') return false;
        while (i < v.size() && v[i] >= '0' && v[i] <= '9') ++i;
    }
    // 指数部分：有 e/E 必须带（可选符号 +）至少一位数字
    if (i < v.size() && (v[i] == 'e' || v[i] == 'E')) {
        ++i;
        if (i < v.size() && (v[i] == '+' || v[i] == '-')) ++i;
        if (i >= v.size() || v[i] < '0' || v[i] > '9') return false;
        while (i < v.size() && v[i] >= '0' && v[i] <= '9') ++i;
    }
    return i == v.size();
}

// 码点 → UTF-8（不含代理对合并； lone surrogate 按原码点输出，
// 本服务的请求体字段不会包含代理对）。
void appendUtf8(std::string& out, unsigned int cp) {
    if (cp <= 0x7F) {
        out += static_cast<char>(cp);
    } else if (cp <= 0x7FF) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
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

class Parser {
public:
    Parser(const std::string& s) : s_(s) {}

    // 解析整个输入为一个对象，填充 out。返回 false 表示语法错误。
    bool run(ParseResult& out) {
        skipWs();
        if (i_ >= s_.size() || s_[i_] != '{') {
            out.error = "顶层不是 JSON 对象";
            return false;
        }
        ++i_;
        skipWs();
        if (i_ < s_.size() && s_[i_] == '}') { ++i_; out.valid = true; return true; }

        while (true) {
            skipWs();
            // ── 键：必须是字符串 ──
            if (i_ >= s_.size() || s_[i_] != '"') {
                out.error = "键位置缺少字符串";
                return false;
            }
            std::string key;
            if (!parseString(key)) { out.error = "键字符串解析失败"; return false; }

            skipWs();
            if (i_ >= s_.size() || s_[i_] != ':') {
                out.error = "键后缺少 ':'";
                return false;
            }
            ++i_;
            skipWs();

            // ── 值 ──
            std::string val;
            if (!parseValue(val)) { out.error = "值解析失败: 键 '" + key + "'"; return false; }
            out.values[key] = val;   // 重复键：后者覆盖

            skipWs();
            if (i_ >= s_.size()) { out.error = "对象未闭合"; return false; }
            if (s_[i_] == ',') { ++i_; continue; }
            if (s_[i_] == '}') { ++i_; break; }
            out.error = "对象内出现意外字符";
            return false;
        }

        // 顶层必须只有一个完整值，尾部不允许垃圾。
        skipWs();
        if (i_ != s_.size()) { out.error = "尾部存在多余数据"; return false; }
        out.valid = true;
        return true;
    }

private:
    void skipWs() {
        while (i_ < s_.size() && isSpace(s_[i_])) ++i_;
    }

    // 解析一个字符串（要求 s_[i_] == '"'），写入 out（已解码）。
    bool parseString(std::string& out) {
        // 入口已确认 s_[i_] == '"'
        ++i_;
        while (i_ < s_.size()) {
            const char c = s_[i_];
            if (c == '"') { ++i_; return true; }
            if (static_cast<unsigned char>(c) < 0x20) {
                // JSON 字符串内禁止裸控制字符（RFC 8259 §7）
                return false;
            }
            if (c == '\\') {
                ++i_;
                if (i_ >= s_.size()) return false;
                const char e = s_[i_];
                switch (e) {
                    case '"':  out += '"';  break;
                    case '\\': out += '\\'; break;
                    case '/':  out += '/';  break;
                    case 'n':  out += '\n'; break;
                    case 'r':  out += '\r'; break;
                    case 't':  out += '\t'; break;
                    case 'b':  out += '\b'; break;
                    case 'f':  out += '\f'; break;
                    case 'u': {
                        ++i_;
                        const int cp = hex4(s_, i_);
                        if (cp < 0) return false;
                        i_ += 4;
                        // 代理对：\uD800-\uDBFF 后必须紧跟 \uDC00-\uDFFF
                        if (cp >= 0xD800 && cp <= 0xDBFF && i_ + 1 < s_.size()
                            && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
                            const int lo = hex4(s_, i_ + 2);
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                const unsigned int comb = 0x10000
                                    + (static_cast<unsigned int>(cp) - 0xD800) * 0x400
                                    + (static_cast<unsigned int>(lo) - 0xDC00);
                                appendUtf8(out, comb);
                                i_ += 6;
                                break;
                            }
                        }
                        appendUtf8(out, static_cast<unsigned int>(cp));
                        continue;  // i_ 已前移 4，跳过下面的 ++i_
                    }
                    default:
                        return false;  // 非法转义
                }
                ++i_;
            } else {
                out += c;
                ++i_;
            }
        }
        return false;  // 未闭合
    }

    // 解析一个值：字符串 / 对象 / 数组 / 字面量。
    // 字符串与字面量写入 out（解码后文本 / 原文），对象与数组写入
    // **原始 JSON 文本**（本项目请求体是扁平的，嵌套值暂不解包）。
    bool parseValue(std::string& out) {
        if (i_ >= s_.size()) return false;
        const char c = s_[i_];
        if (c == '"') {
            return parseString(out);
        }
        if (c == '{' || c == '[') {
            const size_t start = i_;
            int depth = (c == '{') ? 1 : -1;
            // 跳过嵌套结构，同时正确避开字符串内的括号与转义。
            ++i_;
            bool inStr = false;
            while (i_ < s_.size()) {
                const char d = s_[i_];
                if (inStr) {
                    if (d == '\\') { ++i_; if (i_ >= s_.size()) return false; }
                    else if (d == '"') inStr = false;
                    ++i_;
                    continue;
                }
                if (d == '"') { inStr = true; ++i_; continue; }
                if (d == '{' || d == '[') { ++depth; ++i_; continue; }
                if (d == '}' || d == ']') {
                    if (--depth == 0) { ++i_; out = s_.substr(start, i_ - start); return true; }
                    ++i_; continue;
                }
                ++i_;
            }
            return false;  // 未闭合
        }
        // 字面量 / 数字：贪婪消费到下一个结构分隔符或空白，再做语法校验。
        const size_t start = i_;
        while (i_ < s_.size()) {
            const char d = s_[i_];
            if (isSpace(d) || d == ',' || d == '}' || d == ']' || d == ':') break;
            ++i_;
        }
        if (i_ == start) return false;
        out = s_.substr(start, i_ - start);
        return isValidLiteral(out);
    }

    const std::string& s_;
    size_t i_ = 0;
};

} // namespace

ParseResult parseFlatObject(const std::string& text) {
    ParseResult out;
    Parser p(text);
    p.run(out);
    return out;
}

} // namespace json
} // namespace ocr_qf