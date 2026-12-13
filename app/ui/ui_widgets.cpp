// ─────────────────────────────────────────────────────────────────────────────
// ui_widgets.cpp — 通用 UI 构件实现。声明见 ui_widgets.hpp。
// 从原 app/main.cpp compose 内联 lambda 提升为独立函数（2026-12-07 重构），
// 渲染行为与原内联版本逐行一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_widgets.hpp"
#include "config/app_config.hpp"

#include <cstdio>

namespace app {
namespace widgets {

float scaledFont(float fs, float base) {
    return base * (fs / 13.0f);
}

void addCard(eui::Ui& ui, const std::string& id, const char* title,
             const Style& style, float width, std::function<void()> body) {
    const auto& th = style.th;
    auto c = components::card(ui, id);
    // 内边距统一走 kCardInset（ui_widgets.hpp 单一来源）：addCard 的 padding
    // 与 main.cpp 的 inW 推导共用同一常量，杜绝两处数值不一致导致内容贴边。
    // 16px 保证控件与卡片边框之间有明确呼吸间距（用户反馈 12px 仍显贴边）。
    c.width(width).padding(kCardInset).theme(th);
    c.content([&] {
        // 卡片内容容器是 Stack（子节点叠放）：标题与主体必须放进
        // 同一个 Column 才会纵向排列，否则两者会重叠在同一行。
        auto col = ui.column(id + ".col")
            .width(core::SizeValue::fill()).gap(10.0f);
        col.content([&] {
            // 标题用中性文字色（700 加粗已足够突出）：参照 Umi-OCR「标签中性、
            // 颜色只给交互态」原则，强调色不再铺满所有标题，避免视觉焦点混乱。
            ui.text(id + ".title")
                .text(title).fontSize(scaledFont(style.fs, 14.0f)).fontWeight(700)
                .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
                .color(style.th.text)
                .horizontalAlign(core::HorizontalAlign::Left).build();
            auto bodyCol = ui.column(id + ".body")
                .width(core::SizeValue::fill()).gap(8.0f)
                .alignItems(core::Align::CENTER);
            bodyCol.content(body).build();
        });
        col.build();
    });
    c.build();
}

void hint(eui::Ui& ui, const char* id, const char* text, const Style& style) {
    const auto& th = style.th;
    ui.text(id).text(text).fontSize(scaledFont(style.fs, 12.0f))
       .width(core::SizeValue::fill()).wrap(true)
       .color(components::theme::withOpacity(th.text, 0.62f)).build();
}

void addInfo(eui::Ui& ui, const char* id, const char* tip, float rowH, float tipTopY,
             const Style& style, float inW, int& tipZ) {
    const auto& th = style.th;
    const float infoSize = 16.0f;
    const float ringX = inW - infoSize - 2.0f;
    const float ringY = (rowH - infoSize) * 0.5f;
    const core::Color idleFill = components::theme::color(0.0f, 0.0f, 0.0f, 0.0f);
    const core::Color hoverFill = components::theme::withAlpha(style.thAccent, 0.16f);
    const core::Color pressedFill = components::theme::withAlpha(style.thAccent, 0.28f);
    // 圆环（O）：透明填充 + 强调色描边；悬停时淡色填充（驱动 hoverBlend）
    ui.rect(std::string(id) + ".info")
        .ignoreLayout(true)
        .x(ringX).y(ringY)
        .size(infoSize, infoSize).radius(infoSize * 0.5f)
        .states(idleFill, hoverFill, pressedFill)
        .border(1.2f, style.thAccent)
        .build();
    // 圆点（i 的下半）：实心小圆，叠在圆环内下方
    const float dot = 3.2f;
    ui.rect(std::string(id) + ".info.dot")
        .ignoreLayout(true)
        .x(ringX + (infoSize - dot) * 0.5f).y(ringY + infoSize - dot - 3.5f)
        .size(dot, dot).radius(dot * 0.5f)
        .color(style.thAccent)
        .build();
    auto tipBg = th.dark
        ? core::mixColor(th.surface, components::theme::color(0.0f, 0.0f, 0.0f), 0.18f)
        : components::theme::color(1.0f, 1.0f, 1.0f, 0.96f);
    ui.stack(std::string(id) + ".tip")
        .ignoreLayout(true)
        .x(0.0f).y(tipTopY)
        .width(core::SizeValue::fill()).padding(6.0f)
        .zIndex(--tipZ)
        .hoverOpacityFrom(std::string(id) + ".info")
        .content([&] {
            ui.rect(std::string(id) + ".tip.bg")
                .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                .color(tipBg).radius(6.0f)
                .border(1.0f, components::theme::withOpacity(th.border, 0.76f))
                .shadow(12.0f, 4.0f, components::theme::color(0.0f, 0.0f, 0.0f, 0.16f))
                .build();
            ui.text(std::string(id) + ".tip.text")
                .text(tip).fontSize(scaledFont(style.fs, 11.0f))
                .width(core::SizeValue::fill()).wrap(true)
                .color(components::theme::withOpacity(th.text, 0.92f))
                .horizontalAlign(core::HorizontalAlign::Left)
                .build();
        })
        .build();
}

void addInput(eui::Ui& ui, const char* id, const char* label, std::string& field,
              const Style& style, float inW, const SetCtx& ctx, const char* tip) {
    const auto& th = style.th;
    // 标签 + 输入框，写入当前作用域（由调用处决定父容器）
    auto buildInputPair = [&]() {
        ui.text(std::string(id) + ".label")
            .text(label).fontSize(scaledFont(style.fs, 12.0f))
            .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
            .color(components::theme::withOpacity(th.text, 0.72f))
            .horizontalAlign(core::HorizontalAlign::Left).build();
        auto in = components::input(ui, id);
        in.size(inW, 34.0f).fontSize(scaledFont(style.fs, 13.0f))
          .value(field).placeholder(label).theme(th);
        // ⚠ 跨帧回调严禁引用捕获 ctx（2026-12-10 闪退修复）。
        // EUI-NEO 是 retained-mode，onChange 存进 Element 后跨帧存活；ctx 是
        // renderSettingsPage 栈上的局部对象，用户真正敲键盘时它早已析构，
        // 引用捕获会导致读写释放的栈内存 → 闪退（与 2026-12-08 数值框同款根因）。
        // 修法：compose 期把 ctx 里回调真正用到的两个值取出，按值捕获。
        //   · ctx.st      → AppState*，活在 Ui::StateStore 中，跨帧稳定，可安全捕获；
        //   · ctx.refresh → bool，按值拷贝，与 ctx 生命周期解耦。
        // field 本身是 AppState 成员（std::string&），引用跨帧有效，可继续引用捕获。
        const bool doRefresh = ctx.refresh;
        // 2026-12-11 重构：落盘收口到 mutateConfigNow（内部先 flush 旧快照，
        // 杜绝防抖队列旧值覆盖本次输入）。field 是 g_appState.cfg 成员的
        // std::string&，引用跨帧稳定，可在回调里继续引用捕获。
        in.onChange([&field, doRefresh](const std::string& v) {
            // v 按值捕获进内层 lambda（拷贝一份）：v 是回调的 const& 参数，
            // 回调返回后引用即失效，内层必须持有副本。
            app::mutateConfigNow([&field, v](AppState&) {
                field = v;
            }, doRefresh);
        });
        in.build();
    };
    if (tip && tip[0]) {
        // 带说明：包一层列，ⓘ/tooltip 作为该列的浮层子节点
        ui.column(std::string(id) + ".wrap").width(inW).gap(8.0f)
            .content([&] {
                buildInputPair();
                addInfo(ui, id, tip, 16.0f, 16.0f, style, inW, ctx.tipZ);
            })
            .build();
    } else {
        buildInputPair();
    }
}

void addCheckboxWithTip(eui::Ui& ui, const char* id, const char* label, bool checked,
                        std::function<void(bool)> onChange, const char* tip,
                        const Style& style, float inW, int& tipZ) {
    const auto& th = style.th;
    // 复选框 + 悬停提示：包一层列，ⓘ/tooltip 作为该列的浮层子节点
    ui.column(std::string(id) + ".wrap").width(inW).gap(8.0f)
        .content([&] {
            auto chk = components::checkbox(ui, id);
            chk.text(label).checked(checked)
                .size(inW, 32.0f).fontSize(scaledFont(style.fs, 13.0f)).theme(th);
            chk.onChange(onChange);
            chk.build();
            addInfo(ui, id, tip, 32.0f, 32.0f, style, inW, tipZ);
        })
        .build();
}

// ═══════════════════════════════════════════════════════════════════════════
// 设置页改版构件实现（2026-12-11）。见 ui_widgets.hpp 对应声明的说明。
// 布局常量（kRowMinH/kLeftColFrac/kRowGap/kControlW/kSliderW/kChipW/
// kSwitchTrackW/kSwitchTrackH）统一在 ui_widgets.hpp 定义（numRow 模板
// 实现需要引用 kControlW），此处直接引用，不再重复定义。
// ═══════════════════════════════════════════════════════════════════════════

void groupLabel(eui::Ui& ui, const char* id, const char* text, const Style& style) {
    // margin.bottom：分组标题与其下首行之间留 kGroupLabelMb 呼吸间距
    //（2026-12-11 UI 审查修复：旧版标题与首行粘连、与上一组又离得过远，
    // 节奏 9/12/33px 混用；现统一为「标题下 6px + 组间 14px」两档）。
    ui.text(id).text(text).fontSize(scaledFont(style.fs, 12.0f)).fontWeight(500)
       .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
       .margin(0.0f, 0.0f, 0.0f, kGroupLabelMb)
       .color(components::theme::withOpacity(style.th.text, 0.55f))
       .horizontalAlign(core::HorizontalAlign::Left).build();
}

void divider(eui::Ui& ui, const char* id, const Style& style) {
    ui.rect(id).width(core::SizeValue::fill()).height(1.0f)
       .color(components::theme::withOpacity(style.th.border, 0.6f)).build();
}

float settingRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
                 const Style& style, float rowW, bool last,
                 std::function<void(eui::Ui&, float)> control) {
    const auto& th = style.th;
    const float leftW = rowW * kLeftColFrac;
    const float controlAreaW = std::max(0.0f, rowW - leftW - kRowGap);
    // minHeight(kRowMinH)：保证单行至少 46px 高（触控目标 ≥44）。
    // 2026-12-11 UI 审查修复：旧版行高完全由内容决定，「标题+说明」双行时
    // 行与行几乎贴在一起（实测净间距仅 9px），节奏失衡；现统一由 minHeight
    // 撑出行呼吸空间，组内容器 gap 只负责组间空白（见 kGroupRowGap/kGroupGap）。
    ui.row(id).width(rowW).minHeight(kRowMinH)
       .alignItems(core::Align::CENTER).gap(kRowGap)
       .content([&] {
        // 左列：标题 + 说明（纵向堆叠，垂直居中由 row 的 alignItems 负责）
        ui.column(id + ".left").width(leftW).gap(2.0f)
           .content([&] {
            ui.text(id + ".title").text(title).fontSize(scaledFont(style.fs, 13.0f))
               .fontWeight(500).width(core::SizeValue::fill()).wrap(true)
               .color(th.text).horizontalAlign(core::HorizontalAlign::Left).build();
            if (sub && sub[0]) {
                ui.text(id + ".sub").text(sub).fontSize(scaledFont(style.fs, 11.0f))
                   .width(core::SizeValue::fill()).wrap(true)
                   .color(components::theme::withOpacity(th.text, 0.55f))
                   .horizontalAlign(core::HorizontalAlign::Left).build();
            }
           })
           .build();
        // 右区：控件（在独立 column 里右对齐，宽度 = controlAreaW）。
        // padding.right(kControlRightPad)：统一控件右缘基线——审查实测旧版
        // 分段控件/滑块/开关右缘相差约 13px；加此右内边距后所有控件右缘对齐。
        ui.column(id + ".right").width(controlAreaW)
           .padding(0.0f, 0.0f, kControlRightPad, 0.0f)
           .alignItems(core::Align::END)
           .content([&] { control(ui, controlAreaW); })
           .build();
       })
       .build();
    if (!last) {
        // 底部分隔线：用一条独立 row 承载（宽度填满），避免画进行内影响布局。
        // margin(0, kGroupLabelMb)：分隔线上下各留呼吸间距，避免与相邻行文字粘连。
        ui.row(id + ".sep").width(rowW).margin(0.0f, kGroupLabelMb).content([&] {
            ui.rect(id + ".sep.line").width(rowW).height(1.0f)
               .color(components::theme::withOpacity(th.border, 0.6f)).build();
        }).build();
    }
    return controlAreaW;
}

void switchRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
               bool checked, std::function<void(bool)> onToggle,
               const Style& style, float rowW, bool last) {
    settingRow(ui, id, title, sub, style, rowW, last,
        [&](eui::Ui& ui2, float) {
            auto sw = components::toggleSwitch(ui2, id + ".sw");
            sw.checked(checked).size(kSwitchTrackW + 8.0f, kRowMinH)
              .trackSize(kSwitchTrackW, kSwitchTrackH)
              .theme(style.th);
            sw.onChange([onToggle](bool v) { if (onToggle) onToggle(v); });
            sw.build();
        });
}

void sliderRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
               float value, float rangeMin, float rangeMax, float step,
               const char* unit, std::function<void(float)> onValue,
               const Style& style, float rowW, bool last) {
    settingRow(ui, id, title, sub, style, rowW, last,
        [&](eui::Ui& ui2, float) {
            // 右区内部：数值 chip + 滑块横向排列（chip 在左、滑块在右，
            // 与原型「range + chip」一致）。chip 用 stack 叠层实现
            // 「底色矩形 + 居中文字」——row/column 里文字与矩形会纵向堆叠，
            // 只有 stack 能让两者同位叠加。
            ui2.row(id + ".ctrl").gap(8.0f).alignItems(core::Align::CENTER)
               .content([&] {
                // 数值 chip（实时显示当前值 + 单位）
                char chip[32];
                if (unit && unit[0]) std::snprintf(chip, sizeof(chip), "%g %s", value, unit);
                else                 std::snprintf(chip, sizeof(chip), "%g", value);
                ui2.stack(id + ".chip").width(kChipW).height(22.0f)
                   .content([&] {
                    ui2.rect(id + ".chip.bg").width(core::SizeValue::fill()).height(core::SizeValue::fill())
                       .radius(6.0f)
                       .color(components::theme::withOpacity(style.th.text, 0.07f)).build();
                    ui2.text(id + ".chip.t").text(chip).fontSize(scaledFont(style.fs, 11.0f))
                       .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                       .color(components::theme::withOpacity(style.th.text, 0.72f))
                       .horizontalAlign(core::HorizontalAlign::Center)
                       .verticalAlign(core::VerticalAlign::Center).build();
                   })
                   .build();
                auto sl = components::slider(ui2, id + ".sl");
                sl.value(value).range(rangeMin, rangeMax).step(step)
                  .size(kSliderW, 26.0f).theme(style.th);
                sl.onChange([onValue](float v) { if (onValue) onValue(v); });
                sl.build();
            })
            .build();
        });
}

void inputRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
              std::string& field, const char* placeholder,
              const Style& style, float rowW, bool last) {
    settingRow(ui, id, title, sub, style, rowW, last,
        [&](eui::Ui& ui2, float) {
            auto in = components::input(ui2, id + ".in");
            in.size(kControlW, 34.0f).fontSize(scaledFont(style.fs, 12.0f))
              .value(field).placeholder(placeholder ? placeholder : "").theme(style.th);
            // ⚠ 跨帧回调：field 是 AppState 成员（std::string&），引用跨帧有效，
            // 可安全引用捕获；不捕获任何栈上局部对象。落盘走 mutateConfigNow。
            in.onChange([&field](const std::string& v) {
                app::mutateConfigNow([&field, v](AppState&) { field = v; }, false);
            });
            in.build();
        });
}

void actionRow(eui::Ui& ui, const std::string& id, const char* title, const char* sub,
               const char* btnText, unsigned int btnIcon, bool danger, bool enabled,
               std::function<void()> onAction,
               const Style& style, float rowW, bool last) {
    settingRow(ui, id, title, sub, style, rowW, last,
        [&](eui::Ui& ui2, float) {
            auto btn = components::button(ui2, id + ".btn");
            btn.icon(btnIcon).text(btnText)
               .size(110.0f, 32.0f)
               .fontSize(scaledFont(style.fs, 12.0f))
               .theme(style.th, !danger)   // danger 行不用 primary 底（避免与警示色冲突）
               .disabled(!enabled);
            if (danger) {
                // 危险操作（恢复默认）：警示色文字 + 透明底（原型 .btn danger）
                btn.textColor(style.warn).iconColor(style.warn);
            } else {
                btn.textColor(components::theme::withOpacity(style.th.text, 0.85f))
                   .iconColor(components::theme::withOpacity(style.th.text, 0.85f));
            }
            btn.onClick([onAction] { if (onAction) onAction(); });
            btn.build();
        });
}

