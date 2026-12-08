// core/diag_switch.hpp
// 诊断日志全局开关（P2-5）。
//
// 背景：诊断日志有两套实现——app/diag_log.hpp（GUI/截图管线用）与
// engines/onnx/ort_engine.cpp 的 refineDiagLog（引擎内 refine 路径用）。
// 两者原本都「始终开启、无上限」。P2-5 要求：
//   · 开关：diag.enabled 配置控制，默认关闭；
//   · 上限：单文件 2MB 自动轮转。
//
// 本头提供跨层共享的开关状态（inline 全局变量，C++17 保证唯一），
// 由配置加载方（GUI ui_state.cpp / CLI / HTTP main）调用 setDiagEnabled；
// 各日志实现读取 isDiagEnabled 决定是否写盘。
//
// 放在 core/ 而非 app/ 的原因：ort_engine.cpp（engines 层）不应依赖
// app 层头文件；开关是纯状态，无 Win32 依赖（GetFileAttributesEx 等
// 仍留在各自实现里）。
#pragma once

namespace ocr_qf {

// 诊断日志是否开启（默认关闭）。
inline bool& diagEnabledSlot() {
    static bool v = false;
    return v;
}

inline void setDiagEnabled(bool on) { diagEnabledSlot() = on; }
inline bool isDiagEnabled() { return diagEnabledSlot(); }

// 单文件上限（字节）：超过则轮转为 .log.1。
inline constexpr long long kDiagMaxLogBytes = 2LL * 1024 * 1024;

} // namespace ocr_qf