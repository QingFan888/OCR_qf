// core/translator.cpp
// 翻译后端工厂实现
#include "translator.hpp"
#include "../engines/translate/translators.hpp"

namespace ocr_qf {

std::unique_ptr<ITranslator> createTranslator(const AppConfig& cfg) {
    switch (cfg.translate_backend) {
        case TranslateBackend::MyMemory:  return std::make_unique<MyMemoryTranslator>();
        case TranslateBackend::OnlineApi: return std::make_unique<OnlineApiTranslator>();
        case TranslateBackend::LocalHttp: return std::make_unique<LocalHttpTranslator>();
        case TranslateBackend::LlamaCpp:  return std::make_unique<LlamaCppTranslator>();
    }
    return nullptr;
}

} // namespace ocr_qf
