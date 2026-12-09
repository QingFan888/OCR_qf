// ─────────────────────────────────────────────────────────────────────────────
// main.cpp — EUI-NEO GUI 入口：dslAppConfig / compose 骨架 / 侧边栏 /
//            单实例 / 自测钩子。
//
// 2026-12-07 重构：原文件 1900+ 行混杂状态、流程、结果卡片、设置页、外部入口页，
// 现按职责拆分到 app/ui/：
//   · app/ui/ui_state.hpp/.cpp     —— 状态/锁/引擎缓存/配置加载
//   · app/ui/ui_flow.cpp           —— runFlow/doWork/剪贴板/提示弹窗/刷新线程
//   · app/ui/ui_widgets.cpp        —— 卡片/输入框/ⓘ 提示等通用构件
//   · app/ui/ui_recognize_page.cpp —— 识别页
//   · app/ui/ui_settings_page.cpp  —— 设置页
//   · app/ui/ui_external_page.cpp  —— 外部入口页
// 本文件只保留「应用入口 + 页面骨架 + 侧边栏」，compose 通过三个
// renderXxxPage() 分派到对应页面。行为与重构前一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "eui_neo.h"
#include "eui/app.h"          // app::requestUpdate / app::shutdown
#include "app/ui/ui_state.hpp"
#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_theme.hpp"
#include "app/ui/ui_names.hpp"
#include "app/ui/ui_recognize_page.hpp"
#include "app/ui/ui_settings_page.hpp"
#include "app/ui/ui_external_page.hpp"
#include "app/ui/status_layout.hpp"   // 状态行字号钳制 + 按宽截断（2026-12-09）
#include "config/app_config.hpp"
#include "app/screen_capture.hpp"
#include "app/diag_log.hpp"
#include "app/instance_control.hpp"   // 单实例控制（2026-12-09 从本文件拆出）

#include <algorithm>
#include <chrono>
#include <fstream>
#include <thread>

#include <windows.h>
#include <tlhelp32.h>   // CreateToolhelp32Snapshot：检测外部服务进程是否运行

