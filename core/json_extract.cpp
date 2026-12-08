// core/json_extract.cpp
// 引擎层 JSON 字段提取工具实现（M1 收敛，语义与旧四处实现一致）。
// 详见 json_extract.hpp 的分工说明。
#include "json_extract.hpp"
#include "pipe_utils.hpp"   // appendUtf8：\uXXXX → UTF-8
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace ocr_qf {
namespace {

// 跳过键冒号后的空白（空格/tab）。旧实现中 tiny/paddle 只跳空格、
// ai/translators 跳空格+tab——本实现取超集（都跳），行为不劣于任一旧版。
inline void skipWs(const std::string& s, size_t& p) {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
}

} // namespace

std::string jsonExtractString(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\":";
    size_t p = json.find(pat);
    if (p == std::string::npos) return "";
    p += pat.size();
    skipWs(json, p);
    if (p >= json.size() || json[p] != '"') return "";
    ++p;
    std::string out;
    while (p < json.size()) {
        const char c = json[p];
        if (c == '"') break;
        if (c == '\\' && p + 1 < json.size()) {
            const char n = json[p + 1];
            if (n == 'u' && p + 5 < json.size()) {
                // \uXXXX：4 位十六进制码点 → UTF-8（与旧实现一致）
                appendUtf8(out, static_cast<unsigned int>(
                    std::strtoul(json.substr(p + 2, 4).c_str(), nullptr, 16)));
                p += 6; continue;
            }
            // 常见转义还原；其余 \x 原样输出 x（与旧实现一致）
            out += (n == 'n' ? '\n' : n == 't' ? '\t' : n == 'r' ? '\r' : n);
            p += 2; continue;
        }
        out += c; ++p;
    }
    return out;
}

int jsonExtractNumber(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\":";
    size_t p = json.find(pat);
    if (p == std::string::npos) return -1;
    p += pat.size();
    skipWs(json, p);
    // 若值是字符串形式（引号包裹的数字），剥掉开引号再读
    if (p < json.size() && json[p] == '"') ++p;
    int val = 0;
    bool any = false;
    while (p < json.size() && std::isdigit(static_cast<unsigned char>(json[p]))) {
        val = val * 10 + (json[p] - '0');
        ++p; any = true;
    }
    return any ? val : -1;
}

std::string jsonExtractArray(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\":";
    size_t p = json.find(pat);
    if (p == std::string::npos) return "";
    p += pat.size();
    // 跳到 '['（键与数组之间可能有空白）
    while (p < json.size() && json[p] != '[') ++p;
    if (p >= json.size()) return "";
    const size_t st = p;
    int depth = 0;
    for (; p < json.size(); ++p) {
        if (json[p] == '[') ++depth;
        else if (json[p] == ']') { --depth; if (!depth) { ++p; break; } }
    }
    return json.substr(st, p - st);
}

std::vector<OcrBlock> jsonParseBlocks(const std::string& arrayText) {
    std::vector<OcrBlock> blocks;
    size_t p = 0;
    while ((p = arrayText.find('{', p)) != std::string::npos) {
        const size_t e = arrayText.find('}', p);
        if (e == std::string::npos) break;
        const std::string obj = arrayText.substr(p, e - p + 1);
        OcrBlock b;
        b.text = jsonExtractString(obj, "text");
        // score：浮点置信度（缺失/非法时 atof 返回 0.0，与旧实现一致）
        const size_t sp = obj.find("\"score\":");
        if (sp != std::string::npos) {
            b.confidence = std::atof(obj.c_str() + sp + 8);
        }
        // box：[[x1,y1],[x2,y2],...] → 外接矩形。
        // 修复（M1，2026-12-08）：旧实现（tiny/paddle 各自一份）用
        // 「obj[q+1]=='['」判断内层点，只命中第一个点（外层 [ 后紧跟内层 [），
        // 后续 [x,y] 因前一个字符是 , 或 ] 而被跳过 → bbox 退化为单点。
        // 现改为：先定位 box 值的整个数组（配对 ]），再逐个解析内层 [x,y]。
        const size_t bp = obj.find("\"box\":");
        if (bp != std::string::npos) {
            // 定位 box 值的开括号与配对闭括号
            size_t q = obj.find('[', bp);
            if (q != std::string::npos) {
                int depth = 0;
                size_t arrEnd = std::string::npos;
                for (size_t k = q; k < obj.size(); ++k) {
                    if (obj[k] == '[') ++depth;
                    else if (obj[k] == ']') { --depth; if (!depth) { arrEnd = k; break; } }
                }
                if (arrEnd != std::string::npos) {
                    int mnX = 1000000000, mnY = 1000000000, mxX = -1000000000, mxY = -1000000000;
                    // 在 [q+1, arrEnd) 范围内逐个找内层 [x,y]
                    size_t pos = q + 1;
                    while (pos < arrEnd) {
                        const size_t lb = obj.find('[', pos);
                        if (lb == std::string::npos || lb >= arrEnd) break;
                        const size_t rb = obj.find(']', lb);
                        if (rb == std::string::npos || rb > arrEnd) break;
                        const size_t comma = obj.find(',', lb);
                        if (comma != std::string::npos && comma < rb) {
                            const int x = std::atoi(obj.substr(lb + 1, comma - lb - 1).c_str());
                            const int y = std::atoi(obj.substr(comma + 1, rb - comma - 1).c_str());
                            mnX = std::min(mnX, x); mnY = std::min(mnY, y);
                            mxX = std::max(mxX, x); mxY = std::max(mxY, y);
                        }
                        pos = rb + 1;
                    }
                    // 哨兵值未被替换说明无有效点
                    if (mnX != 1000000000) {
                        b.x = mnX; b.y = mnY; b.w = mxX - mnX; b.h = mxY - mnY;
                    }
                }
            }
        }
        blocks.push_back(b);
        p = e + 1;
    }
    return blocks;
}

} // namespace ocr_qf