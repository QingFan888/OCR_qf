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

// ── 设置页行式列表布局常量（2026-12-11 桌面端改版，单一来源）──
// 与桌面端原型一致：行高 46（触控目标 ≥44）、左列占 52%、控件定宽。
// 放在头文件是因为 numRow 模板实现（下方）需要引用 kControlW；
// .cpp 里的构件实现同样引用这些常量，禁止再各自写死。
constexpr float kRowMinH      = 46.0f;  // 单行最小高度（触控目标 ≥44）
constexpr float kLeftColFrac  = 0.52f;  // 左列（标题+说明）占行宽比例
constexpr float kRowGap       = 12.0f;  // 左列与右控件的间距
constexpr float kControlW     = 210.0f; // 输入框/数值框固定宽
constexpr float kSliderW      = 120.0f; // 滑块宽
constexpr float kChipW        = 56.0f;  // 数值 chip 宽
constexpr float kSwitchTrackW = 40.0f;  // 开关轨道宽
constexpr float kSwitchTrackH = 22.0f;  // 开关轨道高

// ── 间距节奏（2026-12-11 UI 审查修复，单一来源）──
// 审查实测：旧版「分组标题↔首行」33px、「行↔行」9~12px 混用，节奏失衡。
// 统一为两档：组内行间距 kGroupRowGap、组与组之间 kGroupGap。
// 行内边距由 settingRow 自身 minHeight 提供，组容器 gap 只负责组间空白。
constexpr float kGroupRowGap  = 0.0f;   // 组内相邻行间距（行高 46 已含呼吸空间）
constexpr float kGroupGap     = 14.0f;  // 分组与分组之间的间距
constexpr float kGroupLabelMb = 6.0f;   // 分组标题与其下首行的间距

// ── 导航项尺寸（2026-12-11 UI 审查修复）──
// 审查实测：旧版 40px 高 + 2px 间距，低于桌面端 44px 触控目标且过密易误点。
constexpr float kNavItemH     = 44.0f;  // 导航项高（触控目标 ≥44）
constexpr float kNavItemGap   = 4.0f;   // 导航项间距

// ── 控件右缘对齐（2026-12-11 UI 审查修复）──
// 审查实测：分段控件/滑块/开关右缘相差约 13px，控件列没有统一右对齐基线。
// settingRow 的右控件列加此右内边距，让所有控件右缘对齐到同一基线。
constexpr float kControlRightPad = 8.0f;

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

// numRow 模板实现（依赖上方 addClampedInput 的 applyClampedInput 纯逻辑）。
// 行式布局：左侧标题+说明，右侧数值输入框（定宽 kControlW）。
// 元素 ID：行 = id，标题 = id+".title"，说明 = id+".sub"，输入框 = id+".in"。
template <typename T>
void numRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
            T (*getter)(const AppState&),
            void (*setter)(AppState&, T),
            std::function<T(const std::string&)> parseFn,
            std::function<T(T)> clampFn,
            const char* placeholder,
            const Style& style, float rowW, bool last) {
    // getter/setter/parseFn/clampFn 均为函数指针或无捕获 lambda，可按值捕获。
    // 显示值本帧读一次（渲染期 live 有效）。
    const std::string disp = [&]() -> std::string {
        char buf[32];
        const T cur = getter(g_appState);
        if constexpr (std::is_same_v<T, int>) {
            std::snprintf(buf, sizeof(buf), "%d", cur);
        } else {
            std::snprintf(buf, sizeof(buf), "%.2f", cur);
        }
        return buf;
    }();
    settingRow(ui, id, title, sub, style, rowW, last,
        [&](eui::Ui& ui2, float) {
            auto in = components::input(ui2, id + ".in");
            in.size(kControlW, 32.0f).fontSize(scaledFont(style.fs, 12.0f))
              .value(disp).placeholder(placeholder ? placeholder : "").theme(style.th);
            // ⚠ 跨帧回调：只按值捕获 setter/parseFn/clampFn（无捕获，安全），
            // 不捕获任何栈上对象。落盘走 mutateConfigNow（内部先 flush 旧快照）。
            in.onChange([setter, parseFn, clampFn](const std::string& v) {
                app::mutateConfigNow([v, setter, parseFn, clampFn](AppState& st) {
                    applyClampedInput<T>(st, v, setter, parseFn, clampFn);
                }, false);   // refresh=false：数值框输入不打断
            });
            in.build();
        });
}

// 复选框 + 悬停提示：包一层列，ⓘ/tooltip 作为该列浮层子节点。
// onChange 回调由调用方提供（通常写 cfg + saveConfig + requestUpdate）。
void addCheckboxWithTip(eui::Ui& ui, const char* id, const char* label, bool checked,
                        std::function<void(bool)> onChange, const char* tip,
                        const Style& style, float inW, int& tipZ);

