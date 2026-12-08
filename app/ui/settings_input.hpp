#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// settings_input.hpp — 设置页数值输入的「解析 + 钳制 + 写回」纯逻辑。
// 从 ui_widgets.hpp 的 addClampedInput::onChange 抽出（2026-12-08 闪退修复）。
//
// 为什么单独成头：本文件**不依赖 EUI-NEO**，只依赖 AppState 与 <functional>，
// 因此可以进 ctest 做回归。GUI 目标本身不参与 CI（需 EUI-NEO SDK），而
// 「输入数字即闪退」正是发生在这一小块逻辑上，必须能被自动化测试覆盖。
//
// ── 闪退根因记录（2026-12-08）──
// 症状：设置页数值框（分块块大小 / 二次识别阈值 / 推理线程数）里输入或删除
// 原有数字立刻闪退；重启后配置回到默认值。
//
// 初判是 std::stoi 对空串抛 invalid_argument —— 但实测 catch(...) 能接住，
// 不是崩溃原因。真正原因是**悬垂引用**：
//   · EUI-NEO 是 retained-mode，onChange 存进 Element 后**跨帧存活**；
//   · 原实现按引用捕获了 compose() 栈上的对象：field 指向 RenderState rs
//     的成员（rs 是 snapshotState 的局部快照，帧结束即析构），ctx 本身也是
//     栈上临时对象；
//   · 用户真正敲键盘时早已离开注册回调的那一帧 → 回调读写已释放的栈内存
//     → 闪退。「重启变默认」是次生现象：闪退发生在 saveConfig 的 ofstream
//     已截断文件但未写完之后，config.ini 半截 → loadConfig 遇坏行 return
//     false → 整份配置回退默认。
//
// 修复：字段访问一律经 AppState*（活在 Ui::StateStore 中，跨帧稳定）间接
// 寻址，回调只按值捕获指针；解析/钳制委派本文件的纯函数。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_state.hpp"

#include <functional>
#include <string>

namespace app {
namespace widgets {

// 「解析 + 钳制 + 写回」三步合一，不向外抛异常。
//   · 返回 false：解析失败（空串 / 非数字 / 溢出），**配置保持不变**；
//   · 返回 true ：已按 clampFn 钳制并写回 st。
// parseFn 抛出的 invalid_argument / out_of_range 在此收敛为 false，
// 调用方无需再包 try/catch。
//
// 注意：本函数不持有 st 的引用超过自身调用期（参数按引用传入，但同步使用、
// 不保存），因此可安全地被跨帧存活的回调调用 —— 只要调用方传的是
// AppState*（StateStore 中）而非栈上临时对象。
template <typename T>
bool applyClampedInput(AppState& st, const std::string& text,
                       void (*setter)(AppState&, T),
                       const std::function<T(const std::string&)>& parseFn,
                       const std::function<T(T)>& clampFn) {
    T parsed{};
    try {
        parsed = parseFn(text);
    } catch (...) {
        return false;   // 空串 / 非数字 / 越界：不改配置
    }
    setter(st, clampFn(parsed));
    return true;
}

} // namespace widgets
} // namespace app