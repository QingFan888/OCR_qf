// engines/translate/translators.hpp
// 四种翻译后端实现（继承 core/translator.hpp 的 ITranslator）
#pragma once
#include "../../core/translator.hpp"
#include "../../core/types.hpp"
#include "../../config/app_config.hpp"
#include <string>

namespace ocr_qf {

// 后端 1：MyMemory 免费接口
class MyMemoryTranslator : public ITranslator {
public:
    bool start(const AppConfig& cfg) override;
    void stop() override;
    TranslateResult translate(const std::string& text,
                              const std::string& src,
                              const std::string& tgt) override;
    std::string name() const override { return "mymemory"; }
private:
    AppConfig cfg_;
};

// 后端 2：在线 API（OpenAI 兼容 chat/completions）
class OnlineApiTranslator : public ITranslator {
public:
    bool start(const AppConfig& cfg) override;
    void stop() override;
    TranslateResult translate(const std::string& text,
                              const std::string& src,
                              const std::string& tgt) override;
    std::string name() const override { return "onlineapi"; }
private:
    AppConfig cfg_;
};

// 后端 3：本地 HTTP（Ollama / LM Studio，OpenAI 兼容）
class LocalHttpTranslator : public ITranslator {
public:
    bool start(const AppConfig& cfg) override;
    void stop() override;
    TranslateResult translate(const std::string& text,
                              const std::string& src,
                              const std::string& tgt) override;
    std::string name() const override { return "localhttp"; }
private:
    AppConfig cfg_;
};

// 后端 4：llama.cpp GGUF 本地推理（管道调用 llama-cli）
class LlamaCppTranslator : public ITranslator {
public:
    bool start(const AppConfig& cfg) override;
    void stop() override;
    TranslateResult translate(const std::string& text,
                              const std::string& src,
                              const std::string& tgt) override;
    std::string name() const override { return "llamacpp"; }
private:
    AppConfig cfg_;
    void* process_ = nullptr;  // HANDLE
};

} // namespace ocr_qf
