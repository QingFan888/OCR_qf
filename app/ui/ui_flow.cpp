// ─────────────────────────────────────────────────────────────────────────────
// ui_flow.cpp — 输入源流程入口：runFlow（三个按钮统一入口）+ restartApp（安全重启）。
// 声明见 ui_flow.hpp。从原 app/main.cpp 拆出（2026-12-07 重构）；
// 2026-12-09 再拆分（R 大文件治理）：剪贴板/弹窗/刷新线程移至 ui_clipboard.cpp，
// doWork 移至 ui_flow_work.cpp，本文件只保留 runFlow 与 restartApp。逻辑零改动。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_flow.hpp"
#include "app/ui/ui_names.hpp"
#include "eui/app.h"          // app::requestUpdate
#include "core/ocr_engine.hpp"
#include "app/screen_capture.hpp"   // captureScreenRegion（截图源）
#include "app/diag_log.hpp"
#include "app/instance_control.hpp"   // launchRestartSuccessor（重启交接，2026-12-09）

#include <string>
#include <thread>
#include <vector>

namespace app {

// 统一的流程启动入口：三个按钮（截图 / 粘贴图 / 粘贴文字）各自触发对应输入源。
// 截图源需要弹出全屏覆盖层，必须在「独立线程 + 专属阻塞消息循环」里创建与泵送，
// 不能在 EUI-NEO（GLFW）的主线程 onClick 内嵌套跑消息循环（与 Greenshot/Snipaste 一致）。
// 剪贴板图/文字源无覆盖层，直接在同一线程读取剪贴板后跑 doWork。
void runFlow(AppState& st, int source) {
    if (g_busy.exchange(true, std::memory_order_relaxed)) return;

    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        st.inputSource = source;
        st.status = source == 0 ? "正在准备截图..." : "正在读取剪贴板...";
    }
    app::requestUpdate();
    diag::log("flow start, inputSource=" + std::to_string(source));

    std::vector<unsigned char> shot;
    if (source == 0) {
        // 截图：worker 线程创建覆盖窗并泵送，阻塞到用户完成选择，随后跑 OCR/翻译。
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.status = "请在屏幕上左键单击（取窗口/元素）或长按拖拽框选...";
        }
        app::requestUpdate();
        std::thread([s = &st]() {
            diag::log("worker thread: calling captureScreenRegion");
            auto shot = ocr_qf::captureScreenRegion();
            diag::log("worker thread: captureScreenRegion returned, shot size=" + std::to_string(shot.size()));
            doWork(*s, std::move(shot));
        }).detach();
    } else {
        // 剪贴板图/文字：同样丢进 worker 线程跑 doWork（doWork 内部按 inputSource 分派）。
        // 与截图路径一致，避免 OCR/翻译在主 UI 线程同步执行导致窗口冻结数秒。
        std::thread([s = &st]() {
            diag::log("worker thread: clipboard source=" + std::to_string(s->inputSource));
            doWork(*s, {});
        }).detach();
    }
}

