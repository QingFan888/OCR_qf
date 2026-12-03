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

private:
    AppConfig cfg_;
};

} // namespace ocr_qf
