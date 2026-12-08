// ─────────────────────────────────────────────────────────────────────────────
// ui_external_page.cpp — 外部入口页渲染实现。声明见 ui_external_page.hpp。
// 从原 app/main.cpp compose 的 currentTab==2 分支拆出（2026-12-07 重构），
// 渲染行为与原内联版本逐行一致。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_external_page.hpp"
#include "config/app_config.hpp"

#include <functional>
#include <string>

namespace app {

bool processRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

ExternalStatus detectExternal() {
    ExternalStatus s;
    const std::string base = exeDir();
    s.cliFile = exists(base + "ocr_qf_cli.exe");
    s.httpFile = exists(base + "ocr_qf_http.exe");
    s.dllFile = exists(base + "ocr_qf_api.dll");
    s.httpRunning = processRunning(L"ocr_qf_http.exe");
    return s;
}

void renderExternalPage(eui::Ui& ui, [[maybe_unused]] const RenderState& rs, AppState& live,
                        const widgets::Style& style, float inW) {
    widgets::hint(ui, "hint_external",
        "三种外部集成的开启/关闭。开关写入 config.ini，统一入口 OCR_qf.exe 与 DLL 会读取并遵守；"
        "状态为自动检测结果（产物是否存在、HTTP 服务是否在运行）。"
        "HTTP 服务的端口与绑定地址可在此修改，避免端口冲突；修改后需重启 HTTP 服务生效。",
        style);

    // 渲染时实时检测一次外部入口状态（进程枚举 + 文件存在性）
    const ExternalStatus ext = detectExternal();

    // ⓘ 浮层 zIndex 递减计数器（本页无卡片间共享，局部维护即可）
    int tipZ = 2000;

    // 外部入口输入框：与设置页 addInput 相同，但额外 requestUpdate
    // 让「当前地址」状态行立即刷新；落盘走防抖（2026-12-08，P1-I4）——
    // 逐键 input 只更新内存 + requestUpdate，300ms 静默后由 config 层
    // worker 一次性写盘，避免连续输入时密集磁盘 IO。
    auto extInput = [&](const char* id, const char* label, std::string& field, const char* tip) {
        const auto& th = style.th;
        ui.text(std::string(id) + ".label").text(label)
           .fontSize(widgets::scaledFont(style.fs, 12.0f))
           .width(core::SizeValue::fill()).overflow(core::overflow::Ellipsis)
           .color(components::theme::withOpacity(th.text, 0.72f))
           .horizontalAlign(core::HorizontalAlign::Left).build();
        auto in = components::input(ui, id);
        in.size(inW, 34.0f).fontSize(widgets::scaledFont(style.fs, 13.0f))
          .value(field).placeholder(label).theme(th);
        in.onChange([&field, &live](const std::string& v) {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            field = v;
            ocr_qf::requestConfigSave(exeDir() + "config.ini", live.cfg);
            app::requestUpdate();   // 立即刷新「当前地址」状态行
        });
        in.build();
        if (tip && tip[0]) widgets::addInfo(ui, id, tip, 16.0f, 16.0f, style, inW, tipZ);
    };

    auto extCard = [&](const char* id, const char* title,
                       bool enabled, const std::string& statusText,
                       std::function<void(bool)> onToggle,
                       std::function<void()> extra) {
        widgets::addCard(ui, id, title, style, inW, [&]() {
            ui.text(std::string(id) + ".status")
               .text(statusText).fontSize(widgets::scaledFont(style.fs, 12.0f))
               .width(core::SizeValue::fill()).wrap(true)
               .color(components::theme::withOpacity(style.th.text, 0.78f)).build();
            auto chk = components::checkbox(ui, std::string(id) + ".chk");
            chk.text(enabled ? "已开启（点击关闭）" : "已关闭（点击开启）")
               .checked(enabled)
               .size(inW, 32.0f).fontSize(widgets::scaledFont(style.fs, 13.0f)).theme(style.th);
            chk.onChange([&live, onToggle](bool on) {
                {
                    std::lock_guard<std::mutex> lock(g_stateMtx);
                    onToggle(on);
                    ocr_qf::saveConfig(exeDir() + "config.ini", live.cfg);
                }
                app::requestUpdate();
            });
            chk.build();
            extra();
        });
    };

    extCard("ext_cli", "CLI 命令行工具",
            live.cfg.external_cli,
            std::string("产物 ocr_qf_cli.exe：")
                + (ext.cliFile ? "已就绪" : "缺失（先编译 ocr_qf_cli）")
                + "  |  开关：" + (live.cfg.external_cli ? "开启" : "关闭"),
            [&live](bool on) { live.cfg.external_cli = on; },
            []() {});

    extCard("ext_http", "HTTP API 服务",
            live.cfg.external_http,
            std::string("产物 ocr_qf_http.exe：")
                + (ext.httpFile ? "已就绪" : "缺失（先编译 ocr_qf_http）")
                + "  |  服务：" + (ext.httpRunning ? "运行中" : "未运行")
                + "  |  当前地址：http://" + live.cfg.external_http_bind
                + ":" + live.cfg.external_http_port
                + "  |  开关：" + (live.cfg.external_http ? "开启" : "关闭"),
            [&live](bool on) { live.cfg.external_http = on; },
            [&]() {
                extInput("ext_http_port", "监听端口",
                          live.cfg.external_http_port,
                          "范围 1-65535，默认 8080；修改后需重启 HTTP 服务生效");
                extInput("ext_http_bind", "绑定地址",
                          live.cfg.external_http_bind,
                          "默认 127.0.0.1（仅本机）；修改后需重启 HTTP 服务生效");
            });

    extCard("ext_dll", "DLL 动态链接库",
            live.cfg.external_dll,
            std::string("产物 ocr_qf_api.dll：")
                + (ext.dllFile ? "已就绪" : "缺失（先编译 ocr_qf_api）")
                + "  |  开关：" + (live.cfg.external_dll ? "开启" : "关闭"),
            [&live](bool on) { live.cfg.external_dll = on; },
            []() {});
}

} // namespace app