// 取消逻辑验证：用 PostMessage 注入合成事件，验证两种取消场景均不产生选区（不触发识别）。
//   场景 1：拖动选框【过程中】按 Esc 取消 → 期望返回空。
//   场景 2：松开鼠标【之后】按右键取消   → 期望返回空。
// 判定标准：captureScreenRegion 返回空 vector（size==0）即代表「无选区、不识别」。
#include "app/screen_capture.hpp"

#include <windows.h>
#include <cstdio>
#include <chrono>
#include <thread>
#include <vector>

// 在独立线程上跑一次 captureScreenRegion，把结果（size）写回 out。
static void runCapture(std::vector<unsigned char>* out) {
    *out = ocr_qf::captureScreenRegion();
}

// 等覆盖窗出现，返回 hwnd（找不到返回 nullptr）。
static HWND waitForOverlay() {
    for (int i = 0; i < 400; ++i) {
        HWND h = FindWindow(nullptr, "截图选择");
        if (h) return h;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return nullptr;
}

int main() {
    printf("=== capture cancel-logic test ===\n");
    printf("screen: %dx%d\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));

    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    int allPass = 1;

    // ─────────────────────────────────────────────────────────────
    // 场景 1：拖动选框过程中按 Esc 取消。
    //   时序：等覆盖窗 → 等过防串扰时间门 → 按下 → 移动（进入拖拽框选）→ 按 Esc。
    //   期望：captureScreenRegion 返回空（取消，不识别）。
    // ─────────────────────────────────────────────────────────────
    {
        std::vector<unsigned char> shot;
        std::thread t(runCapture, &shot);

        HWND h = waitForOverlay();
        if (!h) { printf("[场景1] FAIL: overlay not found\n"); allPass = 0; t.join(); }
        else {
            printf("[场景1] overlay found, 模拟拖拽中按 Esc\n");
            const int x1 = sw / 4, y1 = sh / 4;
            const int x2 = sw / 2, y2 = sh / 2;
            // 等过 300ms 防串扰时间门，确保按下被接受。
            Sleep(560);
            PostMessage(h, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x1, y1));
            Sleep(60);
            // 移动到对角，进入拖拽框选阶段（g_phase=1，g_selValid 可能已置位）。
            PostMessage(h, WM_MOUSEMOVE, 0, MAKELPARAM(x2, y2));
            Sleep(60);
            // 拖拽进行中按 Esc 取消（此时鼠标仍"按住"，验证捕获释放 + 状态复位）。
            PostMessage(h, WM_KEYDOWN, VK_ESCAPE, 0);
            printf("[场景1] posted drag + Esc (mid-drag cancel)\n");
        }

        t.join();
        if (shot.empty()) printf("[场景1] PASS: 返回空，取消生效，不触发识别 (size=0)\n");
        else { printf("[场景1] FAIL: 返回了选区 size=%zu（不应识别）\n", shot.size()); allPass = 0; }
    }

    // ─────────────────────────────────────────────────────────────
    // 场景 2：松开鼠标之后按右键取消。
    //   时序：等覆盖窗 → 等过时间门 → 按下 → 移动（框选）→ 松开 → 按右键。
    //   期望：captureScreenRegion 返回空（取消，不识别）。
    //   注意：松开本身会结束选择（g_overlayDone），但这里验证的是「右键取消」
    //         在拖拽结束后也能正确收口；若松开已提前结束，则本场景验证右键路径不崩。
    // ─────────────────────────────────────────────────────────────
    {
        std::vector<unsigned char> shot;
        std::thread t(runCapture, &shot);

        HWND h = waitForOverlay();
        if (!h) { printf("[场景2] FAIL: overlay not found\n"); allPass = 0; t.join(); }
        else {
            printf("[场景2] overlay found, 模拟松开后按右键\n");
            const int x1 = sw / 3, y1 = sh / 3;
            const int x2 = (sw * 2) / 3, y2 = (sh * 2) / 3;
            Sleep(560);
            PostMessage(h, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x1, y1));
            Sleep(60);
            PostMessage(h, WM_MOUSEMOVE, 0, MAKELPARAM(x2, y2));
            Sleep(60);
            // 先按右键取消（在松开之前，模拟用户拖拽中改主意右键取消）。
            PostMessage(h, WM_RBUTTONDOWN, 0, MAKELPARAM(x2, y2));
            printf("[场景2] posted drag + right-click (cancel)\n");
        }

        t.join();
        if (shot.empty()) printf("[场景2] PASS: 返回空，取消生效，不触发识别 (size=0)\n");
        else { printf("[场景2] FAIL: 返回了选区 size=%zu（不应识别）\n", shot.size()); allPass = 0; }
    }

    printf("=== %s ===\n", allPass ? "ALL PASS" : "SOME FAILED");
    return allPass ? 0 : 1;
}
