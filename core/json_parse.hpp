// core/json_parse.hpp
// 极简递归下降 JSON 解析器（纯逻辑，零依赖，可独立单测）。
//
// 背景（2026-12-08，P0-3）：HTTP 服务原用「子串查找」提取字段
// （json.find("\"" + key + "\"")），存在真实正确性缺陷：
//   1. 字段名互为子串时误命中——请求体含 "my_image_base64" 时，
//      查找 "image_base64" 会命中该键的后半段；
//   2. 字符串值内部出现的 "key" 文本也会被当作键命中；
//   3. 输入未闭合时返回「已解析部分」而非报错，静默产生错误数据。
// 本文件改为按 JSON 语法逐字符解析，只有处于「对象键位置」的键才参与匹配。
//
// 设计取舍：不做完整 JSON Schema 校验，只保证
//   - 键匹配严格（跳过字符串/转义，只在对象内取键）；
//   - 值类型有限支持（string / bool / number / null）；
//   - 字面量/数字做语法校验（C3，2026-12-08）：true/false/null 精确匹配，
//     数字按 RFC 8259 number 语法校验（拒绝前导零、尾随小数点、NaN 等），
//     裸标识符判非法——语法错误整体视为解析失败（调用方回 400）。
//     数值大小/范围不在本层防护（如 {"port": 99999999999999999999}
//     语法合法但会溢出业务 atoi），由各自消费点处理；
//   - 嵌套对象与数组被整体跳过（本项目的请求体是扁平的，
//     嵌套值按需再扩展 parseValue 即可）。
#pragma once

#include <string>
#include <unordered_map>

namespace ocr_qf {
namespace json {

// 解析结果。
//   - valid=false 表示整体语法错误（调用方应返回 400），此时 values 无意义；
//   - 顶层不是对象时 valid 仍为 true，但 values 为空（字段查找自然失败）。
struct ParseResult {
    bool valid = false;
    std::unordered_map<std::string, std::string> values;
    // 语法错误时的人可读原因（用于日志，不回传给客户端）。
    std::string error;
};

// 解析一个扁平 JSON 对象，提取所有「键 → 原始值文本」映射。
//
// 值文本的规整规则（与调用方约定）：
//   - 字符串：返回**解码后**的内容（\" \\ \n \t \r \b \f \/ \uXXXX 已还原，
//     \uXXXX 输出 UTF-8 字节）；
//   - true / false / null：返回对应字面量小写原文（"true"/"false"/"null"）；
//   - 数字：返回去掉首尾空白的原文（如 "123"、"1.5e3"）；
//   - 对象 / 数组：返回原始 JSON 文本（未解码），供调用方按需再解析。
//
// 重复键：后出现的覆盖先出现的（与多数解析器一致）。
//
// 注意：本函数只吃「一个完整 JSON 值」。若输入尾部有额外垃圾
// （如 "{} extra"），valid=false——HTTP 请求体理应是一个完整 JSON。
ParseResult parseFlatObject(const std::string& text);

// 便捷封装：解析失败返回空映射（调用方无法区分「没有字段」与「语法错误」，
// 需要区分时请用 parseFlatObject）。
inline std::unordered_map<std::string, std::string> parseFlatObjectSafe(
        const std::string& text) {
    auto r = parseFlatObject(text);
    return r.valid ? std::move(r.values)
                   : std::unordered_map<std::string, std::string>{};
}

// 从已解析结果中取字段；未找到或值为 null 时返回空串（与旧 jsonField 语义一致，
// 便于平滑替换调用点）。
inline std::string findValue(const std::unordered_map<std::string, std::string>& values,
                             const std::string& key) {
    auto it = values.find(key);
    if (it == values.end()) return {};
    if (it->second == "null") return {};
    return it->second;
}

} // namespace json
} // namespace ocr_qf