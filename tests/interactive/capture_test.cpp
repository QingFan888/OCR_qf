// 独立测试：在独立线程上驱动 captureScreenRegion，并用 PostMessage 注入合成鼠标事件。
#include "app/screen_capture.hpp"

#include <windows.h>
#include <cstdio>
#include <chrono>
#include <thread>
#include <vector>

int main() {
    printf("=== capture pipeline test ===\n");
    printf("screen: %dx%d\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));

    // 独立线程：与真实代码一致 —— 在独立线程上创建覆盖窗并跑阻塞 GetMessage 循环。
    std::thread t([] {
        auto shot = ocr_qf::captureScreenRegion();
        printf("[capture-thread] captureScreenRegion returned, size=%zu\n", shot.size());
        if (!shot.empty()) {
            // 与 ort_engine.cpp / diag_log.hpp 一致：用 fopen_s 规避 MSVC C4996 弃用警告
            FILE* f = nullptr;
            if (fopen_s(&f, "capture_test_out.bmp", "wb") == 0 && f) {
                fwrite(shot.data(), 1, shot.size(), f);
                fclose(f);
            }
            printf("[capture-thread] wrote capture_test_out.bmp (%zu bytes)\n", shot.size());
        }
    });

    // 注入线程：等覆盖窗出现，然后 PostMessage 模拟单击。
    std::thread injector([] {
        HWND target = nullptr;
        for (int i = 0; i < 400; ++i) {
            target = FindWindow(nullptr, "截图选择");
            if (target) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        if (!target) { printf("[injector] overlay NOT found (timeout)\n"); return; }
        printf("[injector] overlay found hwnd=%p\n", (void*)target);
        int x = GetSystemMetrics(SM_CXSCREEN) / 2;
        int y = GetSystemMetrics(SM_CYSCREEN) / 2;

        // ── 阶段 1：模拟「触发按钮点击的残留按下+释放」（落在防串扰时间门 300ms 内）──
        // 预期：down 被时间门忽略，up 为孤儿释放被忽略（不结束选择）。
        Sleep(80);
        PostMessage(target, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        Sleep(30);
        PostMessage(target, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        printf("[injector] posted LEAKED LBUTTONDOWN/UP at (%d,%d) (early, t<300ms, expect ignored)\n", x, y);

        // ── 阶段 2：模拟「用户真正的全新按下」（时间门之后）──
        // 预期：down 被接受并画选框，up 结束选择 → 返回合法 BMP。
        Sleep(560);
        PostMessage(target, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        Sleep(50);
        PostMessage(target, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        printf("[injector] posted FRESH LBUTTONDOWN/UP at (%d,%d) (t>300ms, expect accepted)\n", x, y);
    });

    t.join();
    injector.join();

    printf("=== done ===\n");
    return 0;
}
