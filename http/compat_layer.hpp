// http/compat_layer.hpp
// 外部客户端兼容层（2026-12-09，方案 3「标准化」）。
//
// 目标：让 OCR_qf 的 HTTP 接口「说通用语」——第三方工具不改代码即可直连。
// 本文件只做**协议形状转换**，不做 OCR：图片解码与识别仍由 core/session
// 负责，这里把各种客户端的请求/响应格式映射到内部契约上。
//
// 覆盖两种生态：
//   · Umi-OCR 兼容（POST /api/ocr）
//     StarPie 等工具的「自定义 HTTP」默认指向 Umi 格式，填本服务 URL 即可用。
//   · OpenAI 兼容（POST /v1/chat/completions）
//     StarPie 的「AI 视觉大模型」、各类 AI 工具认这个端点。
//     **重要限制**：OCR_qf 是 OCR 引擎，不是视觉大模型（无 VLM）。
//     本端点只返回识别出的纯文本；客户端若选择 LaTeX / Markdown 表格 /
//     互译等「输出解析模式」，得到的是 OCR 原文而非模型生成的内容。
//     该限制必须写进对外文档（docs/API_REFERENCE.md），否则用户会以为坏了。
//
// 设计约束：全部为纯函数，不依赖 Winsock / 引擎 / OpenCV / 全局状态，
// 因此可链接进独立测试目标做契约回归（沿用 http_util 的抽取思路）。
#pragma once

#include <string>
#include <vector>

namespace ocr_qf {
namespace compat {

// ══════════════════ 一、Umi-OCR 兼容 ══════════════════
// 依据 Umi-OCR 官方 HTTP 接口手册（v2.1.0+）：
//   请求  {"base64": "<无 data: 前缀>", "options": {...}}
//   响应  {"code": 100, "data": <text 时为字符串>, "time": 秒, "timestamp": 秒}
//   code：100 成功 / 101 图中无文本 / 其余为失败
//
// 注意字段名是 base64（不是 base64_data），且**不带** data:image/png;base64,
// 前缀——但本服务的实现对此宽容：带前缀也能识别（见 extractImageDataUri）。

// Umi 状态码常量（对外契约的一部分，勿随意改动数值）。
constexpr int kUmiOk = 100;          // 成功
constexpr int kUmiNoText = 101;      // 识别成功但图中无文本
constexpr int kUmiBadImage = 102;    // 图片解码失败 / 缺字段（Umi 未定义此码，本项目扩展）
constexpr int kUmiEngineError = 103; // 引擎识别失败（同上，本项目扩展）

// 构造 Umi 格式响应。
//   code    状态码（见上常量）
//   data    data 字段内容：code==100 且 format=text 时为纯文本字符串；
//           失败时为错误原因字符串（与 Umi 行为一致：data 为 string）
//   timeSec 识别耗时（秒，浮点）；Umi 契约要求秒，内部 SessionResult 是毫秒
//   ts      任务开始时间戳（Unix 秒）
//   format  "text"（默认）或 "dict"：dict 时 data 为对象
//           {"text":..., "blocks":[{"text","confidence","box"}]}
//           —— StarPie 兼容 data 为字符串或 {"text":...} 两种返回，故 dict 也安全。
std::string toUmiJson(int code, const std::string& data, double timeSec,
                      double ts, const std::string& format = "text");

// 便捷封装：由内部识别结果直接生成 Umi 响应。
// 自动处理 100 / 101 / 103 的映射与 ms→s 换算。
// blocksJson 为已序列化的 blocks 数组文本（dict 格式用），text 格式下忽略。
std::string sessionToUmiJson(bool ok, const std::string& text,
                             const std::string& blocksJson,
                             double totalMs, double startTsUnix,
                             const std::string& error,
                             const std::string& format = "text");

// ══════════════════ 二、OpenAI 兼容 ══════════════════
// 依据 OpenAI Chat Completions 规范（vision 多模态部分）：
//   请求  {"model":"...", "messages":[{"role":"user",
//          "content":[{"type":"image_url","image_url":{"url":"data:image/png;base64,..."}}]}]}
//   响应  {"id","object","created","model","choices":[{"index","message",
//          "finish_reason"}],"usage":{"prompt_tokens","completion_tokens","total_tokens"}}
//
// 本服务只取 messages 中**最后一张** image_url 的 data URI（OCR 是单图语义；
// 多图请分别调用）。文本 part 与历史消息一并忽略——OCR_qf 不做对话。

// 从 OpenAI 请求体 JSON 中提取图片的 base64 内容。
// 支持两种 content 形态：
//   · 数组：[{"type":"image_url","image_url":{"url":"data:...;base64,XXX"}}]
//   · 字符串：直接是 data URI 或裸 base64（部分客户端的简化写法）
// 返回值是**去掉 data: 前缀后的纯 base64**；找不到图片返回空串。
// 实现说明：不引入完整 JSON 解析器——用 core/json_parse 的扁平解析拿到
// messages 的原始数组文本，再在其中定位 image_url 的 url 字段。
std::string extractOpenAiImageBase64(const std::string& requestJson);

// 从请求体中提取 model 字段（缺省 "ocr-qf"）。
std::string extractOpenAiModel(const std::string& requestJson);

// 剥离 data URI 前缀：输入 "data:image/png;base64,XXXX" → 输出 "XXXX"；
// 输入不含逗号或不含 base64 标记时原样返回（宽容处理裸 base64）。
std::string stripDataUriPrefix(const std::string& uri);

// 构造 OpenAI Chat Completions 响应。
//   id       响应 id（如 "chatcmpl-ocr-xxxx"）
//   model    回显的模型名
//   created  Unix 秒
//   content  识别出的文本
//   ms       本次耗时（毫秒），用于换算 usage 的伪 token 数
//
// usage 说明：OpenAI 客户端普遍用 total_tokens 做计费/限流展示。OCR 没有
// token 概念，这里给**估算值**（按字符数折算，中文按 1 字 ≈ 1 token、
// 英文按 4 字符 ≈ 1 token 的粗略比例），仅为让客户端不显示空白/零值。
// 该估算不参与任何计费逻辑，文档中须标明是估算。
std::string toOpenAiJson(const std::string& id, const std::string& model,
                         long long created, const std::string& content,
                         double ms);

// 构造 OpenAI 风格的错误响应（带 error 对象，符合 OpenAI 错误规范）。
//   messageType  错误类型（invalid_request_error / server_error 等）
//   code         机器可读码（可空）
std::string toOpenAiErrorJson(const std::string& message, const std::string& type,
                              const std::string& code);

// 生成请求 id："chatcmpl-" + 8 位十六进制随机串（与 OpenAI 的 id 前缀习惯一致）。
std::string makeChatCmplId();

} // namespace compat
} // namespace ocr_qf