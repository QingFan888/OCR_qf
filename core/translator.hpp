// core/translator.hpp
// 翻译器抽象接口及工厂
#pragma once
#include <memory>
#include <string>
#include "types.hpp"
#include "../config/app_config.hpp"

namespace ocr_qf {

// 翻译器抽象接口
class ITranslator {
public:
    virtual ~ITranslator() = default;
    // 启动（加载配置），成功返回 true
    virtual bool start(const AppConfig& cfg) = 0;
    virtual void stop() = 0;
    // 翻译：text 原文，src/tgt 语言码
    virtual TranslateResult translate(const std::string& text,
                                       const std::string& src,
                                       const std::string& tgt) = 0;
    virtual std::string name() const = 0;
};

// 工厂：根据配置中的 translate_backend 字段创建翻译器
std::unique_ptr<ITranslator> createTranslator(const AppConfig& cfg);

} // namespace ocr_qf