// ── 应用重启 ──
// 时序（解决单实例互斥体冲突 + 旧实例不退出的双问题）：
//   1. 保存配置（saveConfig 落盘，新进程启动时读到最新值）；
//   2. 关闭常驻引擎（释放 onnx 模型内存，避免新旧进程同时占模型文件）；
//   3. launchRestartSuccessor()：置位重启交信号事件 → 释放互斥体 → 启新进程；
//   4. ExitProcess(0) 强制结束本进程。
//
// ── 为什么第 4 步必须是 ExitProcess 而不是 app::shutdown()（2026-12-09 修复）──
// 旧代码末尾调 app::shutdown() 就以为进程会退出，实际不会。读 SDK 源码
// （eui/detail/dsl_app_impl.h:382）可见 shutdown() 只做四件事：
//     core::async::shutdown() → shutdownHandler → dslRuntime().shutdown()
//     → network::shutdown()
// 全是「释放服务资源」，**没有任何一步会让主循环结束**。
// eui_app_run()（share/eui-neo/app/app_main.cpp:544）的主循环条件是
//     while (!glfwWindowShouldClose(window))
// 循环末尾是 glfwWaitEvents()。shutdown() 返回后主线程仍阻塞在
// glfwWaitEvents 上等下一个事件——窗口、托盘、进程全都还活着。
// 这正是「点重启后新实例已启动但旧实例未关闭、多个程序同时运行」的根因。
//
// 可以直接 ExitProcess 强杀的前提：步骤 1/2 已完成「保存配置 + 关闭常驻引擎」，
// 没有需要优雅收尾的状态；GPU/托盘/互斥体资源交给系统随进程回收。
//
// ── 为什么第 3 步要先置位交信号事件 ──
// 新进程启动时旧进程可能还活着（ExitProcess 尚未执行），此刻新进程枚举窗口
// 会看到旧窗口。若无交信号，新进程会误判「用户重复启动」→ 激活旧窗口后自杀，
// 表现为「点了重启，旧窗口闪一下，新进程没起来」。交信号事件让新进程走
// 「接管互斥体」分支，绕开这个竞态（见 app/instance_control.cpp）。
void restartApp(AppState& st) {
    // ── 忙碌保护（2026-12-08，P0-I2）──
    // 下方步骤 2 会 g_engine.reset()，与 doWork 的 recognize()/引擎重建并发
    // 会导致崩溃。旧注释假设「重启时 worker 必已空闲」但无任何检查；
    // 设置页「重启」按钮与托盘「重启」都不经过 g_busy 去重，忙时点击
    // 会直接进入重启流程。这里显式拒绝并提示，等待当前识别完成后再试。
    if (g_busy.load(std::memory_order_relaxed)) {
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.status = "识别进行中，请等待完成后再重启";
        }
        app::requestUpdate();
        diag::log("restartApp: rejected (busy)");
        return;
    }

    diag::log("restartApp: begin");

    // 1. 保存配置（与设置页 onChange 相同路径：exeDir()/config.ini）。
    //    锁内取 cfg 副本，锁外落盘（saveConfig 是文件 IO，不持锁跨 IO）。
    ocr_qf::AppConfig cfgSnapshot;
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        cfgSnapshot = st.cfg;
    }
    // 防抖队列兜底（P1-I4）：滑块/输入框拖动后 300ms 内点重启，防抖 worker
    // 可能尚未落盘；flushConfigSave 先强制写盘，再走本处 saveConfig，
    // 保证新进程读到的 config.ini 与当前内存一致。
    ocr_qf::flushConfigSave();
    ocr_qf::saveConfig(exeDir() + "config.ini", cfgSnapshot);
    diag::log("restartApp: config saved");

    // 2. 关闭常驻引擎（若存在）。g_engine 由 doWork 单 worker 线程读写；
    //    函数开头已检查 g_busy 为 false（识别完成），worker 此刻不在
    //    recognize()/引擎重建路径上，此处 reset 安全。
    if (g_engine) {
        g_engine->stop();
        g_engine.reset();
        g_engineIdx = -1;
        g_engineModel.clear();
        g_engineTileSize = 0;
        diag::log("restartApp: engine stopped");
    }

    // 3. 启动新进程（内部完成：置位交信号事件 → 释放互斥体 → CreateProcess）。
    if (!launchRestartSuccessor()) {
        // 新进程没起来：不能就这么退出，否则用户连程序都没了。
        // 回退到「保持当前实例」，并在状态栏说明原因。
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.status = "重启失败：无法启动新实例，请手动重新打开程序";
        }
        app::requestUpdate();
        diag::log("restartApp: 新进程启动失败，保持当前实例");
        return;
    }

    // 4. 强制结束本进程（见函数头注释：app::shutdown() 不会结束主循环）。
    //    ExitProcess 会触发 DLL_PROCESS_DETACH 与 CRT 清理，但不会跑
    //    析构函数/静态对象销毁——这正是我们要的：引擎已在步骤 2 关闭，
    //    剩下的资源交给系统回收，避免 shutdown 路径上的任何卡顿拖住重启。
    diag::log("restartApp: ExitProcess 结束当前进程");
    ExitProcess(0);
}