// ═══════════════════════════════════════════════════════════════════════════
// 设置页改版构件（2026-12-11，桌面端原型：侧栏导航 + 分组行式列表）
// 设计参照主流设置页（Windows 11 / macOS / iOS 分组表 / Material 3）：
//   · 行式布局「标题 + 说明在左、控件在右」；
//   · 分组小标题 + 细分隔线建立排版层级；
//   · 控件统一右对齐、固定宽度，颜色只用于交互态与状态。
// 以下构件均渲染在「调用方提供的父容器」内（通常是分类面板的 column），
// 自身不建外层容器，由调用方决定纵向排列与间距。
// ═══════════════════════════════════════════════════════════════════════════

// 分组小标题（12px、次级文字色、左对齐）。用于行式列表内部分组。
void groupLabel(eui::Ui& ui, const char* id, const char* text, const Style& style);

// 水平细分隔线（0.5px 视觉，用 1px 边框色矩形，宽度填满父容器）。
void divider(eui::Ui& ui, const char* id, const Style& style);

// 设置行容器：横向布局，左侧「标题(+说明)」、右侧控件，垂直居中，
// 底部带细分隔线（last=false 时）。控件以 lambda 注入右侧。
//   title   行标题（13px、主文字色、可换行）
//   sub     行说明（11px、次级文字色、可换行；空串则不渲染）
//   control 右侧控件（在 row 的右半区构建）
//   last    true 时不画底部分隔线（行的最后一条）
// 返回行内容区可用宽度（= rowW - 左列宽 - 间距），供控件定宽。
float settingRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
                 const Style& style, float rowW, bool last,
                 std::function<void(eui::Ui&, float)> control);

// 开关行：settingRow 的特化——右侧是 components::toggleSwitch。
// onToggle 由调用方提供（写 cfg，通常 mutateConfigNow）。
void switchRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
               bool checked, std::function<void(bool)> onToggle,
               const Style& style, float rowW, bool last);

// 数值行：settingRow 的特化——右侧是「滑块 + 数值 chip」。
// 滑块走 onChange 防抖落盘（mutateConfigDefer），数值 chip 实时显示当前值。
void sliderRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
               float value, float rangeMin, float rangeMax, float step,
               const char* unit, std::function<void(float)> onValue,
               const Style& style, float rowW, bool last);

// 文本输入行：settingRow 的特化——右侧是 components::input。
// 写回走 mutateConfigNow（refresh=false，不打断输入）。
void inputRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
              std::string& field, const char* placeholder,
              const Style& style, float rowW, bool last);

// 数值输入行（int/float 语义 + 钳制）：settingRow 的特化——右侧是数值输入框。
// 解析/钳制/落盘复用 addClampedInput 的纯逻辑（settings_input.hpp 的
// applyClampedInput），回调只按值捕获 getter/setter/parseFn/clampFn，
// 不捕获任何栈上对象（跨帧回调安全，见 addClampedInput 的 ⚠ 说明）。
template <typename T>
void numRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
            T (*getter)(const AppState&),
            void (*setter)(AppState&, T),
            std::function<T(const std::string&)> parseFn,
            std::function<T(T)> clampFn,
            const char* placeholder,
            const Style& style, float rowW, bool last);

// 操作行：settingRow 的特化——右侧是操作按钮（重启/退出/打开目录等）。
// 按钮用 components::button（danger=true 时警示色文字，用于「恢复默认」）。
void actionRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
               const char* btnText, unsigned int btnIcon, bool danger, bool enabled,
               std::function<void()> onAction,
               const Style& style, float rowW, bool last);

// 侧栏导航项：整行按钮，左侧图标（icon 字体 codepoint）+ 文字。
// selected 决定高亮（primary 色底 + primary 文字）。onClick 切换分类。
void navItem(eui::Ui& ui, const std::string& id, unsigned int iconCode, const char* text,
             bool selected, std::function<void()> onClick,
             const Style& style, float itemW, float itemH);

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
        // 2026-12-11 重构：落盘收口到 mutateConfigNow（内部先 flush 旧快照，
        // 杜绝防抖队列旧值覆盖）。mutateConfigNow 内部持 g_stateMtx，
        // applyClampedInput 是纯函数（只操作传入的 AppState&），可在回调内调用。
        // 只按值捕获 setter/parseFn/clampFn，不捕获任何栈上对象的引用。
        in.onChange([setter, parseFn, clampFn](const std::string& v) {
            app::mutateConfigNow([v, setter, parseFn, clampFn](AppState& st) {
                applyClampedInput<T>(st, v, setter, parseFn, clampFn);
            }, false);   // refresh=false：数值框输入不打断，提示延迟到下次刷新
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