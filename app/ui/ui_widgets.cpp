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
        AppState* stPtr = ctx.st;
        const bool doRefresh = ctx.refresh;
        in.onChange([&field, stPtr, doRefresh](const std::string& v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            field = v;
            ocr_qf::saveConfig(exeDir() + "config.ini", stPtr->cfg);
            if (doRefresh) app::requestUpdate();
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