// ── 应用退出 ──
// 时序（与 restartApp 前三步完全一致，只去掉「启动新进程」）：
//   1. 保存配置（flushConfigSave 兜底防抖队列 + saveConfig 落盘）；
//   2. 关闭常驻引擎（释放 onnx 模型内存，避免残留句柄）；
//   3. 释放单实例互斥体（命名互斥体最后一个句柄关闭即销毁，
//      下次启动不会被「残影互斥体」误判——instance_control 的 ③ 分支兜底）；
//   4. ExitProcess(0) 强制结束本进程。
//
// ── 为什么第 4 步是 ExitProcess 而不是 app::shutdown() ──
// 与 restartApp 同一结论（见上方函数头注释）：SDK 的 shutdown() 只释放服务
// 资源，不会结束 GLFW 主循环；托盘「退出」标志由 SDK 主循环消费后走
// glfwSetWindowShouldClose 正常关窗路径，而本函数服务于**设置页按钮**——
// 按钮回调跑在 UI 线程，直接 ExitProcess 最干脆，且前三步已无待收尾状态。
//
// ── 与 restartApp 的差异 ──
// · 不置位重启交信号事件、不 CreateProcess（退出后没有后继进程）；
// · 互斥体释放是「收尾」而非「让位」，顺序上仍必须在 ExitProcess 之前。
void exitApp(AppState& st) {
    // ── 忙碌保护（与 restartApp 同款）──
    // 步骤 2 会 g_engine.reset()，与 doWork 的 recognize() 并发会崩溃。
    // 设置页「退出」按钮与托盘「退出」都不经过 g_busy 去重，忙时点击
    // 会直接进入退出流程。这里显式拒绝并提示，等待当前识别完成后再试。
    if (g_busy.load(std::memory_order_relaxed)) {
        {
            std::lock_guard<std::mutex> lock(g_stateMtx);
            st.status = "识别进行中，请等待完成后再退出";
        }
        app::requestUpdate();
        diag::log("exitApp: rejected (busy)");
        return;
    }

    diag::log("exitApp: begin");

    // 1. 保存配置（与 restartApp 相同路径：exeDir()/config.ini）。
    //    锁内取 cfg 副本，锁外落盘（saveConfig 是文件 IO，不持锁跨 IO）。
    ocr_qf::AppConfig cfgSnapshot;
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        cfgSnapshot = st.cfg;
    }
    // 防抖队列兜底（P1-I4）：滑块/输入框拖动后 300ms 内点退出，防抖 worker
    // 可能尚未落盘；flushConfigSave 先强制写盘，再走本处 saveConfig。
    ocr_qf::flushConfigSave();
    ocr_qf::saveConfig(exeDir() + "config.ini", cfgSnapshot);
    diag::log("exitApp: config saved");

    // 2. 关闭常驻引擎（若存在）。函数开头已检查 g_busy 为 false（识别完成），
    //    worker 此刻不在 recognize()/引擎重建路径上，此处 reset 安全。
    if (g_engine) {
        g_engine->stop();
        g_engine.reset();
        g_engineIdx = -1;
        g_engineModel.clear();
        g_engineTileSize = 0;
        diag::log("exitApp: engine stopped");
    }

    // 3. 释放单实例互斥体（幂等；未持有时为空操作）。
    releaseInstanceMutex();

    // 4. 强制结束本进程（见函数头注释：app::shutdown() 不会结束主循环）。
    //    引擎已在步骤 2 关闭，剩下的资源交给系统回收。
    diag::log("exitApp: ExitProcess 结束当前进程");
    ExitProcess(0);
}

} // namespace app
