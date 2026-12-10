// core/ocr_engine.hpp
// OCR 引擎抽象接口 + 注册表工厂（可扩展引擎架构，2026-12-09 重构）。
//
// ── 架构说明：如何接入一个新引擎 ──
// 本文件只定义「引擎是什么」（IOcrEngine 接口）与「引擎从哪里来」
// （注册表 + 工厂）。所有引擎实现放在 engines/<name>/ 下，通过
// registerOcrEngine() 在启动时登记，core 层不 include 任何具体引擎头文件。
//
// 接入步骤（以新引擎 "Foo" 为例）：
//   1. 在 engines/foo/ 实现 IOcrEngine 四个纯虚函数；
//   2. 在 config/app_config.hpp 的 EngineType 枚举末尾追加 Foo，
//      并在 config/app_config.cpp 的 strToEngine / engineToStr 补映射；
//   3. 在引擎工厂实现文件（见 core/ocr_engine.cpp 或独立编译单元）
//      调用 registerOcrEngine("foo", +[](const AppConfig& c){ return std::make_unique<FooEngine>(); });
//      —— 推荐做法是新建 engines/foo/foo_register.cpp 之类的自注册单元，
//      并把它加进 CMakeLists 的 OCRQF_ENGINE_SOURCES 列表；
//   4. 在 kEngineNames（core/session.hpp 与 app/ui/ui_names.hpp）末尾追加名字；
//   5. 跑 session_json_test：名字表项数 == 枚举项数的契约断言会自动守护。
//
// 历史：tiny（Python 子进程）/ paddle（外部 exe）两条路线于 2026-12-09 移除，
// 当时 createOcrEngine 是硬编码 switch；现改为注册表模式，新增引擎不再
// 需要改动 core 层的 switch。
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "types.hpp"
#include "../config/app_config.hpp"

namespace ocr_qf {

// ── OCR 引擎抽象接口 ──
// 约定：
//   · start 可重复调用幂等语义由实现自定（调用方保证同名引擎不重复 start）；
//   · recognize 在 start 成功后调用；失败时 OcrResult.ok=false 且 error 非空；
//   · stop 必须可安全重复调用（析构前调用方可能已 stop）。
class IOcrEngine {
public:
    virtual ~IOcrEngine() = default;
    // 启动引擎（加载模型/拉起子进程），成功返回 true
    virtual bool start(const AppConfig& cfg) = 0;
    // 停止引擎并释放资源
    virtual void stop() = 0;
    // 识别图片字节（PNG/BMP），返回统一结果
    virtual OcrResult recognize(const std::vector<unsigned char>& image_data) = 0;
    // 引擎名（与 kEngineNames 中对应项一致，小写）
    virtual std::string name() const = 0;
    // 上一次 recognize 内部「二次识别（rec refine）」的耗时（毫秒）。
    // 2026-12-10 L2：性能卡「详细指标」要展示二次识别耗时，但它发生在
    // recognize 内部，外部无法直接计时——由引擎在 recognize 里计时并写入，
    // 调用方（doWork）识别后读回。默认 0.0：无二次识别概念/未启用的引擎
    // 无需实现；有该概念的引擎（onnx）在 recognize 末尾覆盖写。
    virtual double lastRefineMs() const { return 0.0; }
};

// ── 引擎工厂函数类型 ──
// 输入 AppConfig，输出引擎实例（允许返回 nullptr 表示「当前配置下不可用」）。
using OcrEngineFactory = std::function<std::unique_ptr<IOcrEngine>()>;

// ── 注册表 ──
// 按「引擎名」（小写，与 kEngineNames 一致）登记工厂。
// 注册通常发生在静态初始化阶段（自注册单元）或 createOcrEngine 首次调用前。
// 返回 false 表示名字已存在（重复注册视为错误配置）。
bool registerOcrEngine(const std::string& name, OcrEngineFactory factory);

// ── 工厂：根据配置中的 engine 字段创建引擎实例 ──
// 内部经 engineName(cfg) 得到名字后查注册表；未注册/名字非法返回 nullptr。
// 调用方（session/UI）需对 nullptr 做错误处理（报「引擎不可用」）。
std::unique_ptr<IOcrEngine> createOcrEngine(const AppConfig& cfg);

// ── 只读查询：注册表中当前登记的引擎名（升序），供测试/诊断 ──
std::vector<std::string> registeredOcrEngines();

} // namespace ocr_qf