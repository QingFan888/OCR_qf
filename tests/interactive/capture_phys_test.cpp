// 复现「真实物理点击」路径：用 SendInput 模拟真实鼠标点击（而非 PostMessage），
// 在独立线程上创建覆盖窗并泵送，验证物理输入能否到达覆盖窗并完成选择。
// 与 PostMessage 的差异：SendInput 走 Windows 输入管理器 → 命中测试 → 最顶层窗口，
// 这正是真实用户点击的路径，能暴露「覆盖窗收不到真实点击」的问题。
#include "app/screen_capture.hpp"

#include <windows.h>
#include <cstdio>
#include <chrono>
#include <thread>
#include <vector>

static UINT sendMouse(UINT flags, int x, int y) {
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dx = x;
    in.mi.dy = y;
    in.mi.dwFlags = flags;
    return SendInput(1, &in, sizeof(INPUT));
}

static void moveAndClick(int x, int y) {
    int sx = (x * 65535) / GetSystemMetrics(SM_CXSCREEN);
    int sy = (y * 65535) / GetSystemMetrics(SM_CYSCREEN);
    UINT r1 = sendMouse(MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE, sx, sy);
    Sleep(80);
    UINT r2 = sendMouse(MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_LEFTDOWN, sx, sy);
    Sleep(80);
    UINT r3 = sendMouse(MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_LEFTUP, sx, sy);
    printf("[injector] SendInput results: move=%u down=%u up=%u\n", r1, r2, r3);
}

int main() {
    printf("=== physical-click (SendInput) capture test ===\n");
    printf("screen: %dx%d\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));

    // 独立线程：与真实代码一致 —— 在独立线程上创建覆盖窗并跑阻塞 GetMessage 循环。
    std::thread t([] {
        auto shot = ocr_qf::captureScreenRegion();
        printf("[capture-thread] captureScreenRegion returned, size=%zu\n", shot.size());
        if (!shot.empty()) {
            // 与 ort_engine.cpp / diag_log.hpp 一致：用 fopen_s 规避 MSVC C4996 弃用警告
            FILE* f = nullptr;
            if (fopen_s(&f, "capture_phys_out.bmp", "wb") == 0 && f) {
                fwrite(shot.data(), 1, shot.size(), f);
                fclose(f);
            }
            printf("[capture-thread] wrote capture_phys_out.bmp (%zu bytes)\n", shot.size());
        } else {
            printf("[capture-thread] EMPTY -> 物理点击未完成选择\n");
        }
    });

    // 注入线程：等覆盖窗出现，再用 SendInput 模拟「真实物理点击」。
    std::thread injector([] {
        HWND target = nullptr;
        for (int i = 0; i < 400; ++i) {
            target = FindWindow(nullptr, "截图选择");
            if (target) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        if (!target) { printf("[injector] overlay NOT found (timeout)\n"); return; }
        printf("[injector] overlay found hwnd=%p\n", (void*)target);
        Sleep(400);  // 等覆盖窗铺暗并显示
        int x = GetSystemMetrics(SM_CXSCREEN) / 2;
        int y = GetSystemMetrics(SM_CYSCREEN) / 2;
        printf("[injector] SendInput physical click at (%d,%d)\n", x, y);
        moveAndClick(x, y);
        Sleep(300);
        printf("[injector] click done\n");
    });

    t.join();
    injector.join();
    printf("=== done ===\n");
    return 0;
}
