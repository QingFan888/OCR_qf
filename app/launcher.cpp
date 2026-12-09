// OCR_qf.exe —— 统一入口（C1 方案）
//
// 设计：OCR_qf.exe 是用户唯一需要记住的名字。它本身是 GUI 子系统（EUI-NEO 要求），
// 根据参数分发：无参数 / --gui 启动图形界面；--cli / --http 用 CreateProcessW
// 转发给独立 exe（console 子系统），并透传退出码。
//
// 为什么转发而不直接调用：CLI/HTTP 是 console 子系统、依赖 stdout，GUI 是 WINDOWS
// 子系统。合成一个 exe 只能二选一子系统；转发保留了各自的子系统隔离与 stdout。
// DLL 仍是独立产物（原理上无法并入 exe）。

#include <windows.h>
#include <shellapi.h>

#include <string>

// config/app_config.hpp：readIniBoolEarly（P1-C2 抽取的早期 ini 布尔读取）
#include "config/app_config.hpp"

// SDK 的 app_main.cpp 提供 eui_app_run()，但 SDK 头文件未声明，此处显式声明。
// 定义 EUI_APP_RUNNER_LIBRARY 后 SDK 不生成 main()，由本文件提供。
int eui_app_run();

namespace {

// 取当前 exe 所在目录（宽字符，避免中文路径编码问题）。
std::wstring moduleDir() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    const std::wstring path(buf, n);
    const size_t p = path.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? std::wstring() : path.substr(0, p + 1);
}

// 窄字符目录（供 ASCII 键名的 config.ini 读取使用）
std::string moduleDirA() {
    char buf[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    const std::string path(buf, n);
    const size_t p = path.find_last_of("\\/");
    return (p == std::string::npos) ? std::string() : path.substr(0, p + 1);
}

// 读取 config.ini 中的 external.<name>.enabled 开关（缺省/缺失一律视为开启，兼容旧配置）。
// 解析逻辑与 GUI 的 readTrayOnClose 共用 config/app_config.cpp 的
// readIniBoolEarly（2026-12-08，P1-C2 抽取，消除两份手写 ini 解析）。
bool externalEnabled(const char* key) {
    return ocr_qf::readIniBoolEarly(moduleDirA() + "config.ini", key);
}

// 命令行参数转义：含空格/引号/空串时用双引号包裹，内部反斜杠与引号按 Windows 规则转义。
std::wstring quoteArg(const std::wstring& a) {
    const bool need = a.empty() || a.find_first_of(L" \t\"") != std::wstring::npos;
    std::wstring out;
    if (need) out += L'"';
    for (size_t i = 0; i < a.size();) {
        size_t bs = 0;
        while (i < a.size() && a[i] == L'\\') { ++i; ++bs; }
        if (i == a.size()) {           // 结尾的反斜杠：在收尾引号前需翻倍
            out.append(bs * 2, L'\\');
            break;
        }
        if (a[i] == L'"') {            // 引号前的反斜杠需翻倍，再加一个转义反斜杠
            out.append(bs * 2 + 1, L'\\');
            out += L'"';
            ++i;
        } else {
            out.append(bs, L'\\');
            out += a[i++];
        }
    }
    if (need) out += L'"';
    return out;
}

// GUI 子系统无 stdout；错误提示用 MessageBox，保证双击与命令行都可见。
void showError(const std::wstring& msg) {
    MessageBoxW(nullptr, msg.c_str(), L"OCR_qf", MB_ICONERROR | MB_OK);
}

// 转发给 console 子进程，等待结束并透传退出码。
// hideWindow=true 时传 CREATE_NO_WINDOW 隐藏子进程的控制台窗口
//（用于 HTTP 服务的 external.http.no_window，2026-12-09）。
int forwardTo(const wchar_t* exeName, const wchar_t* label,
              LPWSTR* wargv, int wargc, int first, bool hideWindow = false) {
    const std::wstring exe = moduleDir() + exeName;
    std::wstring cmd = L"\"" + exe + L"\"";
    for (int i = first; i < wargc; ++i) cmd += L" " + quoteArg(wargv[i]);

    // 关键：GUI 子系统的 launcher 默认没有控制台，且其 CRT 标准句柄不会自动
    // 传给 console 子进程。必须显式把「父进程传给我们的标准句柄」原样转交，
    // 否则 CLI 的 stdout（pipe / > 重定向）会全部丢失。
    // 注意：不能用 AttachConsole —— 它会把 STDOUT 重置为 CONOUT$，破坏重定向。
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE hErr = GetStdHandle(STD_ERROR_HANDLE);
    // 仅当输出/错误句柄有效时才显式转发；双击启动时句柄无效，交给 Windows
    // 为 console 子进程自动创建新控制台窗口（行为合理）。
    const bool forwardStd = (hOut != INVALID_HANDLE_VALUE && hOut != nullptr)
                         || (hErr != INVALID_HANDLE_VALUE && hErr != nullptr);
    if (forwardStd) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdInput = (hIn != INVALID_HANDLE_VALUE && hIn != nullptr) ? hIn : nullptr;
        si.hStdOutput = hOut;
        si.hStdError = hErr;
    }
    PROCESS_INFORMATION pi = {};
    std::wstring mutableCmd = cmd;   // CreateProcessW 可能改写缓冲区
    // hideWindow：隐藏子进程控制台窗口（CREATE_NO_WINDOW）。stdout/stderr 句柄
    // 仍按 forwardStd 转发，只是无处显示——服务照常运行。
    const DWORD createFlags = hideWindow ? CREATE_NO_WINDOW : 0;
    const BOOL ok = CreateProcessW(
        exe.c_str(), mutableCmd.data(), nullptr, nullptr, TRUE,
        createFlags, nullptr, nullptr, &si, &pi);
    if (!ok) {
        const DWORD err = GetLastError();
        showError(std::wstring(L"无法启动 ") + label + L"：\n" + exe
                  + L"\n\nWindows 错误码 " + std::to_wstring(err));
        return 2;                    // 与 CLI 的“参数/环境错误”退出码一致
    }

    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

void showHelp() {
    MessageBoxW(nullptr,
        L"OCR_qf —— OCR + 翻译工具\n\n"
        L"用法：\n"
        L"  OCR_qf.exe                启动图形界面（默认）\n"
        L"  OCR_qf.exe --gui          启动图形界面\n"
        L"  OCR_qf.exe --cli <参数>   调用命令行工具（等同 ocr_qf_cli.exe）\n"
        L"  OCR_qf.exe --http <参数>  启动 HTTP 服务（等同 ocr_qf_http.exe）\n"
        L"  OCR_qf.exe --help         显示本帮助\n\n"
        L"示例：\n"
        L"  OCR_qf.exe --cli --image test.png\n"
        L"  OCR_qf.exe --cli --text \"hello world\"\n"
        L"  OCR_qf.exe --http --port 8080\n\n"
        L"说明：CLI / HTTP 仍是独立 exe，本入口负责转发参数与退出码；\n"
        L"      DLL（ocr_qf_api.dll）由宿主程序加载，不经过本入口。",
        L"OCR_qf 用法", MB_ICONINFORMATION | MB_OK);
}

}  // namespace

