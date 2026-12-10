#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// ui_flow.hpp — 输入源流程：runFlow（三个按钮的统一入口）、doWork（后台
// OCR/翻译）、剪贴板辅助、提示弹窗、刷新线程。从原 app/main.cpp 拆出。
// ─────────────────────────────────────────────────────────────────────────────

#include "app/ui/ui_state.hpp"
#include "app/ui/ui_theme.hpp"   // ToastColors（提示框配色，随主题适配）

#include <string>
#include <vector>

namespace app {

// 剪贴板辅助：
//   clipBmp()  读取剪贴板位图（CF_DIB），包装为 BMP 字节；无图返回空。
//   clipText() 读取剪贴板文字（CF_UNICODETEXT），转 UTF-8；无文字返回空。
//   setClipboardText() 把 UTF-8 文本写入剪贴板（CF_UNICODETEXT）。
std::vector<unsigned char> clipBmp();
std::string clipText();
void setClipboardText(const std::string& utf8);

// 识别成功提示弹窗（Win32 独立窗口，300px 宽、屏幕底部居中，最后 500ms 渐隐）。
// 在独立线程内创建窗口并跑专属阻塞消息循环，不阻塞 GLFW 主线程。
// durationSec <= 0 或 text 为空时直接返回（不弹）。
// colors：弹窗配色（背景/边框/两行文字），由调用方从当前主题导出
// （app::resolveUiTheme(...).toast），保证提示框适配所有主题。
void showToast(const std::string& text, float durationSec,
               float fontSizeLine1, float fontSizeLine2,
               const ToastColors& colors);

// 统一的流程启动入口：三个按钮（截图 / 粘贴图 / 粘贴文字）各自触发对应输入源。
// source: 0=截图, 1=剪贴板图, 2=剪贴板文字。
// 截图源需要弹出全屏覆盖层，必须在「独立线程 + 专属阻塞消息循环」里创建与泵送，
// 不能在 EUI-NEO（GLFW）的主线程 onClick 内嵌套跑消息循环（与 Greenshot/Snipaste 一致）。
// 剪贴板图/文字源无覆盖层，同样丢进 worker 线程跑 doWork（避免主线程冻结）。
void runFlow(AppState& st, int source);

// 后台线程执行 OCR/翻译。截图（模态覆盖窗口）已在 UI 主线程完成，结果通过
// shot 传入，避免跨线程创建 Win32 窗口。跨线程安全：cfg/inputSource 在开头
// 一次性快照；结果累积到局部变量，仅在 finish() 里加锁一次性提交到 AppState，
// 绝不把锁跨 OCR/翻译等耗时调用持有。
void doWork(AppState& st, std::vector<unsigned char> shot);

// 刷新线程：100ms 轮询 g_busy，忙碌时持续 requestUpdate 驱动界面刷新。
// 幂等（重复调用只启动一次）。首次 compose 时调用。
void startRefreshThread();

// ── 应用重启 ──
// 安全重启：保存配置 → 关闭常驻引擎 → 启动新进程 → ExitProcess 结束本进程。
// 供设置页「重启」按钮与托盘菜单「重启」项调用。
// st：当前 AppState（用于 saveConfig 落盘最新配置）。
// 必须在 UI 线程调用（内部会 ExitProcess）。
// 忙碌保护：g_busy 为 true 时拒绝重启（更新状态栏提示并返回），
// 避免引擎 reset 与 doWork 的 recognize() 并发崩溃。
// 新进程启动失败时同样拒绝退出（状态栏提示），保持当前实例可用。
void restartApp(AppState& st);

// ── 应用退出 ──
// 保存配置 → 关闭常驻引擎 → 释放单实例互斥体 → ExitProcess(0) 结束本进程。
// 供设置页「退出」按钮与托盘菜单「退出」项调用（托盘路径由 compose 轮询
// eui_tray_consume_exit_requested 后在 UI 线程调本函数）。
// 与 restartApp 的唯一区别：不启动新进程（restartApp = exitApp + 启新实例）。
// 忙碌保护 / 保存失败回退 / 诊断日志与 restartApp 同构。
// 必须在 UI 线程调用（内部会 ExitProcess）。
void exitApp(AppState& st);

} // namespace app