#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_names.hpp — GUI 共用名称表：引擎 / 翻译后端 / 输入源。
// 状态栏文本（ui_state.cpp）、识别页引擎分段（ui_recognize_page.cpp）共用，
// 集中定义避免多处各写一份导致不一致。
// ─────────────────────────────────────────────────────────────────────────────

namespace app {

// 2026-12-09：tiny/paddle 路线移除。新增引擎时在末尾追加，
// 与 core/session.hpp 的 kEngineNames、EngineType 枚举保持同步
//（session_json_test 用例 6 校验一致性）。
inline constexpr const char* kEngineNames[] = {"ai", "onnx"};
inline constexpr const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};
inline constexpr const char* kSourceNames[] = {"截图", "剪贴板图", "剪贴板文字"};

} // namespace app