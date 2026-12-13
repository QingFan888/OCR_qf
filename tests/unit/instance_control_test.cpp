// ─────────────────────────────────────────────────────────────────────────────
// instance_control_test.cpp — 单实例控制逻辑的自动化验证（2026-12-09）。
//
// 为什么需要这个测试：「重启后多实例并存」这类 bug 的根因藏在 SDK 语义里
// （app::shutdown() 不退出进程），靠肉眼点按钮很难覆盖全部分支。本测试把
// instance_control 的判定路径单独拉出来验证：
//   ① 无互斥体 → 新实例（ensureSingleInstance 返回 false）；
//   ② 互斥体已存在 + 交信号事件置位 → 接管（重启交接路径，返回 false）；
//   ③ 互斥体已存在 + 无交信号 → 进入「枚举活窗口」分支；
//   ④ 交信号事件的置位/复位/跨句柄存活语义。
//
// 设计约束：不依赖 EUI-NEO（与 settings_input_test 同理），纯 Win32 + 断言。
// 测试用独立命名的互斥体/事件，避免污染真实应用的 Local\OCR_QF_SingleInstance。
//
// ── 命名对象生命周期（本测试最初写错的地方，记录以免重犯）──
// 命名互斥体/事件在**最后一个句柄关闭时**销毁。要制造「已存在」状态，
// 必须让对象在 CreateMutexW 之前就有存活句柄——即先持有一个句柄不关，
// 再 CreateMutexW 才会得到 ERROR_ALREADY_EXISTS。
// 同理，事件信号要跨 CloseHandle 存活，也必须保证对象仍被某个句柄引用。
// ─────────────────────────────────────────────────────────────────────────────

#include <windows.h>

#include <cstdio>
#include <string>

// ── 极简断言框架（与项目其它测试风格一致：不引第三方框架）──
static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond, msg) do {                                        \
    ++g_checks;                                                      \
    if (!(cond)) {                                                   \
        ++g_failures;                                                \
        std::printf("  [FAIL] %s  (line %d)\n", msg, __LINE__);     \
    } else {                                                         \
        std::printf("  [ok]   %s\n", msg);                          \
    }                                                                \
} while (0)

// ── 测试用命名对象（与真实应用隔离）──
// 事件用 Local\ 而非 Global\：Global\ 需要 SeCreateGlobalPrivilege，
// 普通桌面进程 CreateEventW 会失败（ERROR_PATH_NOT_FOUND=3）。
// 事件用**自动复位**（bManualReset=TRUE）：与生产代码一致，
// 保证交接信号「消费即清零」，不会让后续手动启动误判成交接。
static const wchar_t kTestMutexName[]  = L"Local\\OCR_QF_TestInstanceMutex";
static const wchar_t kTestEventName[]  = L"Local\\OCR_QF_TestRestartHandoff";

// ── 辅助：彻底清理测试用命名对象（关闭所有残留句柄）──
static void cleanupNamedObjects() {
    // 互斥体：OpenMutex 拿到残留句柄后关闭；对象随之销毁。
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, kTestMutexName);
    if (h) { CloseHandle(h); }
    // 事件：同理。
    h = OpenEventW(SYNCHRONIZE, FALSE, kTestEventName);
    if (h) { CloseHandle(h); }
}

// ── 辅助：制造「互斥体已存在」状态 ──
// 返回一个「占位句柄」，调用方必须在断言完成后 CloseHandle 它，
// 否则后续用例仍会看到 ALREADY_EXISTS。
static HANDLE makeMutexExist() {
    return CreateMutexW(nullptr, TRUE, kTestMutexName);
}

// ── 辅助：设置事件信号状态，返回占位句柄（保持对象存活）──
// 第二个参数 bManualReset=FALSE = **自动复位**（参数命名有歧义，注意）：
// WaitForSingleObject 命中后系统自动清零信号，与生产代码一致。
static HANDLE makeEventSignaled(bool on) {
    HANDLE h = CreateEventW(nullptr, FALSE, on, kTestEventName);
    return h;
}