void navItem(eui::Ui& ui, const std::string& id, unsigned int iconCode, const char* text,
             bool selected, std::function<void()> onClick,
             const Style& style, float itemW, float itemH) {
    const auto& th = style.th;
    // 导航项用 components::button 实现（与主窗口侧边栏同一模式）：
    // button 自带 normal/hover/pressed 三态色与图标渲染，
    // LayoutBuilder 没有 states()/hoverColor()（那是 ShapeBuilderBase 的），
    // 自绘 row + states 会编译失败，故统一走组件路径。
    // 选中态：theme(th, true) → primary 底 + 白字；未选中：theme(th, false) → 透明底。
    // 透明底用 withOpacity(surface, 0) 而非纯透明黑，避免深色主题下出现黑块。
    auto btn = components::button(ui, id);
    // iconCode==0 = 无图标（settingsNavTier 中/窄档：文字优先，2026-12-13 commit B）。
    if (iconCode != 0) btn.icon(iconCode);
    btn.text(text)
       .size(itemW, itemH)
       .fontSize(scaledFont(style.fs, 13.0f))
       .theme(th, selected);
    if (selected) {
        // 选中态：SDK button 的 theme(th, true) 已是「primary 底 + 白字白图标」，
        // 对比度达标（白字/深蓝底约 4.6:1）。此处**不得**再覆盖文字/图标色——
        // 此前误写 textColor(th.primary) 会把白字改成深蓝底上的深蓝字，
        // 对比度≈1:1 导致选中项文字与图标完全不可见（2026-12-11 截图实锤）。
        // 保持 SDK 默认白字即可。
    } else {
        // 未选中：次级文字色（hover 底色由 button 主题内部处理）
        btn.textColor(components::theme::withOpacity(th.text, 0.72f))
           .iconColor(components::theme::withOpacity(th.text, 0.72f));
    }
    btn.onClick([onClick] { if (onClick) onClick(); });
    btn.build();
}

std::string fmtMs(double ms) {
    char buf[64];
    if (ms >= 1000.0)
        std::snprintf(buf, sizeof(buf), "%.3f s", ms / 1000.0);
    else
        std::snprintf(buf, sizeof(buf), "%.0f ms", ms);
    return buf;
}

std::string fmtConfidence(const RenderState& rs) {
    if (!rs.hasConfidence) return "—";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%%", rs.confidence * 100.0);
    return buf;
}

} // namespace widgets
} // namespace app