namespace app {

// ── 托盘重启请求消费（C 桥接，定义在 app/tray.cpp）──
// 托盘菜单点「重启」置位标志；compose（UI 线程）轮询，命中则调 restartApp()。
// SDK 主循环只认 Show/Exit，重启走此自定义通道。
extern "C" int eui_tray_consume_restart_requested(void);

// ── 色板转换：应用自有 app::ThemeColor → SDK core::Color ──
// 两者同为 0..1 浮点 RGBA、内存布局一致，但属不同类型，需逐分量转换
// （core::Color 无接受 app::ThemeColor 的转换运算符，不能直接赋值）。
static core::Color toSdkColor(const app::ThemeColor& c) {
    return core::Color{c.r, c.g, c.b, c.a};
}

// ── 色板转换：应用自有 app::UiPalette → SDK ThemeColorTokens ──
// UiPalette 与 ThemeColorTokens 的颜色字段一一对应，逐字段转换；
// metrics 尺寸 token 用 SDK 默认值（主题只改颜色，不改布局尺寸）。
// 返回静态对象（compose 单线程渲染，无并发访问）。
static const components::theme::ThemeColorTokens&
tokensFromPalette(const app::UiPalette& p) {
    static components::theme::ThemeColorTokens tok;
    tok.background = toSdkColor(p.background);
    tok.primary = toSdkColor(p.primary);
    tok.surface = toSdkColor(p.surface);
    tok.surfaceHover = toSdkColor(p.surfaceHover);
    tok.surfaceActive = toSdkColor(p.surfaceActive);
    tok.text = toSdkColor(p.text);
    tok.border = toSdkColor(p.border);
    tok.dark = p.dark;
    return tok;
}

// ── 托盘开关：dslAppConfig() 在窗口/托盘初始化前被 SDK 读取（早于 compose 里的 loadConfig），
//    因此这里直接从 config.ini 读取 ui.tray_on_close，决定启动时是否启用系统托盘。
//    解析逻辑与 launcher 的 externalEnabled 共用 config/app_config.cpp 的
//    readIniBoolEarly（2026-12-08，P1-C2 抽取，消除两份手写 ini 解析）。
//    缺省/键缺失 → 默认开启（点「X」缩进托盘，托盘右键「退出」才退出）。
bool readTrayOnClose() {
    return ocr_qf::readIniBoolEarly(exeDir() + "config.ini", "ui.tray_on_close");
}

// ── 单实例：已迁移到 app/instance_control.hpp/.cpp（2026-12-09）──
// 原实现（互斥体 + EnumWindows 激活）混在本文件里，且只做了「互斥体存在
// → 激活旧窗口 → 退出」一层判定，导致重启交接的新进程被误判自杀。
// 现由 instance_control 的三层判定接管：
//   ① 重启交信号事件置位 → 接管互斥体继续启动；
//   ② 枚举到活窗口 → 激活它并退出本进程；
//   ③ 互斥体残影 → 接管继续启动。
// 本文件只保留调用点（见 dslAppConfig）。

// ── 自测：复现「真实 App（GLFW 主窗口活跃）+ 独立线程覆盖窗」的截图路径 ──
// 由环境变量 OCRQF_SELFTEST=1 触发（App 首次 compose 时启动）。
// 与 capture_test 的差异：主线程正在跑 GLFW 消息泵，覆盖窗在独立线程创建。
// 用 PostMessage 注入单击（沙箱安全，不移动真实鼠标），验证活跃 GLFW 环境是否破坏覆盖窗。
void runSelfTest() {
    static bool done = false;
    if (done) return;
    done = true;
    // P2-1：getenv 触发 C4996，改用 _dupenv_s
    char* stBuf = nullptr;
    size_t stLen = 0;
    const bool hasSelfTest = (_dupenv_s(&stBuf, &stLen, "OCRQF_SELFTEST") == 0 && stBuf);
    if (stBuf) free(stBuf);
    if (!hasSelfTest) return;

    diag::log("SELFTEST: start (main thread tid=" + std::to_string((int)GetCurrentThreadId()) + ", GLFW window active)");

    std::thread([mainTid = GetCurrentThreadId()] {
        diag::log("SELFTEST: worker thread tid=" + std::to_string((int)GetCurrentThreadId()) + " (main=" + std::to_string((int)mainTid) + ")");

        // 注入线程：等覆盖窗出现，再 PostMessage 模拟单击（中心点）。
        std::thread injector([] {
            HWND target = nullptr;
            for (int i = 0; i < 400; ++i) {
                target = FindWindow(nullptr, "截图选择");
                if (target) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            if (!target) { diag::log("SELFTEST: overlay NOT found (timeout)"); return; }
            // HWND 是指针（64 位下 8 字节），转 int 会截断（C4311/C4302）。
            // 日志用途：转 uintptr_t 再 to_string，无截断且 /W4 干净。
            diag::log("SELFTEST: overlay found hwnd=" +
                      std::to_string(reinterpret_cast<uintptr_t>(target)));
            Sleep(400);
            int x = GetSystemMetrics(SM_CXSCREEN) / 2;
            int y = GetSystemMetrics(SM_CYSCREEN) / 2;
            PostMessage(target, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
            Sleep(50);
            PostMessage(target, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
            diag::log("SELFTEST: posted LBUTTONDOWN/UP at (" + std::to_string(x) + "," + std::to_string(y) + ")");
        });

        auto shot = ocr_qf::captureScreenRegion();
        diag::log("SELFTEST: captureScreenRegion returned size=" + std::to_string(shot.size()));
        if (!shot.empty()) {
            diag::log("SELFTEST: PASS - 覆盖窗在活跃 GLFW 环境下正常完成选择");
        } else {
            diag::log("SELFTEST: FAIL - 覆盖窗在活跃 GLFW 环境下未能完成选择（复现真实失败）");
        }
        injector.join();
        // 自测结束：关闭 App，使进程退出（便于无头运行读取日志）。
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        diag::log("SELFTEST: calling app::shutdown() to exit");
        app::shutdown();
    }).detach();
}

const DslAppConfig& dslAppConfig() {
    // 单实例：若已有活实例在运行，激活其窗口并退出本进程（不启动第二个窗口）。
    // 判定细节（含重启交接的竞态处理）见 app/instance_control.cpp。
    // 注意：重启交接的新进程会在此走「接管」分支返回 false，正常继续启动。
    if (ensureSingleInstance()) {
        ExitProcess(0);
    }

    static DslAppConfig cfg;
    cfg.title("OCR QF");
    // 布局优化：窗口高度由 640 降至 560。
    // 原 640 时卡片内容只占约 560，底部出现大片留白、视觉重心偏下。
    // 缩到 560 让内容区填满窗口，整体重心上移并居中偏上。
    cfg.windowSize(900, 560);
    // 最小客户区尺寸（2026-12-08，P1-L1）：防止窗口被拖到极小后布局崩坏——
    // 侧边栏 64（窄屏）+ 主区 MAIN_PAD 10 + 内容限宽推导下，窗口过窄时
    // 卡片 inW 可能变负、磁贴变负、导航按钮宽度变负。520×380 是能容纳
    // 窄屏侧边栏（64）+ 卡片内容（含 16px 内缩）的最小合理值；
    // 低于此值用户会看到不可用界面，故直接限制。
    cfg.minWindowSize(520, 380);
    cfg.centerWindow();
    // 字体：默认文本字体用微软雅黑（SDK assets 可放 ttc 集合字体），图标用
    // Font Awesome；原「优设标题黑」艺术字体观感突兀，弃用（保留在 assets 供回退）。
    cfg.fonts("assets/msyh.ttc", "assets/Font Awesome 7 Free-Solid-900.otf");
    // ── 系统托盘（关闭时最小化到托盘）──
    // SDK 在此处（窗口/托盘初始化前）读取 trayEnabled()，决定是否创建托盘并
    // 启用「点窗口 X → 缩进托盘」拦截 + 托盘右键「退出」才真正退出。
    // 由 config.ini 的 ui.tray_on_close 控制；关闭则点 X 直接退出（无托盘）。
    // 托盘图标复用窗口图标 assets/icon.png（trayIconPath 空时 SDK 回退到 iconPath）。
    if (readTrayOnClose()) {
        cfg.tray(true).trayTitle("OCR QF");
    }
    return cfg;
}

void compose(eui::Ui& ui, const eui::Screen& screen) {
    auto& st = ui.state<AppState>("app_state");

    if (!g_configLoaded) {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        loadConfig(st);
        g_configLoaded = true;
        startRefreshThread();
        // P2-1：getenv 触发 C4996，改用 _dupenv_s
        char* stBuf = nullptr;
        size_t stLen = 0;
        const bool hasSelfTest = (_dupenv_s(&stBuf, &stLen, "OCRQF_SELFTEST") == 0 && stBuf);
        if (stBuf) free(stBuf);
        if (hasSelfTest) runSelfTest();  // 自测：复现真实 App 环境下的截图路径
    }

    // ── 托盘「重启」请求消费（UI 线程）──
    // 托盘菜单点「重启」→ tray.cpp 置位 atomic 标志 → 本处消费并调 restartApp()。
    // restartApp 内部会保存配置、关引擎、启新进程、ExitProcess 结束本进程，
    // 故此处调用后不再继续渲染（进程即将退出）。消费即复位，只触发一次。
    if (eui_tray_consume_restart_requested()) {
        restartApp(st);
        return;   // restartApp 已 ExitProcess，本帧不再渲染
    }

    // ── 渲染快照：worker 会并发写 status/文本/块/耗时/可信度等，这里一次性锁内读入局部，
    //    后续渲染全程从 rs 读，避免渲染中途读到「半写」的字符串（数据竞争）。──
    RenderState rs = snapshotState(st);

    // ── 主题：按配置（ui.theme）解析语义化主题（app/ui/ui_theme.*）──
    // 颜色全部来自主题 token（背景/表面/文字/边框/强调/警示），
    // 切换主题只改颜色，不触碰布局与交互（见 ui_theme.hpp 设计原则）。
    app::UiThemeName themeName = app::UiThemeName::Blue;
    if (!app::uiThemeNameFromStr(rs.cfg.ui_theme, themeName))
        themeName = app::UiThemeName::Blue;   // 非法值回落默认蓝色
    const app::UiTheme theme = app::resolveUiTheme(themeName);
    // 把应用自有色板（app::UiPalette，0..1 浮点 RGBA）逐字段转成 SDK 的
    // ThemeColorTokens（同布局，可隐式转换）；metrics 尺寸 token 用 SDK 默认值。
    // accent/warn 为 app::ThemeColor，转成 SDK core::Color 后绑定（同布局逐分量转换）。
    const components::theme::ThemeColorTokens& th = tokensFromPalette(theme.palette);
    const core::Color thAccent = toSdkColor(theme.accent);
    const core::Color thWarn = toSdkColor(theme.warn);

    // ── 全局基准字号：所有文本按 13.0 为基准等比缩放 ──
    const float fs = rs.cfg.font_size;          // 用户可调基准字号

    // 页面渲染上下文：主题 token + 强调色 + 警示色 + 基准字号 + 真实 AppState（写回用）
    widgets::Style style{th, thAccent, thWarn, fs};

    // ── 布局常量：左侧导航栏 + 右侧卡片化内容区（窄屏自适应）──
    // 窄屏（窗口宽 < 860px，如移动端/小窗）：侧边栏收窄、主区限宽居中，
    // 避免内容被拉得过宽或侧边栏挤占过多空间；宽屏保持原布局。
    const bool narrow = screen.width < 860.0f;
    const float SB_W = narrow ? 64.0f : 168.0f;   // 侧边栏宽度（窄屏收窄为图标栏）
    const float SB_PAD = narrow ? 8.0f : 12.0f;   // 侧边栏内边距
    const float MAIN_PAD = narrow ? 10.0f : 16.0f; // 主区外边距（窄屏再收紧）
    const float mainW = std::max(320.0f, screen.width - SB_W);
    // 主区内容限宽：超宽屏时卡片不至于拉得过长，保持阅读舒适。
    // 900 默认窗口下 mainW≈732，scrollW≈700，卡片内容区≈676，
    // 相比旧值（SB_W=188/MAIN_PAD=18/限宽 760）横向多出约 80px 呼吸空间。
    const float contentMaxW = 820.0f;
    const float scrollW = std::min(mainW - 2.0f * MAIN_PAD, contentMaxW);
    // ── 滚动区高度：按状态行实际高度反推，不再用硬编码 58 ──
    // 旧实现 `screen.height - 2*MAIN_PAD - 58` 的 58 是按默认字号 13 的状态行
    // 估的常量。状态行在 column 里按内容测量，字号 40 时实测高度约 48px，
    // 子项总高超出可用高度后 measureColumnContent 走 overflow 分支，把状态行
    // 排到滚动区之下 → 被挤出窗口底部、只剩半截（2026-12-09 用户报告的根因）。
    // 改为按标题/状态行的真实字号算高度，字号变大时滚动区自动收窄，
    // 状态行始终贴底完整显示（见 app/ui/status_layout.hpp 文件头说明）。
    const float titleFont = widgets::scaledFont(fs, 18.0f);
    const float statusFont = app::status_layout::statusFontSize(fs);
    const float scrollH = app::status_layout::scrollHeightFor(
        screen.height, MAIN_PAD, titleFont, statusFont, 10.0f);

    auto root = ui.stack("root")
                  .size(screen.width, screen.height)
                  .content([&] {
        // ── 整页背景 ──
        ui.rect("root.bg")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .color(th.background).build();

        // ── 横向双栏：左导航 + 右内容 ──
        ui.row("root.row")
           .size(core::SizeValue::fill(), core::SizeValue::fill())
           .gap(0.0f)
           .content([&] {
            // ══════ 左侧导航栏 ══════
            ui.stack("sidebar")
               .width(SB_W).height(core::SizeValue::fill())
               .content([&] {
                // 侧边栏去掉边框：surface 与 background 已有明度差，
                // 边框在浅色主题下形成生硬分界线（用户反馈「左右拥挤」的来源之一）。
                ui.rect("sidebar.bg")
                   .size(core::SizeValue::fill(), core::SizeValue::fill())
                   .color(th.surface).build();

                ui.column("sidebar.col")
                   .width(core::SizeValue::fill()).height(core::SizeValue::fill())
                   .padding(SB_PAD).gap(10.0f).alignItems(core::Align::CENTER)
                   .content([&] {
                    // ── 品牌区 ──
                    ui.row("sidebar.brand").gap(8.0f).alignItems(core::Align::CENTER)
                       .content([&] {
                        ui.text("sidebar.brand.icon")
                           .icon(0xF002).fontSize(widgets::scaledFont(fs, 18.0f)).color(thAccent).build();
                        // 窄屏（图标栏）隐藏品牌标题与副标题，只留图标
                        if (!narrow) {
                            ui.text("sidebar.brand.title")
                               .text("OCR QF").fontSize(widgets::scaledFont(fs, 17.0f)).fontWeight(700)
                               .color(th.text).build();
                        }
                    });
                    if (!narrow) {
                        ui.text("sidebar.sub")
                           .text("识别 · 翻译工作台").fontSize(widgets::scaledFont(fs, 11.0f))
                           .color(components::theme::withOpacity(th.text, 0.55f)).build();
                    }

                    // ── 导航项：识别 / 设置 / 外部入口 ──
                    auto navRec = components::button(ui, "nav_rec");
                    navRec.icon(0xF002).text("识别")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(widgets::scaledFont(fs, 14.0f)).theme(th, rs.currentTab == 0);
                    navRec.onClick([&st]() {
                        st.currentTab = 0;
                        app::requestUpdate();
                    });
                    navRec.build();

                    auto navSet = components::button(ui, "nav_set");
                    navSet.icon(0xF013).text("设置")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(widgets::scaledFont(fs, 14.0f)).theme(th, rs.currentTab == 1);
                    navSet.onClick([&st]() {
                        st.currentTab = 1;
                        app::requestUpdate();
                    });
                    navSet.build();

                    auto navExt = components::button(ui, "nav_ext");
                    navExt.icon(0xF0C1).text("外部入口")
                          .size(SB_W - 2.0f * SB_PAD, 44.0f)
                          .fontSize(widgets::scaledFont(fs, 14.0f)).theme(th, rs.currentTab == 2);
                    navExt.onClick([&st]() {
                        st.currentTab = 2;
                        app::requestUpdate();
                    });
                    navExt.build();

                    // ── 底部版本水印：fill 占满剩余空间把水印推到底部，
                    //    填充侧边栏下方留白，避免导航栏下半截空旷 ──
                    // 版本号取 ocr_qf::kAppVersion（app_config.hpp 单一来源，
                    // 2026-12-08 P2）：不再手写 "v1.0.3"，发版只改常量。
                    ui.stack("sidebar.foot")
                       .width(core::SizeValue::fill())
                       .height(core::SizeValue::fill())
                       .content([&] {
                        ui.text("sidebar.foot.ver")
                           .text(ocr_qf::kAppVersion)
                           .fontSize(widgets::scaledFont(fs, 10.0f))
                           .color(components::theme::withOpacity(th.text, 0.38f))
                           .horizontalAlign(core::HorizontalAlign::Center)
                           .verticalAlign(core::VerticalAlign::Bottom)
                           .width(core::SizeValue::fill())
                           .height(core::SizeValue::fill())
                           .build();
                    });
                });
            });

            // ══════ 右侧内容区 ══════
            // alignItems(CENTER)：scrollW 限宽 760 后，超宽屏下标题/滚动区/
            // 状态行整体居中，避免内容贴左、右侧大片留白。
            ui.column("main")
               .width(core::SizeValue::fill()).height(core::SizeValue::fill())
               .padding(MAIN_PAD).gap(10.0f).alignItems(core::Align::CENTER)
               .content([&] {
                const char* pageTitle = rs.currentTab == 0 ? "识别工作台"
                                      : rs.currentTab == 1 ? "设置" : "外部入口";
                // 主标题降调（18px/600）：原 20px/700 加粗配合艺术字体观感过重，
                // 收敛后与卡片标题形成一致的层级节奏。
                ui.text("main.title")
                   .text(pageTitle).fontSize(titleFont).fontWeight(600)
                   .color(th.text).build();

                auto scroll = components::scrollView(ui, "main_scroll");
                scroll.size(scrollW, scrollH).gap(14.0f).theme(th)
                    .content([&](eui::Ui& ui2, float contentW, float) {
                    // 卡片内可用宽度：与 addCard 的 padding 共用 widgets::kCardInset
                    // 单一来源（ui_widgets.hpp），二者永不脱节——旧代码两处各自写死
                    // 数值（padding 12 / inW 扣 20），导致内容比卡片宽、贴边溢出。
                    const float inW = contentW - 2.0f * widgets::kCardInset;

                    // ── 页面分派：识别 / 设置 / 外部入口 ──
                    if (rs.currentTab == 0) {
                        renderRecognizePage(ui2, rs, st, style, inW);
                    } else if (rs.currentTab == 1) {
                        renderSettingsPage(ui2, rs, st, style, inW);
                    } else {
                        renderExternalPage(ui2, rs, st, style, inW);
                    }
                });
                scroll.build();

                // ── 状态行（忙碌反馈，2026-12-08；布局预算修正，2026-12-09）──
                // 忙碌时：前置 FA spinner 图标（0xF110）+ 强调色，配合 doWork 的
                // "处理中..." 文案给出明确进度提示；空闲时恢复中性灰纯文本。
                // 注意：SDK TextBuilder 的 icon(codepoint) 会整体替换 text 且
                // 切换字体为 "Icon"，icon(0) 不是安全空值——故忙/闲分开构建，
                // 两种形态共用同一元素 ID "status_line"（retained-mode 按 ID 识别）。
                //
                // ── 状态行显示 bug 的正确修法（2026-12-09，用户报告）──
                // 症状：字号调大后状态栏文字显示不全、模糊。
                // 根因：滚动区高度用硬编码 `- 58` 扣状态栏空间，而状态行在 column
                //   里按内容测量，字号 40 时行高约 48px 远超预算 → 子项总高溢出，
                //   measureColumnContent 把状态行排到滚动区之下、挤出窗口底部。
                // 修法（字体跟着变化 + 变大的时候往上移）：
                //   1. 字号跟随全局 ui.font_size（statusFontSize 只做下限保护），
                //      不再钳死在 16px——状态行本就该跟着一起变大；
                //   2. 滚动区高度按状态行实际高度反推（scrollHeightFor，见上方
                //      scrollH 计算处），字号变大时滚动区收窄，状态行贴底不被挤；
                //   3. 状态行给固定高度 statusBoxHeight + 显式 lineHeight + 垂直
                //      居中：字号 40 时文本宽约 1600px 远超窗口，SDK 的行数裁剪
                //      （runtime_render.h:1043 floor(frame.height / 行高)）会算出
                //      0 行导致整段不画；固定高度使行数恒为 1，配合按宽截断保证
                //      单行完整呈现。
                // 可用宽度 = 主区内容宽（scrollW 同口径）- 少量内边距；忙碌形态
                // 前置 spinner 图标占约 1.2 倍字号宽，截断预算相应扣除。
                const float statusAvailW = std::max(120.0f, scrollW - 24.0f);
                const float statusBoxH = app::status_layout::statusBoxHeight(statusFont);
                if (rs.busy) {
                    // spinner 图标（Icon 字体）按 1.2 * 字号宽估算，从文本预算扣除。
                    const float iconW = 1.2f * statusFont + 6.0f;
                    const std::string shown = app::status_layout::truncateToWidth(
                        rs.status, statusAvailW - iconW, statusFont);
                    ui.text("status_line")
                       .text(shown)
                       .icon(0xF110)
                       .fontSize(statusFont)
                       .lineHeight(app::status_layout::statusLineHeight(statusFont))
                       .width(statusAvailW)
                       .height(statusBoxH)
                       .color(thAccent)
                       .overflow(core::overflow::Ellipsis)
                       .verticalAlign(core::VerticalAlign::Center)
                       .build();
                } else {
                    const std::string shown = app::status_layout::truncateToWidth(
                        rs.status, statusAvailW, statusFont);
                    ui.text("status_line")
                       .text(shown)
                       .fontSize(statusFont)
                       .lineHeight(app::status_layout::statusLineHeight(statusFont))
                       .width(statusAvailW)
                       .height(statusBoxH)
                       .color(components::theme::withOpacity(th.text, 0.85f))
                       .overflow(core::overflow::Ellipsis)
                       .verticalAlign(core::VerticalAlign::Center)
                       .build();
                }
            });
        });
    });
    root.build();
}

} // namespace app