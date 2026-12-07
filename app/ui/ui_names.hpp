#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_names.hpp — GUI 共用名称表：引擎 / 翻译后端 / 输入源。
// 状态栏文本（ui_state.cpp）、识别页引擎分段（ui_recognize_page.cpp）共用，
// 集中定义避免多处各写一份导致不一致。
// ─────────────────────────────────────────────────────────────────────────────

namespace app {

inline constexpr const char* kEngineNames[] = {"tiny", "paddle", "ai", "onnx"};
inline constexpr const char* kBackendNames[] = {"mymemory", "onlineapi", "localhttp", "llamacpp"};
inline constexpr const char* kSourceNames[] = {"截图", "剪贴板图", "剪贴板文字"};
inline constexpr const char* kAiProviderNames[] = {"OpenAiCompatible", "Doubao", "Kimi", "Zhipu", "Ollama"};

} // namespace app