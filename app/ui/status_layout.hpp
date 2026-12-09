#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// status_layout.hpp — 底部状态栏（状态行）的布局预算：纯逻辑，可进 ctest 回归。
//
// 背景（2026-12-09 用户报告，两次迭代）：状态栏文字显示不全、内容模糊。
//
// 第一版修复（已作废）：把状态行字号钳制在 [11,16]，让它不跟随全局字号放大。
//   用户反馈方向错了——状态行本就应当跟着全局字号一起变大，不该被按死。
//   钳制字号只是掩盖症状，没有解决「为什么会显示不全」。
//
// 真正的根因：滚动区高度用**硬编码常量**扣状态栏空间——
//     scrollH = screen.height - 2*MAIN_PAD - 58
//   58 是按默认字号 13 的状态行（行高 13*1.2=15.6，加上留白）估出来的。
//   状态行在 column 布局里是「按内容测量」的子节点：字号 40 时它的实测高度约
//   48px（SDK 默认行高 = 字号 * 1.2），远超预算的 58 - 标题 - 间距。
//   core::layout.h 的 measureColumnContent 在子项总高超出可用高度时走 overflow
//   分支，把状态行继续排在滚动区之下 → 状态行被**挤出窗口底部**，只剩上半截，
//   看起来就是「文字显示不全 + 模糊」。字号越大被挤得越厉害。
//
// 正确做法（本次实现）：**字体跟着变化 + 变大的时候往上移**——
//   1. 状态行字号 = 全局基准字号，完全跟随（statusFontSize 只做下限保护）；
//   2. 滚动区高度按状态行的**实际测量高度**反推：scrollH = 可用高度 - 标题高度
//      - 间距 - 状态行高度。字号变大时状态行变高，滚动区自动收窄，
//      状态行始终贴窗口底部完整显示，不会被挤下去；
//   3. 状态行给固定高度 + 垂直居中：字号 40 时文本宽度约 1600px 远超窗口，
//      SDK 的行数裁剪（按 frame.height / 行高 推算 maxLines）会算出 0 行而整段
//      不画。固定高度让行数裁剪结果恒为 1 行，配合按宽截断保证单行完整呈现。
//
// 设计原则（与 settings_input.hpp 一致）：
//   · 纯函数、零 EUI-NEO 依赖 → 可进 ctest 回归；
//   · 不改变状态文本的语义内容（只影响显示），不动其他区域布局。
// ─────────────────────────────────────────────────────────────────────────────

#include <algorithm>
#include <string>

