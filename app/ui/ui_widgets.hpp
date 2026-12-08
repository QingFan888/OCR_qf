#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_widgets.hpp — 通用 UI 构件：卡片容器、说明文字、ⓘ 悬停提示浮层、
// 输入框（可选带提示）、复选框（带提示）、格式化辅助。
// 从原 app/main.cpp 的 compose 内联 lambda 提升为独立函数（2026-12-07 重构）。
// 行为与原内联版本一致；提示浮层（addInfo）保留原注释中的层级/zIndex 设计说明。
// ─────────────────────────────────────────────────────────────────────────────

// 包含顺序约定：SDK 头（eui_neo.h）必须先于任何 <windows.h>。
// Windows SDK rpcndr.h 有 `#define small char`，若先包含 <windows.h> 再包含
// SDK theme.h，其 `float small = 6.0f;` 会被宏替换成 `float char`（C2632）。
// 本头文件的 Style::th 需要 SDK 的 ThemeColorTokens，故在此显式包含；
// ui_state.hpp 自身不使用 SDK 类型，其内部的 <windows.h> 放在其后无影响。
#include "eui_neo.h"
#include "app/ui/ui_state.hpp"
#include "app/ui/settings_input.hpp"

#include <functional>
#include <string>

namespace app {
namespace widgets {

// 主题与字号缩放：所有构件共用。
struct Style {
    // SDK 主题 token（由 main.cpp 从 app::UiTheme.palette 逐字段转换：
    // 背景/表面/文字/边框/primary + 明暗标记；metrics 尺寸用 SDK 默认值）
    const components::theme::ThemeColorTokens& th;
    const core::Color& thAccent; // 文字强调色（主题导出，各主题已按 WCAG AA 调好对比度）
    const core::Color& warn;     // 警示色（主题导出，低可信度/疑似 l1 高亮）
    float fs;                    // 用户可调基准字号（ui.font_size）
};

// ── 设置项写回回调：字段写回 + saveConfig（加 g_stateMtx 锁）+ 可选刷新 ──
// addInput / addCheckboxWithTip / slider 的 onChange 统一走这里，
// 避免每个页面各自重复写「锁 + saveConfig + requestUpdate」样板。
struct SetCtx {
    AppState* st;               // GUI 全局状态（含 cfg）
    int& tipZ;                  // ⓘ 浮层 zIndex 递减计数器（跨卡片共享）
    bool refresh = true;        // 写回后是否 requestUpdate（滑块/复选框=true，文本输入=false 避免打断输入）
};

// 按基准字号等比缩放：scaledFont(fs, base) = base * (fs / 13.0f)
float scaledFont(float fs, float base);

// ── 卡片内缩（padding）单一来源 ──
// addCard 的 padding 与页面 inW 推导必须使用同一个值，否则卡片内容会
// 超出卡片边界（贴边溢出）。此常量是唯一权威定义，addCard 内部与
// main.cpp 的 inW 计算都引用它，禁止再各自写死数字。
// 16px：在 12px（显得局促）与 20px（挤占内容横向空间）之间的折中，
// 保证控件与卡片边框之间有明确的呼吸间距。
constexpr float kCardInset = 16.0f;

// ── 通用卡片容器：标题 + 主体 ──
// 卡片内容容器是 Stack（子节点叠放）：标题与主体必须放进同一个 Column 才会
// 纵向排列，否则两者会重叠在同一行。
void addCard(eui::Ui& ui, const std::string& id, const char* title,
             const Style& style, float width, std::function<void()> body);

// 说明文字（灰色小字，自动换行）
void hint(eui::Ui& ui, const char* id, const char* text, const Style& style);

// ⓘ + 悬停提示
// ⓘ = 圆环(O) + 下方实心圆点，构成标准 ⓘ 图标。
// 圆环 rect 是悬停源：必须设置 state colors（正常透明 / 悬停淡色），
// 否则 hasStateColors 为 false，Runtime 不会驱动 hoverBlend，tooltip 永不显隐。
// tooltip 是 ignoreLayout 浮层，由 hoverOpacityFrom(ⓘid) 控制显隐：悬停 ⓘ 时淡入、移出淡出。
// 二者都作为「字段列」的浮层子节点，位置相对该列原点，不占用布局空间。
// 层级：tooltip 的 zIndex 用递减计数器（文档序越靠前的行越高）。
// 原因：若各行 tooltip 同 zIndex，stable_sort 保持文档序，行 N 的 tooltip
// 仍画在行 N+1 之前 → 被下一行文字盖住。递减后行 N 的 tooltip 永远画在
// 后续行之后，且 subtreeMaxZIndex 传播到 scroll .content 层，可盖过后续卡片。
// tipZ 为调用方维护的递减计数器（跨卡片共享，避免同卡片多行互相覆盖）。
// rowH/tipTopY：ⓘ 所在行高与浮层顶部 Y（相对字段列原点）。
void addInfo(eui::Ui& ui, const char* id, const char* tip, float rowH, float tipTopY,
             const Style& style, float inW, int& tipZ);

// 标签 + 输入框（写入当前作用域，由调用处决定父容器）。
// 绑定 string& 字段：onChange 时写回字段并 saveConfig（加 g_stateMtx 锁）。
// ctx.refresh=false（默认）：文本输入不主动刷新界面，避免打断输入。
// 带 tip 时包一层列，ⓘ/tooltip 作为该列浮层子节点（与 addInfo 写法一致）。
void addInput(eui::Ui& ui, const char* id, const char* label, std::string& field,
              const Style& style, float inW, const SetCtx& ctx, const char* tip = "");

// 数值输入框（int/float 语义）+ 钳制 + ⓘ 提示（2026-12-08，P1-C1 抽取）。
// 设置页原有三段逐字重复的「手动构造输入框 + try/catch 解析 + clampXxx 钳制 +
// saveConfig」样板（det_tile_size / rec_refine_threshold / rec_intra_threads），
// 本函数把该样板收口为单一实现：
//   · 显示值 = getter()，初始值写入输入框；
//   · onChange：parseFn 解析文本，失败不改动配置；成功后经 clampFn 钳制
//     （钳制规则与 loadConfig/saveConfig 的 validateConfig 共用同一批 clamp
//     函数，改范围只改一处），再经 setter 写回并落盘；
//   · 元素 ID：输入框 = id，标签 = id + ".label"，包装列 = id + ".wrap"
//     （与 addInput 的 ID 约定一致，retained-mode 跨帧识别不受影响）。
//
// ⚠ 为什么用 getter/setter 而不是 T& field（2026-12-08 闪退修复）：
//   EUI-NEO 是 retained-mode，onChange 存进 Element 后**跨帧存活**，用户真正
//   敲键盘时早已离开注册回调的那一帧。若按引用捕获 compose() 栈上的对象，
//   回调触发时引用已悬垂 —— 读写释放的栈内存，表现为输入数字/删除数字即闪退。
//   因此字段访问一律经 ctx.st（AppState*，活在 Ui::StateStore 里，跨帧稳定）
//   间接寻址：getter/setter 内部自己取 st，回调只按值捕获指针。
//   注：addInput 收的是 std::string& 且调用方传的都是 AppState 成员（st 的
//   字段），引用本身跨帧有效，故不受此问题影响。
//
// 解析/钳制的纯逻辑在 app/ui/settings_input.hpp::applyClampedInput
//（独立头，不依赖 EUI-NEO，由 app/settings_input_test.cpp 回归覆盖）。

template <typename T>
void addClampedInput(eui::Ui& ui, const std::string& id, const char* label,
                     T (*getter)(const AppState&),
                     void (*setter)(AppState&, T),
                     std::function<T(const std::string&)> parseFn,
                     std::function<T(T)> clampFn,
                     const Style& style, float inW, const SetCtx& ctx,
                     const char* placeholder, const char* tip);

// 复选框 + 悬停提示：包一层列，ⓘ/tooltip 作为该列浮层子节点。
// onChange 回调由调用方提供（通常写 cfg + saveConfig + requestUpdate）。
void addCheckboxWithTip(eui::Ui& ui, const char* id, const char* label, bool checked,
                        std::function<void(bool)> onChange, const char* tip,
                        const Style& style, float inW, int& tipZ);

template <typename T>
void addClampedInput(eui::Ui& ui, const std::string& id, const char* label,
                     T (*getter)(const AppState&),
                     void (*setter)(AppState&, T),
                     std::function<T(const std::string&)> parseFn,
                     std::function<T(T)> clampFn,
                     const Style& style, float inW, const SetCtx& ctx,
                     const char* placeholder, const char* tip) {
    const auto& th = style.th;
    // AppState* 按值捕获：它指向 Ui::StateStore 中的对象，跨帧稳定。
    // ctx 本身是调用栈上的临时对象，绝不能按引用捕获（见上方 ⚠ 说明）。
    AppState* st = ctx.st;
    // 包装列：标签 + 输入框 + ⓘ 浮层（与 addInput 带 tip 的写法一致）。
    // 元素 ID 约定：列 = id + ".wrap"，标签 = id + ".label"，输入框 = id。
    ui.column(id + ".wrap").width(inW).gap(8.0f)
       .content([&] {
        ui.text(id + ".label")
           .text(label).fontSize(scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto in = components::input(ui, id);
        {
            // 显示值：本帧内读一次字段生成初始文本（int 用 %d、float 用 %.2f
            // 等，由 T 决定）。渲染期 st 有效，可安全直接访问。
            const std::string disp = [&]() -> std::string {
                char buf[32];
                const T cur = getter(*st);
                if constexpr (std::is_same_v<T, int>) {
                    std::snprintf(buf, sizeof(buf), "%d", cur);
                } else {
                    std::snprintf(buf, sizeof(buf), "%.2f", cur);
                }
                return buf;
            }();
            in.size(inW, 34.0f).fontSize(scaledFont(style.fs, 13.0f))
              .value(disp).placeholder(placeholder).theme(th);
        }
        // onChange：解析失败不改动配置；成功则钳制 + 写回 + 落盘。
        // 只按值捕获 st 与三个可调用对象，不捕获任何栈上对象的引用。
        // 解析/钳制细节委派 applyClampedInput（纯函数，可单测）。
        in.onChange([st, setter, parseFn, clampFn](const std::string& v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            if (applyClampedInput<T>(*st, v, setter, parseFn, clampFn))
                ocr_qf::saveConfig(exeDir() + "config.ini", st->cfg);
        });
        in.build();
        if (tip && tip[0]) addInfo(ui, id.c_str(), tip, 16.0f, 16.0f, style, inW, ctx.tipZ);
       })
       .build();
}

// 毫秒 -> "1.234 s" / "456 ms"，便于阅读
std::string fmtMs(double ms);

// 可信度 [0,1] -> 百分比文本（无块信息时返回 "—"）
std::string fmtConfidence(const RenderState& rs);

} // namespace widgets
} // namespace app