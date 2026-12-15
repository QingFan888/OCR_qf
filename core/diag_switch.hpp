// core/diag_switch.hpp
// 诊断日志全局开关（P2-5）。
//
// 背景：诊断日志历史上曾有两套实现——app/diag_log.hpp（GUI/截图管线用）与
// 引擎层的 refineDiagLog（时在 ort_engine.cpp，2026-12-09 移至 ort_refine.cpp）。
// 两者原本都「始终开启、无上限」。P2-5 要求：
//   · 开关：diag.enabled 配置控制，默认关闭；
//   · 上限：单文件 2MB 自动轮转。
// B5 归一（2026-12-15）：refineDiagLog 已改为转发 app/diag_log.hpp 的
// diag::dlog 单 writer（ort_refine.cpp 里重复的 fopen/轮转代码已删）；
// 本头文件只保留跨层共享的开关状态与轮转常量，语义不变。
//
// 本头提供跨层共享的开关状态（inline 全局变量，C++17 保证唯一），
// 由配置加载方（GUI ui_state.cpp / CLI / HTTP main）调用 setDiagEnabled；
// 单 writer（app/diag_log.hpp）读取 isDiagEnabled 决定是否写盘。
//
// 放在 core/ 而非 app/ 的原因：开关是纯状态，无 Win32 依赖——config 层
// （CLI/HTTP/DLL 都链接）不经 app 层头文件即可读写开关；
// GetFileAttributesEx 等 Win32 细节留在 app/diag_log.hpp。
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
