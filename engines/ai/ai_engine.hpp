#pragma once
#include "../../core/ocr_engine.hpp"
#include "../../core/types.hpp"
#include "../../config/app_config.hpp"
#include <string>
#include <vector>

namespace ocr_qf {

class AIEngine : public IOcrEngine {
public:
    bool start(const AppConfig& cfg) override;
    void stop() override;
    std::string name() const override;
    OcrResult recognize(const std::vector<unsigned char>& pngBytes) override;

    // ── 低置信块按块复核（2026-12-10 新增，供 GUI 编排层调用）──
    // 输入若干「块小图」PNG 字节（与 outTexts 等长），一次 HTTP 请求
    // 携带全部图片，模型按编号逐张输出识别文本。
    // 返回 ok=true 时 outTexts[i] 为第 i 张图的识别文本（可能为空串，
    // 表示模型认为该图无文字）；ok=false 时 error 为失败原因，
    // outTexts 内容不保证。
    // 实现要点：图片按顺序编号（图 1/图 2/...），system prompt 要求
    // 每图一行「编号. 文本」；解析按行首编号匹配，缺行视为空串。
    // 与 recognize 的区别：recognize 是整图单文本（带 NULL 哨兵），
    // 本接口是多图批量编号输出（无哨兵——每张图独立判定）。
    // stats（可选，2026-12-10 L3）：回填请求侧统计——httpMs（HTTP 往返
    // 耗时）、bodyBytes（请求体字节，含 base64 图片）。失败路径同样回填
    // 已发生的量（bodyBytes 始终有值；httpMs 在失败时为已耗时段）。
    struct RegionStats {
        double httpMs = 0.0;      // HTTP 往返耗时（组体后到响应读完）
        double bodyBytes = 0.0;   // 请求体字节（base64 后体积，≈上传量）
    };
    bool recognizeRegions(const std::vector<std::vector<unsigned char>>& pngList,
                          std::vector<std::string>& outTexts,
                          std::string& error,
                          RegionStats* stats = nullptr);

private:
    AppConfig cfg_;
};

} // namespace ocr_qf
