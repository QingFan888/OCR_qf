// core/ocr_engine.hpp
// OCR 引擎抽象接口及工厂
#pragma once
#include <memory>
#include <string>
#include <vector>
#include "types.hpp"
#include "../config/app_config.hpp"

namespace ocr_qf {

// OCR 引擎抽象接口
class IOcrEngine {
public:
    virtual ~IOcrEngine() = default;
    // 启动引擎（加载模型/拉起子进程），成功返回 true
    virtual bool start(const AppConfig& cfg) = 0;
    // 停止引擎并释放资源
    virtual void stop() = 0;
    // 识别图片字节（PNG/BMP），返回统一结果
    virtual OcrResult recognize(const std::vector<unsigned char>& image_data) = 0;
    // 引擎名
    virtual std::string name() const = 0;
};

// 工厂：根据配置中的 engine 字段创建引擎实例
std::unique_ptr<IOcrEngine> createOcrEngine(const AppConfig& cfg);

} // namespace ocr_qf
