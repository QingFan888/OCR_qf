// core/ocr_engine.cpp
// OCR 引擎注册表与工厂实现（2026-12-09 重构：硬编码 switch → 注册表）。
#include "ocr_engine.hpp"
#include "session.hpp"   // engineName(cfg)：EngineType → 引擎名
// 内置引擎头（仅工厂实现文件 include，接口头保持引擎无关）
#include "../engines/ai/ai_engine.hpp"
#include "../engines/onnx/ort_engine.hpp"

#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace ocr_qf {
namespace {

// 注册表：引擎名（小写）→ 工厂函数。
// 写保护用互斥量；读路径（createOcrEngine）在注册完成后只读，
// 但为简单起见统一加锁（引擎创建是低频操作，锁开销可忽略）。
std::unordered_map<std::string, OcrEngineFactory>& registry() {
    static std::unordered_map<std::string, OcrEngineFactory> m;
    return m;
}
std::mutex& registryMutex() {
    static std::mutex m;
    return m;
}

// ── 内置引擎的懒注册 ──
// 在首次 createOcrEngine 时一次性登记当前所有内置引擎。
// 之所以不用「各引擎自注册静态对象」：本项目每个可执行目标都单独编译
// 引擎源文件，静态自注册单元需逐目标维护；懒注册集中在工厂一处，
// 增删引擎只改本文件 + CMake 的 OCRQF_ENGINE_SOURCES，行为等价。
void registerBuiltinEngines() {
    static bool done = false;
    if (done) return;
    done = true;
    // 名字必须与 kEngineNames（core/session.hpp）一一对应。
    registerOcrEngine("ai",   [] { return std::make_unique<AIEngine>(); });
    registerOcrEngine("onnx", [] { return std::make_unique<OnnxEngine>(); });
    // 接入新引擎：在这里加一行，或改用独立自注册编译单元（见 ocr_engine.hpp 说明）。
}

} // namespace

bool registerOcrEngine(const std::string& name, OcrEngineFactory factory) {
    std::lock_guard<std::mutex> lk(registryMutex());
    auto& m = registry();
    if (m.find(name) != m.end()) return false;  // 重复注册
    m.emplace(name, std::move(factory));
    return true;
}

std::unique_ptr<IOcrEngine> createOcrEngine(const AppConfig& cfg) {
    registerBuiltinEngines();
    const std::string name = engineName(cfg);
    OcrEngineFactory factory;
    {
        std::lock_guard<std::mutex> lk(registryMutex());
        auto it = registry().find(name);
        if (it == registry().end()) return nullptr;
        factory = it->second;
    }
    return factory ? factory() : nullptr;
}

std::vector<std::string> registeredOcrEngines() {
    registerBuiltinEngines();
    std::lock_guard<std::mutex> lk(registryMutex());
    std::vector<std::string> out;
    out.reserve(registry().size());
    for (const auto& kv : registry()) out.push_back(kv.first);
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace ocr_qf