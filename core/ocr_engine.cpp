// core/ocr_engine.cpp
// OCR 引擎工厂实现
#include "ocr_engine.hpp"
#include "../engines/tiny/tiny_engine.hpp"
#include "../engines/paddle/paddle_engine.hpp"
#include "../engines/ai/ai_engine.hpp"
#include "../engines/onnx/ort_engine.hpp"

namespace ocr_qf {

std::unique_ptr<IOcrEngine> createOcrEngine(const AppConfig& cfg) {
    switch (cfg.engine) {
        case EngineType::Tiny:   return std::make_unique<TinyEngine>();
        case EngineType::Paddle: return std::make_unique<PaddleEngine>();
        case EngineType::AI:     return std::make_unique<AIEngine>();
        case EngineType::Onnx:   return std::make_unique<OnnxEngine>();
    }
    return nullptr;
}

} // namespace ocr_qf