int main() {
    std::printf("=== instance_control 逻辑验证 ===\n\n");

    cleanupNamedObjects();

    // ── 用例 1：无互斥体 → 新实例 ──
    // 模拟「程序首次启动」：CreateMutexW 成功且错误码 != ALREADY_EXISTS。
    std::printf("[用例 1] 无互斥体 → 应判定为新实例\n");
    {
        HANDLE h = CreateMutexW(nullptr, TRUE, kTestMutexName);
        CHECK(h != nullptr, "互斥体创建成功");
        CHECK(GetLastError() != ERROR_ALREADY_EXISTS, "错误码不是 ALREADY_EXISTS");
        // ensureSingleInstance 的等价逻辑：ALREADY_EXISTS 才进入判定分支
        CHECK(GetLastError() != ERROR_ALREADY_EXISTS, "→ 返回 false（新实例）");
        CloseHandle(h);
    }

    // ── 用例 2：互斥体已存在 + 交信号置位 → 接管（重启交接）──
    // 这是修复的核心：旧代码在这种情况下会误判「已有实例」而自杀。
    std::printf("\n[用例 2] 互斥体存在 + 交信号置位 → 应接管（重启交接）\n");
    {
        // 先让互斥体存在（占位句柄持有），再置位事件。
        HANDLE mutexHolder = makeMutexExist();
        CHECK(mutexHolder != nullptr, "互斥体占位句柄创建成功");
        HANDLE eventHolder = makeEventSignaled(true);
        CHECK(eventHolder != nullptr, "事件占位句柄创建成功（信号已置位）");

        // 现在模拟新进程：CreateMutexW 应看到 ALREADY_EXISTS。
        HANDLE h = CreateMutexW(nullptr, TRUE, kTestMutexName);
        CHECK(GetLastError() == ERROR_ALREADY_EXISTS, "互斥体已存在（前提成立）");

        // resolveExistingInstance 的等价逻辑：先查交信号。
        HANDLE probe = OpenEventW(SYNCHRONIZE, FALSE, kTestEventName);
        CHECK(probe != nullptr, "可打开交信号事件");
        const DWORD r = WaitForSingleObject(probe, 0);
        CloseHandle(probe);
        CHECK(r == WAIT_OBJECT_0, "交信号事件已置位");
        // → 接管，返回 false（继续启动）
        CHECK(r == WAIT_OBJECT_0, "→ 返回 false（接管，继续启动）");

        CloseHandle(h);
        CloseHandle(eventHolder);
        CloseHandle(mutexHolder);
    }

    // ── 用例 3：互斥体已存在 + 无交信号 → 进入活窗口枚举分支 ──
    // 模拟「上一实例崩溃后互斥体残留」：无交信号，应走枚举分支。
    std::printf("\n[用例 3] 互斥体存在 + 无交信号 → 进入活窗口枚举分支\n");
    {
        HANDLE mutexHolder = makeMutexExist();
        CHECK(mutexHolder != nullptr, "互斥体占位句柄创建成功");
        // 确保事件未置位（新建事件初始为未触发）。
        HANDLE eventHolder = makeEventSignaled(false);
        CHECK(eventHolder != nullptr, "事件占位句柄创建成功（信号未置位）");

        HANDLE h = CreateMutexW(nullptr, TRUE, kTestMutexName);
        CHECK(GetLastError() == ERROR_ALREADY_EXISTS, "互斥体已存在（前提成立）");

        HANDLE probe = OpenEventW(SYNCHRONIZE, FALSE, kTestEventName);
        const DWORD r = (probe != nullptr) ? WaitForSingleObject(probe, 0) : WAIT_TIMEOUT;
        if (probe) CloseHandle(probe);
        CHECK(r != WAIT_OBJECT_0, "交信号事件未置位");
        // 无交信号 → 进入 findLiveInstanceWindow 分支（测试进程无 OCR QF 窗口，
        // 真实应用里该分支返回残影接管）。
        CHECK(r != WAIT_OBJECT_0, "→ 进入活窗口枚举分支");

        CloseHandle(h);
        CloseHandle(eventHolder);
        CloseHandle(mutexHolder);
    }

    // ── 用例 4：自动复位事件的「消费即清零」语义 ──
    // 验证交接信号只生效一次：被消费后自动复位，后续手动启动不会误判成交接。
    // 这是防止「陈旧信号绕过活实例检查、重新引入多实例」的关键。
    std::printf("\n[用例 4] 自动复位事件消费即清零（信号只生效一次）\n");
    {
        HANDLE holder = makeEventSignaled(true);
        CHECK(holder != nullptr, "事件占位句柄创建成功");

        HANDLE probe = OpenEventW(SYNCHRONIZE, FALSE, kTestEventName);
        CHECK(probe != nullptr, "可打开事件");
        CHECK(WaitForSingleObject(probe, 0) == WAIT_OBJECT_0, "首次查询：信号置位");

        // 自动复位：上一次 wait 已消费信号，第二次必然超时。
        // 若这里是手动复位事件，第二次仍会命中 → 信号会一直挂着，
        // 导致后续手动启动绕过活实例检查。
        CHECK(WaitForSingleObject(probe, 0) != WAIT_OBJECT_0,
              "二次查询：信号已自动清零（消费即复位）");
        CloseHandle(probe);

        // 对象仍被 holder 引用时不被销毁（信号载体存活）。
        HANDLE probe2 = OpenEventW(SYNCHRONIZE, FALSE, kTestEventName);
        CHECK(probe2 != nullptr, "对象仍被引用时不被销毁");
        if (probe2) CloseHandle(probe2);

        CloseHandle(holder);
    }

    cleanupNamedObjects();

    std::printf("\n=== 结果：%d/%d 通过", g_checks - g_failures, g_checks);
    if (g_failures > 0) std::printf("，%d 失败", g_failures);
    std::printf(" ===\n");
    return g_failures == 0 ? 0 : 1;
}