namespace app {
namespace status_layout {

// ── 状态行字号下限 ──
// 只做下限保护，不设上限：状态行与其余界面文本一样跟随全局 ui.font_size 缩放
// （scaledFont(fs,13) = fs）。用户把字号调到 10 时状态行也不至于小到不可读。
inline constexpr float kStatusFontMin = 10.0f;

// 把全局基准字号映射到状态行字号：跟随 fs，仅钳制下限。
inline float statusFontSize(float fs) {
    return std::max(kStatusFontMin, fs);
}

// ── 行高倍率 ──
// SDK 未显式设置 lineHeight 时的默认行高倍率：
//   runtime_render.h:1042 → effectiveLineHeight = fontSize * 1.2f
// 状态行是单行文本，给 lineHeight 显式值可避免依赖该隐式常量。
inline constexpr float kLineHeightFactor = 1.2f;

// 状态行的显式行高（逻辑像素）：与 SDK 默认推导一致，但显式声明后
// 行数裁剪（floor(frame.height / lineHeight)）与字形垂直居中都有确定依据。
inline float statusLineHeight(float statusFont) {
    return statusFont * kLineHeightFactor;
}

// ── 滚动区高度预算（本文件的核心）──
// 返回滚动区应有的高度：窗口高度先扣掉主区内边距与间隙，再减去**状态行的实际
// 高度**，使状态行永远落在窗口内。
//
// 参数含义：
//   screenHeight  窗口逻辑高度
//   mainPad       主区上下内边距（本项目 MAIN_PAD）
//   titleFont     主标题字号（scaledFont(fs,18)），标题按内容测量
//   statusFont    状态行字号（= 全局字号，见 statusFontSize）
//   gap           主区 column 的 gap（标题/滚动区/状态行之间各一处）
// 返回值有下限保护（至少 120px），避免极端字号下滚动区被压成 0。
inline float scrollHeightFor(float screenHeight,
                             float mainPad,
                             float titleFont,
                             float statusFont,
                             float gap) {
    // 标题按内容测量：与状态行同一行高倍率。
    const float titleH = statusLineHeight(titleFont);
    const float statusH = statusLineHeight(statusFont);
    // column 内共 3 个子项（标题 / 滚动区 / 状态行）→ 2 处间隙。
    const float fixedH = 2.0f * mainPad + titleH + statusH + 2.0f * gap;
    return std::max(120.0f, screenHeight - fixedH);
}

// ── 状态行高度（供 compose 侧写死 .height(...) 使用）──
// 显式高度而非 wrapContent：wrapContent 时 frame.height = 测量高度，
// 超宽文本会被行数裁剪算成 0 行而整段不画（见文件头背景说明第 3 条）。
inline float statusBoxHeight(float statusFont) {
    return statusLineHeight(statusFont);
}

// ── 文本显示宽度估算 ──
// 返回 text 在 fontSize 像素下的估算显示宽度（逻辑像素）。
// 估算规则（与微软雅黑等宽中文字体的实际度量接近，偏保守）：
//   · ASCII 可打印字符（含空格、标点）按 0.55 * fontSize 计；
//   · 非 ASCII（中文、全角标点、省略号等）按 1.0 * fontSize 计。
// 该估算只用于「是否需要截断」的判定，不要求与渲染器逐像素一致——
// 只要量级正确，截断点就不会差太多；渲染器自己的 Ellipsis 是最后一道保险。
inline float estimateTextWidth(const std::string& text, float fontSize) {
    float width = 0.0f;
    // 按 UTF-8 码点遍历（而非字节），避免把多字节汉字的单个字节误判为 ASCII。
    std::size_t i = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        std::size_t codepointLen = 1;
        unsigned int codepoint = c;
        if ((c & 0x80u) == 0u) {
            codepoint = c;                 // 0xxxxxxx：单字节 ASCII
        } else if ((c & 0xE0u) == 0xC0u) {
            codepointLen = 2;              // 110xxxxx：两字节（Latin 扩展等）
        } else if ((c & 0xF0u) == 0xE0u) {
            codepointLen = 3;              // 1110xxxx：三字节（CJK 常用）
        } else {
            codepointLen = 4;              // 11110xxx：四字节（emoji 等）
        }
        // 越界保护：截断的多字节序列按单字节处理，不读越界。
        if (i + codepointLen > text.size()) codepointLen = 1;
        // 从后续字节解析完整码点（仅用于宽度判定，不要求合法性）。
        if (codepointLen > 1) {
            codepoint = c & (0xFFu >> (codepointLen + 1));
            for (std::size_t k = 1; k < codepointLen; ++k) {
                codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
            }
        }
        // ASCII（含空格与半角标点）按半宽计；其余（CJK/全角）按全宽计。
        width += (codepoint < 0x80u) ? (0.55f * fontSize) : fontSize;
        i += codepointLen;
    }
    return width;
}

// 按可用宽度截断文本：估算宽度超过 maxWidth 时，从尾部逐码点删减并追加
// 省略号（U+2026 "…"），直到估算宽度（含省略号）<= maxWidth。
// 未超出时原样返回（不添加省略号）。
// 边界：maxWidth <= 0 时返回空串（无可用宽度，不显示任何内容）。
// 省略号本身按全角宽度（1.0 * fontSize）计入估算。
inline std::string truncateToWidth(const std::string& text, float maxWidth, float fontSize) {
    if (maxWidth <= 0.0f) return std::string();
    if (fontSize <= 0.0f) return text;
    if (estimateTextWidth(text, fontSize) <= maxWidth) return text;

    const std::string ellipsis = "\xE2\x80\xA6";  // UTF-8 编码的 "…"（U+2026）
    const float ellipsisWidth = estimateTextWidth(ellipsis, fontSize);

    // 从尾部逐码点删减，直到「剩余文本 + 省略号」能放下。
    // 至少保留 1 个码点 + 省略号（即使放不下也显示，避免空状态行）。
    std::string out = text;
    while (!out.empty()) {
        if (estimateTextWidth(out, fontSize) + ellipsisWidth <= maxWidth) break;
        // 删除最后一个完整码点（按 UTF-8 尾字节回溯起始字节）。
        std::size_t cut = out.size() - 1;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0u) == 0x80u) {
            --cut;  // 跳过 UTF-8 续字节（10xxxxxx），回到码点起始字节
        }
        out.erase(cut);
    }
    return out + ellipsis;
}

} // namespace status_layout
} // namespace app