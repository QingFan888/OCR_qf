// ─────────────────────────────────────────────────────────────────────────────
// ui_settings_page.cpp — 设置页渲染实现。声明见 ui_settings_page.hpp。
// 从原 app/main.cpp compose 的 currentTab==1 分支拆出（2026-12-07 重构），
// 渲染行为与原内联版本逐行一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_settings_page.hpp"
#include "app/ui/ui_flow.hpp"     // restartApp（设置页「重启」按钮）
#include "app/ui/ui_theme.hpp"    // 主题系统（「界面」卡主题切换）
#include "config/app_config.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

namespace app {

void renderSettingsPage(eui::Ui& ui, const RenderState& rs, AppState& live,
                        const widgets::Style& style, float inW) {
    const auto& th = style.th;

    // ⓘ 浮层 zIndex 递减计数器（文档序越靠前的行越高，防止后行盖住前行 tooltip）
    int tipZ = 2000;
    widgets::SetCtx ctx{&live, tipZ, false};

    widgets::hint(ui, "hint_settings", "所有修改自动保存到 config.ini，下次启动自动恢复。", style);

    // ── 卡片：界面 ──
    widgets::addCard(ui, "card_ui", "界面", style, inW, [&]() {
        // ── 界面主题切换（语义化主题系统，app/ui/ui_theme.*）──
        // 6 套主流配色（蓝/绿/紫/橙/红/深色），切换即时生效（写 cfg +
        // requestUpdate，下一帧 compose 按新主题重绘）。只改颜色，
        // 不触碰布局与交互。
        {
            // 标签行显示中文主题名（uiThemeDisplayNames，与分段控件一致）；
            // 非法值回落 Blue 的显示名。
            UiThemeName curTheme = UiThemeName::Blue;
            if (!uiThemeNameFromStr(rs.cfg.ui_theme, curTheme))
                curTheme = UiThemeName::Blue;
            int dispCount = 0;
            const char* const* dispNames = uiThemeDisplayNames(dispCount);
            const int ti = static_cast<int>(curTheme);
            const char* themeDisp = (ti >= 0 && ti < dispCount)
                ? dispNames[ti] : "蓝色";
            char themeLabel[48];
            std::snprintf(themeLabel, sizeof(themeLabel), "界面主题：%s", themeDisp);
            ui.text("theme_label").text(themeLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
               .width(core::SizeValue::fill()).wrap(true)
               .color(components::theme::withOpacity(th.text, 0.72f))
               .horizontalAlign(core::HorizontalAlign::Left).build();

            // 主题分段控件：标签取 uiThemeDisplayNames（中文显示名，顺序即
            // UiThemeName 枚举），选中下标由 cfg.ui_theme 反查（非法值回落 Blue）。
            // 配置键（ui_theme = "Blue" 等）仍用 uiThemeNameToStr 的英文名，
            // 显示与存储分离（2026-12-08 P2）。
            int nameCount = 0;
            const char* const* names = uiThemeDisplayNames(nameCount);
            int selIdx = 0;
            {
                UiThemeName cur = UiThemeName::Blue;
                if (uiThemeNameFromStr(rs.cfg.ui_theme, cur))
                    selIdx = static_cast<int>(cur);
            }
            std::vector<std::string> items;
            items.reserve(nameCount);
            for (int i = 0; i < nameCount; ++i) items.emplace_back(names[i]);
            auto segTheme = components::segmented(ui, "seg_theme");
            segTheme.items(items).selected(selIdx)
                    .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 12.0f)).theme(th);
            segTheme.onChange([&live](int idx) {
                if (idx < 0 || idx >= static_cast<int>(UiThemeName::Count)) return;
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.ui_theme = uiThemeNameToStr(static_cast<UiThemeName>(idx));
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            });
            segTheme.build();
        }

        char fsLabel[48];
        std::snprintf(fsLabel, sizeof(fsLabel), "当前字号：%g px（应用于全界面文本）",
                      rs.cfg.font_size);
        ui.text("fontsize_label").text(fsLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto fsSlider = components::slider(ui, "slider_fontsize");
        fsSlider.value(rs.cfg.font_size)
                .range(10.0f, 40.0f)
                .step(1.0f)
                .size(inW, 28.0f).theme(th);
        fsSlider.onChange([&live](float v) {
            // 防抖落盘（2026-12-08，P1-I4）：拖动中只更新内存 + requestUpdate，
            // 300ms 静默后由 config 层 worker 一次性写盘，避免密集磁盘 IO。
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.font_size = v;
            ocr_qf::requestConfigSave(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        fsSlider.build();

        // ── 关闭时最小化到系统托盘 ──
        // 开启：点窗口「X」缩进托盘（驻留通知区域），仅托盘右键「退出」才真正退出；
        // 关闭：点「X」直接退出。注意：SDK 在启动时读取该值决定是否创建托盘，
        // 因此改动在「下次启动」生效（本提示让用户知悉）。
        widgets::addCheckboxWithTip(ui, "chk_tray_on_close", "关闭时最小化到系统托盘",
            rs.cfg.tray_on_close,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.tray_on_close = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "开启后点「X」缩进托盘驻留，仅托盘右键「退出」才退出；开关在下次启动时生效。",
            style, inW, tipZ);
    });

    // ── 卡片：识别后行为 ──
    // 集中「识别完成后」的联动行为：自动复制 + 复制成功提示弹窗。
    // 这些选项彼此强关联（弹窗只在自动复制开启且为 OCR 源时弹出），
    // 从原「翻译参数」卡（自动复制）与「界面」卡（弹窗滑块）归并到同一卡，
    // 使设置层级与功能归类一致：识别 → 复制 → 提示，一条链路一处配置。
    widgets::addCard(ui, "card_after_recognize", "识别后行为", style, inW, [&]() {
        // 1) 识别后自动复制（从「翻译参数」卡移入）。2026-12-10 起默认开启。
        widgets::addCheckboxWithTip(ui, "chk_auto_copy", "识别后自动复制", rs.cfg.auto_copy,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.auto_copy = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "识别完成后自动复制到剪贴板：翻译有效则复制译文，否则复制原文。",
            style, inW, tipZ);

        // 2) 识别成功提示弹窗总开关（新增）：开启保持原有自动弹出逻辑，
        //    关闭则不再弹出。仅在「识别后自动复制」开启且为 OCR 源（截图/
        //    剪贴板图，非文字粘贴）时才有意义。
        widgets::addCheckboxWithTip(ui, "chk_toast_enabled", "复制成功提示弹窗", rs.cfg.toast_enabled,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.toast_enabled = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "开启后，识别并自动复制成功时弹出提示框（显示已复制内容与时长）；"
            "关闭则不再弹出。仅在「识别后自动复制」开启且为截图/剪贴板图时生效。",
            style, inW, tipZ);

        // 3) 提示弹窗持续时长（从「界面」卡移入）
        char toastDurLabel[64];
        std::snprintf(toastDurLabel, sizeof(toastDurLabel),
                      "提示弹窗持续时长：%g 秒（最小 0.5 秒，0 = 不弹）", rs.cfg.toast_duration_sec);
        ui.text("toast_dur_label").text(toastDurLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto toastDurSlider = components::slider(ui, "slider_toast_dur");
        toastDurSlider.value(rs.cfg.toast_duration_sec)
                .range(0.0f, 10.0f)
                .step(0.5f)
                .size(inW, 28.0f).theme(th);
        toastDurSlider.onChange([&live](float v) {
            // 防抖落盘（P1-I4）：拖动中只更新内存，300ms 静默后统一写盘。
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.toast_duration_sec = v;
            ocr_qf::requestConfigSave(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        toastDurSlider.build();

        // 4) 提示弹窗第一行字号（从「界面」卡移入）
        char toastFs1Label[64];
        std::snprintf(toastFs1Label, sizeof(toastFs1Label),
                      "提示弹窗第一行字号：%g px（已复制提示）", rs.cfg.toast_font_size_line1);
        ui.text("toast_fs1_label").text(toastFs1Label).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto toastFs1Slider = components::slider(ui, "slider_toast_fs1");
        toastFs1Slider.value(rs.cfg.toast_font_size_line1)
                .range(8.0f, 48.0f)
                .step(1.0f)
                .size(inW, 28.0f).theme(th);
        toastFs1Slider.onChange([&live](float v) {
            // 防抖落盘（P1-I4）：拖动中只更新内存，300ms 静默后统一写盘。
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.toast_font_size_line1 = v;
            ocr_qf::requestConfigSave(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        toastFs1Slider.build();

        // 5) 提示弹窗第二行字号（从「界面」卡移入）
        char toastFsLabel[64];
        std::snprintf(toastFsLabel, sizeof(toastFsLabel),
                      "提示弹窗第二行字号：%g px（识别文本）", rs.cfg.toast_font_size);
        ui.text("toast_fs_label").text(toastFsLabel).fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).wrap(true)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto toastFsSlider = components::slider(ui, "slider_toast_fs");
        toastFsSlider.value(rs.cfg.toast_font_size)
                .range(8.0f, 48.0f)
                .step(1.0f)
                .size(inW, 28.0f).theme(th);
        toastFsSlider.onChange([&live](float v) {
            // 防抖落盘（P1-I4）：拖动中只更新内存，300ms 静默后统一写盘。
            std::lock_guard<std::mutex> lock(g_stateMtx);
            live.cfg.toast_font_size = v;
            ocr_qf::requestConfigSave(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();
        });
        toastFsSlider.build();
    });

    // AI 识别卡：始终显示（不再以「URL 已配置」为显示前提）。
    // 旧逻辑用 engineAvailable(AI)（即 ai_api_url 非空）做门槛，会形成死循环：
    // URL 为空 → 卡片隐藏 → 没地方填 URL → AI 永远不可用。
    // 改为常显，默认空值，用户可主动配置；配好 URL 后 AI 引擎才进入识别页引擎列表。
    //
    // ⚠ 2026-12-10：原「AI 服务商」5 段分段选择（OpenAI/Doubao/Kimi/Zhipu/
    // Ollama，键 ai.provider）已删除。这 5 家全部提供 OpenAI 兼容接口，而
    // ai_engine.cpp 构造的请求体就是标准 OpenAI chat completions 格式，全项目
    // 没有任何消费点读 ai_provider——选哪家运行时行为完全一致，厂商差异早已被
    // 下面三件套（URL + Key + 模型名）吸收。留着只会给用户「要为不同厂商做适配」
    // 的错误暗示。将来若真要做厂商专属适配（私有参数/响应格式差异），按当时
    // 的实际需求重新设计，不要复活这个枚举。
    widgets::addCard(ui, "card_ai", "AI 识别", style, inW, [&]() {
        widgets::addInput(ui, "set_ai_url", "AI API URL", live.cfg.ai_api_url,
                          style, inW, ctx,
                          "OpenAI 兼容 vision 接口地址（如 http://127.0.0.1:11434/v1/chat/completions）。填写后 AI 引擎才会出现在识别页引擎列表。OpenAI / Doubao / Kimi / Zhipu / Ollama 等均用此格式，无需区分服务商。");
        widgets::addInput(ui, "set_ai_key", "AI API Key", live.cfg.ai_api_key,
                          style, inW, ctx,
                          "可选。本地服务（如 Ollama）通常留空；云端 API 填对应的密钥。");
        widgets::addInput(ui, "set_ai_model", "AI 模型名", live.cfg.ai_model,
                          style, inW, ctx,
                          "视觉模型名称（如 qwen2.5-vl、gpt-4o、glm-4v 等）。");

        // ── 低置信块 AI 复核（2026-12-10 新增，默认关）──
        // onnx 主识别 + 二次识别后仍低的块裁小图交 AI 重读。
        // 依赖 AI URL 已配置（未配置时编排层自动跳过，开关本身不报错）。
        widgets::addCheckboxWithTip(ui, "chk_ai_refine", "低置信块 AI 复核",
            rs.cfg.ai_refine_enabled,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.ai_refine_enabled = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "开启后，onnx 识别 + 二次识别之后置信度仍低于阈值的文字块，"
            "会裁成小图一次性交给 AI 视觉模型重读并替换结果（状态栏提示复核块数）。"
            "AI 是网络往返（秒级）且可能被幻觉改错，默认关闭；需先配置上方 AI API URL。"
            "仅 onnx 引擎生效。",
            style, inW, tipZ);

        // ── 复核未生效提醒（2026-12-10 提示补全 c）──
        // 开关开但 AI URL 未配置时，编排层会静默跳过复核（识别时状态栏有
        // 提示，但用户配置时就该发现）。此处用警示色黄字就地提醒，
        // 与识别页警示横幅同款语义色（style.warn，主题导出，明暗主题自适应）。
        // 读 live.cfg（实时值）而非 rs.cfg（帧快照）：addInput 的 URL 写回
        // refresh=false（不打断输入），提示最多延迟到下一次 requestUpdate
        //（刷新线程 500ms 周期或任意交互），不会停留在过期状态。
        if (live.cfg.ai_refine_enabled && live.cfg.ai_api_url.empty()) {
            ui.text("ai_refine_warn").text("⚠ 已开启 AI 复核，但未配置上方 AI API URL，复核不会生效")
               .fontSize(widgets::scaledFont(style.fs, 12.0f)).fontWeight(700)
               .width(core::SizeValue::fill()).wrap(true)
               .color(style.warn)
               .horizontalAlign(core::HorizontalAlign::Left).build();
        }

        // 复核触发阈值：float 语义，经 addClampedInput 统一构造。
        // 钳制复用 clampRefineThreshold（0.1~0.99），非法回落默认 0.9。
        widgets::addClampedInput<double>(ui, "set_ai_refine_threshold",
            "AI 复核触发阈值",
            [](const AppState& s) { return s.cfg.ai_refine_threshold; },
            [](AppState& s, double v) { s.cfg.ai_refine_threshold = v; },
            [](const std::string& v) { return std::stod(v); },
            [](double v) { return ocr_qf::clampRefineThreshold(v); },
            style, inW, ctx, "0.9",
            "置信度低于该值的块才送 AI 复核。范围 0.1~0.99，默认 0.9；"
            "刻意高于二次识别阈值（0.75）——实测 onnx 对糊图「自信地错」，"
            "字符级错误的块置信度仍 >0.88，0.5 阈值零触发。复核块会标记"
            "「AI 已复核」+ 横幅提示，可人工核对。改动后下次识别生效。");

        // 单次最多复核块数：int 语义，钳 1~20，非法/0 回落默认 5。
        widgets::addClampedInput<int>(ui, "set_ai_refine_max",
            "AI 复核块数上限",
            [](const AppState& s) { return s.cfg.ai_refine_max_blocks; },
            [](AppState& s, int v) { s.cfg.ai_refine_max_blocks = v; },
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return ocr_qf::clampAiRefineMaxBlocks(v); },
            style, inW, ctx, "5",
            "单次最多复核的块数（1~20，默认 5）。防止糊图一次送几十块，"
            "请求体与延迟失控；超出时按置信度取最低的 N 块。改动后下次识别生效。");
    });

    // 引擎路径卡：只列出「已安装引擎」的路径项。
    // 2026-12-09：tiny/paddle 路线移除，其路径输入框（venv/worker/model/exe）
    // 一并下线；新增引擎时在此按 engineAvailable 分支补输入框。
    // 用局部计数判断是否至少有一个引擎可用，避免空卡片。
    const bool anyEngine = engineAvailable(rs.cfg, ocr_qf::EngineType::Onnx);
    if (anyEngine) {
        widgets::addCard(ui, "card_paths", "引擎路径", style, inW, [&]() {
            if (engineAvailable(rs.cfg, ocr_qf::EngineType::Onnx)) {
                widgets::addInput(ui, "set_onnx_model", "onnx 模型目录（det/rec）", live.cfg.onnx_model_dir,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_onnx_runtime", "onnxruntime.dll 路径", live.cfg.onnx_runtime,
                                  style, inW, ctx, "留空则自动探测系统路径");

                // ── 分块检测（det tiling）──
                // 大图按块分别过 det 再跨块去重，绕开 960px 缩放上限，
                // 提升整屏/大图场景的小字检出率。2026-12-10 起默认开启（384）。
                widgets::addCheckboxWithTip(ui, "chk_det_tile", "大图分块检测（onnx）",
                    rs.cfg.det_tile_size > 0,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        // 开 → 恢复默认块大小 384；关 → 0（整图检测）
                        live.cfg.det_tile_size = on ? 384 : 0;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后，宽或高超过 1200px 的图按块分别检测再合并，"
                    "小字更准但耗时增加；仅 onnx 引擎生效。",
                    style, inW, tipZ);

                // 块大小输入：int 语义，经 addClampedInput 统一构造
                //（2026-12-08，P1-C1：原三段重复的手动输入框+clamp+try/catch
                //  样板收口为 widgets::addClampedInput）。
                // onChange 解析后经 ocr_qf::clampTileSize 钳制（64~4096，0=关闭）
                // 再写 live.cfg；非法输入不写入。钳制规则与 loadConfig/saveConfig
                // 共用同一实现（步骤 G：validateConfig 集中化），改范围只改一处。
                widgets::addClampedInput<int>(ui, "set_det_tile_size",
                    "分块块大小（px）",
                    [](const AppState& s) { return s.cfg.det_tile_size; },
                    [](AppState& s, int v) { s.cfg.det_tile_size = v; },
                    [](const std::string& v) { return std::stoi(v); },
                    [](int v) { return ocr_qf::clampTileSize(v); },
                    style, inW, ctx, "384",
                    "默认 384。范围 64~4096，超范围自动钳制；0 = 关闭分块。改动后下次识别生效。");

                // ── 二次识别（rec refine）──
                // 低置信度块放大后重识别一次，取更可信结果替换；高置信块直通。
                // 2026-12-10 起默认开启；仅 onnx 引擎生效（引擎层实现，其他引擎忽略）。
                widgets::addCheckboxWithTip(ui, "chk_rec_refine", "低置信度二次识别（onnx）",
                    rs.cfg.rec_refine,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        live.cfg.rec_refine = on;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后，置信度低于阈值的文字块会放大后重新识别一次，"
                    "更可信才替换；仅 onnx 引擎生效，耗时略增。",
                    style, inW, tipZ);

                // ── 低置信块定向增强预处理（rec.enhance，步骤 F）──
                // 二次识别的低置信块 crop 先做「灰度化 + CLAHE 对比度增强」
                // 再进 rec，提升模糊/低对比度/光照不均场景准确率。
                // 2026-12-10 起默认开启；仅在「低置信度二次识别」开启时才有意义
                // （依赖其路径）。
                widgets::addCheckboxWithTip(ui, "chk_rec_enhance", "低置信块增强预处理（onnx）",
                    rs.cfg.rec_enhance,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        live.cfg.rec_enhance = on;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后，二次识别的低置信块先做灰度化+CLAHE 对比度增强再识别，"
                    "模糊/低对比度文字更准；需同时开启上方二次识别。耗时略增。",
                    style, inW, tipZ);

                // 阈值输入：float 语义，经 addClampedInput 统一构造（P1-C1）。
                // onChange 解析后经 ocr_qf::clampRefineThreshold 钳制（0.1~0.99）
                // 再写 live.cfg；非法输入不写入。钳制规则与 loadConfig/saveConfig
                // 共用同一实现（步骤 G：validateConfig 集中化）。
                widgets::addClampedInput<double>(ui, "set_rec_threshold",
                    "二次识别置信度阈值",
                    [](const AppState& s) { return s.cfg.rec_refine_threshold; },
                    [](AppState& s, double v) { s.cfg.rec_refine_threshold = v; },
                    [](const std::string& v) { return std::stod(v); },
                    [](double v) { return ocr_qf::clampRefineThreshold(v); },
                    style, inW, ctx, "0.75",
                    "置信度低于该值的块触发二次识别（放大重识别）。"
                    "范围 0.1~0.99，默认 0.75；超范围自动钳制。改动后下次识别生效。");

                // ── ORT 会话选项（性能调优，仅 onnx 引擎生效）──
                // 改配置需重启引擎（会话选项只在 CreateSession 时生效），
                // 与 refine 的「即时生效」不同，保存后下次启动才应用。

                // 1) 图优化等级复选框：开 = ORT_EXTENDED（高级图分割），关 = ORT_ALL。
                //    2026-12-10 起默认开启（rec_graph_opt=1）。
                widgets::addCheckboxWithTip(ui, "chk_ort_extended", "扩展图优化（onnx）",
                    rs.cfg.rec_graph_opt == 1,
                    [&live](bool on) {
                        std::lock_guard<std::mutex> lock(g_stateMtx);
                        live.cfg.rec_graph_opt = on ? 1 : 0;
                        ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                        app::requestUpdate();
                    },
                    "开启后启用 ORT 图分割等高级优化，推理更快但首次编译开销略增；"
                    "仅 onnx 引擎生效，需重启引擎。",
                    style, inW, tipZ);

                // 2) intra-op 线程数输入：int 语义，经 addClampedInput 统一构造
                //    （P1-C1）。0 = 自动（2026-12-10 起引擎按 min(逻辑核数, 8)
                //    显式设置，见 resolveIntraThreads）；onChange 经
                //    ocr_qf::clampIntraThreads 钳制（1~256），非法输入不写入。
                //    钳制规则与 loadConfig/saveConfig 共用同一实现（步骤 G）。
                widgets::addClampedInput<int>(ui, "set_intra_threads",
                    "推理线程数（0=自动）",
                    [](const AppState& s) { return s.cfg.rec_intra_threads; },
                    [](AppState& s, int v) { s.cfg.rec_intra_threads = v; },
                    [](const std::string& v) { return std::stoi(v); },
                    [](int v) { return ocr_qf::clampIntraThreads(v); },
                    style, inW, ctx, "0",
                    "ORT 单次推理的并行线程数。0 = 自动（按 min(逻辑核数, 8) 设置，"
                    "高核机器不再铺满常驻线程拖垮界面）；显式值 1~256 原样使用。"
                    "需重启引擎生效（会话选项只在启动时应用）。");
            }
        });
    }

    widgets::addCard(ui, "card_translate", "翻译参数", style, inW, [&]() {
        // 「识别后自动复制」已移至「识别后行为」卡（与复制成功提示弹窗同属
        // 识别完成后的联动行为，归类更清晰）；本卡只保留翻译相关选项。
        // 「执行翻译」2026-12-10 起默认关闭（translate.enabled=0）：翻译走
        // MyMemory 免费接口（每日配额 + 依赖外网），默认关避免被动吃网络往返。
        widgets::addCheckboxWithTip(ui, "chk_translate", "执行翻译", rs.cfg.enable_translate,
            [&live](bool on) {
                std::lock_guard<std::mutex> lock(g_stateMtx);
                live.cfg.enable_translate = on;
                ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                app::requestUpdate();
            },
            "关闭后只输出识别结果，不进行翻译。",
            style, inW, tipZ);
        // 翻译参数卡：只列出「当前翻译后端」相关字段，减少无关输入。
        // 四个后端各自只暴露自己的必填项，避免一次性铺开 6 个字段。
        switch (rs.cfg.translate_backend) {
            case ocr_qf::TranslateBackend::MyMemory:
                widgets::addInput(ui, "set_myemail", "MyMemory 邮箱（可选）", live.cfg.mymemory_email,
                                  style, inW, ctx);
                break;
            case ocr_qf::TranslateBackend::OnlineApi:
                widgets::addInput(ui, "set_online_url", "在线 API URL", live.cfg.online_api_url,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_online_key", "在线 API Key", live.cfg.online_api_key,
                                  style, inW, ctx);
                // 翻译模型名（2026-12-10 新增）：此前 OnlineApiTranslator 借用
                // AI 卡的 ai_model 当模型名，但本分支没有输入框——用户拿视觉模型名
                // （qwen2.5-vl 等）去翻译文本会失败/乱码且无处可改。现独立成键
                // translate.online_api_model，与下方 LocalHttp/LlamaCpp 对称。
                widgets::addInput(ui, "set_online_model", "翻译模型名", live.cfg.online_api_model,
                                  style, inW, ctx,
                                  "OpenAI 兼容接口的翻译模型名（如 gpt-4o-mini、qwen-plus）。留空则沿用「AI 识别」卡的模型名（旧行为）。");
                break;
            case ocr_qf::TranslateBackend::LocalHttp:
                widgets::addInput(ui, "set_local_url", "本地 HTTP URL", live.cfg.local_http_url,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_local_model", "本地 HTTP 模型名", live.cfg.local_http_model,
                                  style, inW, ctx);
                break;
            case ocr_qf::TranslateBackend::LlamaCpp:
                widgets::addInput(ui, "set_llama_exe", "llama.cpp 可执行文件", live.cfg.llamacpp_exe,
                                  style, inW, ctx);
                widgets::addInput(ui, "set_llama_model", "llama.cpp GGUF 模型", live.cfg.llamacpp_model,
                                  style, inW, ctx);
                break;
        }
    });

    // ── 卡片：应用（重启 / 退出）──
    // 「重启」用于让需要重启后生效的设置重新加载（如 rec.intra_threads /
    // rec.graph_opt / det.tile_size 等会话级选项，只在引擎 CreateSession 时读取）。
    // 重启流程：保存配置 → 关引擎 → 释放单实例互斥体 → 启新进程 → 退本进程
    // （见 ui_flow.cpp restartApp）。与托盘菜单「重启」同一入口。
    // 「退出」（2026-12-10 新增）：保存配置 → 关引擎 → 释放互斥体 → 退本进程，
    // 不启新实例（见 ui_flow.cpp exitApp）。
    widgets::addCard(ui, "card_app", "应用", style, inW, [&]() {
        widgets::hint(ui, "hint_restart",
                      "部分设置（如推理线程数、图优化等级、分块块大小）需重启后生效。"
                      "点击「重启」将保存当前配置并重新启动应用；点击「退出」保存配置后直接关闭应用。",
                      style);
        auto btnRestart = components::button(ui, "btn_restart");
        btnRestart.icon(0xF021).text("重启")          // 0xF021 = refresh/重启图标
               .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th, true)
               // 忙碌时禁用（与 restartApp 内部的 g_busy 拒绝双保险）：
               // 识别进行中不允许重启，避免引擎 reset 与 recognize 并发。
               .disabled(rs.busy);
        btnRestart.onClick([&live]() {
            // restartApp 内部完成保存配置/关引擎/释放互斥体/启新进程/ExitProcess，
            // 调用后本进程即将退出，无需再 requestUpdate。
            restartApp(live);
        });
        btnRestart.build();

        // ── 退出按钮（2026-12-10 新增，用户要求「重启下面加退出」）──
        // 与「重启」并列：重启 = 保存配置 + 关引擎 + 启新实例 + 退本进程；
        // 退出 = 保存配置 + 关引擎 + 退本进程（不启新实例）。
        // 忙碌时同样禁用（与 exitApp 内部的 g_busy 拒绝双保险）：
        // 识别进行中不允许退出，避免引擎 reset 与 recognize 并发。
        auto btnExit = components::button(ui, "btn_exit");
        btnExit.icon(0xF2F5).text("退出")          // 0xF2F5 = power-off/退出图标
               .size(inW, 38.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(th)
               .disabled(rs.busy);
        btnExit.onClick([&live]() {
            // exitApp 内部完成保存配置/关引擎/释放互斥体/ExitProcess，
            // 调用后本进程即将退出，无需再 requestUpdate。
            exitApp(live);
        });
        btnExit.build();
    });
}

} // namespace app