int main() {
    int n = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!wargv || n < 2) {           // 无参数：默认 GUI
        if (wargv) LocalFree(wargv);
        return eui_app_run();
    }

    const std::wstring mode = wargv[1];
    int rc = 0;
    if (mode == L"--gui" || mode == L"-g") {
        rc = eui_app_run();
    } else if (mode == L"--cli") {
        if (!externalEnabled("external.cli.enabled")) {
            showError(L"CLI 外部入口已在设置中关闭。\n请在 OCR_qf.exe →「外部入口」页开启。");
            rc = 2;
        } else {
            rc = forwardTo(L"ocr_qf_cli.exe", L"命令行工具", wargv, n, 2);
        }
    } else if (mode == L"--http") {
        if (!externalEnabled("external.http.enabled")) {
            showError(L"HTTP 外部入口已在设置中关闭。\n请在 OCR_qf.exe →「外部入口」页开启。");
            rc = 2;
        } else {
            // external.http.no_window（2026-12-09）：隐藏 HTTP 服务控制台窗口。
            // 与 GUI「启动服务」按钮共用同一配置键，行为一致。
            const bool noWin = ocr_qf::readIniBoolEarly(
                moduleDirA() + "config.ini", "external.http.no_window");
            rc = forwardTo(L"ocr_qf_http.exe", L"HTTP 服务", wargv, n, 2, noWin);
        }
    } else if (mode == L"--help" || mode == L"-h" || mode == L"/?") {
        showHelp();
        rc = 0;
    } else {
        showError(L"未知参数：" + mode + L"\n\n将启动图形界面。");
        rc = eui_app_run();
    }

    LocalFree(wargv);
    return rc;
}
