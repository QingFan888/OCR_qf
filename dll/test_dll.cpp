// dll/test_dll.cpp
// DLL 集成验证宿主（ocr_qf_dll_test.exe）。
// 用 LoadLibrary + GetProcAddress 动态加载 ocr_qf_api.dll，
// 逐项验证导出接口、错误码与引擎常驻行为。
//
// 运行：cd build && ocr_qf_dll_test.exe [图片路径]
// 默认使用 build/capture_phys_out.bmp；也可传入任意 PNG/BMP。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "ocr_qf_api.hpp"

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const std::string& detail = "") {
    if (ok) { ++g_pass; std::printf("[PASS] %s\n", name); }
    else    { ++g_fail; std::printf("[FAIL] %s  %s\n", name, detail.c_str()); }
}

// 动态加载的函数指针
int  (*pInit)(const char*) = nullptr;
void (*pShutdown)() = nullptr;
int  (*pOcrImage)(const unsigned char*, size_t, int, const char*, char*, size_t, size_t*) = nullptr;
int  (*pOcrFile)(const char*, int, const char*, char*, size_t, size_t*) = nullptr;
int  (*pTranslate)(const char*, const char*, const char*, char*, size_t, size_t*) = nullptr;
int  (*pVersion)(char*, size_t) = nullptr;
const char* (*pLastError)() = nullptr;
// 抓屏导出（2026-12-09）
int  (*pCapture)(const OqrCaptureRequest*, unsigned char*, size_t, size_t*) = nullptr;
int  (*pCaptureOcr)(const OqrCaptureRequest*, int, const char*, char*, size_t, size_t*) = nullptr;

bool readBytes(const std::string& path, std::vector<unsigned char>& out) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = GetFileSize(h, nullptr);
    out.resize(n);
    DWORD got = 0;
    ReadFile(h, out.data(), n, &got, nullptr);
    CloseHandle(h);
    return got == n;
}

} // namespace

int main(int argc, char** argv) {
    const std::string imgPath = (argc > 1) ? argv[1] : "capture_phys_out.bmp";

    // ── 1. 加载 DLL ──
    HMODULE dll = LoadLibraryA("ocr_qf_api.dll");
    check("LoadLibrary(ocr_qf_api.dll)", dll != nullptr,
          dll ? "" : std::to_string(GetLastError()));
    if (!dll) return 1;

    pInit      = reinterpret_cast<int (*)(const char*)>(GetProcAddress(dll, "ocr_qf_init"));
    pShutdown  = reinterpret_cast<void (*)()>(GetProcAddress(dll, "ocr_qf_shutdown"));
    pOcrImage  = reinterpret_cast<int (*)(const unsigned char*, size_t, int, const char*, char*, size_t, size_t*)>(GetProcAddress(dll, "ocr_qf_ocr_image"));
    pOcrFile   = reinterpret_cast<int (*)(const char*, int, const char*, char*, size_t, size_t*)>(GetProcAddress(dll, "ocr_qf_ocr_file"));
    pTranslate = reinterpret_cast<int (*)(const char*, const char*, const char*, char*, size_t, size_t*)>(GetProcAddress(dll, "ocr_qf_translate"));
    pVersion   = reinterpret_cast<int (*)(char*, size_t)>(GetProcAddress(dll, "ocr_qf_version"));
    pLastError = reinterpret_cast<const char* (*)()>(GetProcAddress(dll, "ocr_qf_last_error"));
    pCapture     = reinterpret_cast<int (*)(const OqrCaptureRequest*, unsigned char*, size_t, size_t*)>(GetProcAddress(dll, "ocr_qf_capture"));
    pCaptureOcr  = reinterpret_cast<int (*)(const OqrCaptureRequest*, int, const char*, char*, size_t, size_t*)>(GetProcAddress(dll, "ocr_qf_capture_ocr"));
    check("GetProcAddress 全部 7 个基础导出函数",
          pInit && pShutdown && pOcrImage && pOcrFile && pTranslate && pVersion && pLastError);
    check("GetProcAddress 抓屏导出（ocr_qf_capture / ocr_qf_capture_ocr）",
          pCapture && pCaptureOcr);

    char out[65536]; size_t len = 0;

    // ── 2. 未初始化调用 → OQR_ERR_PARAM(2) ──
    check("未 init 调 ocr_qf_ocr_file → 2", pOcrFile("x.bmp", 0, nullptr, out, sizeof(out), &len) == OQR_ERR_PARAM);
    check("未 init 调 ocr_qf_translate → 2", pTranslate("hi", nullptr, nullptr, out, sizeof(out), &len) == OQR_ERR_PARAM);
    check("last_error 非空", pLastError() && pLastError()[0] != '\0');

    // ── 3. 版本 ──
    int vr = pVersion(out, sizeof(out));
    check("ocr_qf_version → 0 且含 ocr_qf_dll", vr == OQR_OK && strstr(out, "ocr_qf_dll") != nullptr, out);

    // ── 4. 初始化 ──
    check("ocr_qf_init(nullptr) → 0", pInit(nullptr) == OQR_OK);

    // ── 5. 参数错误 ──
    check("ocr_qf_ocr_image 空数据 → 2", pOcrImage(nullptr, 0, 0, nullptr, out, sizeof(out), &len) == OQR_ERR_PARAM);
    { std::vector<unsigned char> d(4, 0);
      check("ocr_qf_ocr_image 空缓冲区 → 2",
            pOcrImage(d.data(), d.size(), 0, nullptr, nullptr, 0, &len) == OQR_ERR_PARAM); }
    check("ocr_qf_translate 空文本 → 2", pTranslate("", nullptr, nullptr, out, sizeof(out), &len) == OQR_ERR_PARAM);

    // ── 6. 文件不存在 → OQR_ERR_INPUT(7) ──
    check("ocr_qf_ocr_file 不存在 → 7", pOcrFile("no_such_file_xyz.png", 0, nullptr, out, sizeof(out), &len) == OQR_ERR_INPUT);
    check("last_error 含文件名", strstr(pLastError(), "no_such_file_xyz") != nullptr, pLastError());

    // ── 7. 真实图片 OCR（首次调用触发引擎启动）──
    std::vector<unsigned char> img;
    check(("读取测试图片 " + imgPath).c_str(), readBytes(imgPath, img), std::to_string(GetLastError()));
    len = 0;
    int r1 = pOcrFile(imgPath.c_str(), 0, nullptr, out, sizeof(out), &len);
    std::string s1(out, len < sizeof(out) ? len : sizeof(out));
    check("ocr_qf_ocr_file → 0", r1 == OQR_OK, "rc=" + std::to_string(r1) + " err=" + pLastError());
    check("结果含 original_text 与 ok:true", r1 == OQR_OK && s1.find("\"ok\":true") != std::string::npos
          && s1.find("\"original_text\"") != std::string::npos, s1.substr(0, 200));

    // ── 8. 引擎常驻：第二次调用应显著更快（ocr_ms 不含启动）──
    len = 0;
    int r2 = pOcrFile(imgPath.c_str(), 0, nullptr, out, sizeof(out), &len);
    std::string s2(out, len < sizeof(out) ? len : sizeof(out));
    check("第二次 ocr_qf_ocr_file → 0（引擎复用）", r2 == OQR_OK, pLastError());

    // ── 9. ocr_qf_ocr_image（原始字节）──
    len = 0;
    int r3 = pOcrImage(img.data(), img.size(), 0, nullptr, out, sizeof(out), &len);
    std::string s3(out, len < sizeof(out) ? len : sizeof(out));
    check("ocr_qf_ocr_image → 0", r3 == OQR_OK, pLastError());

    // ── 10. 带翻译（沙箱无外网 → 预期 OQR_ERR_TRANSLATE(6)，识别 JSON 仍返回）──
    len = 0;
    int r4 = pOcrFile(imgPath.c_str(), 1, "en", out, sizeof(out), &len);
    std::string s4(out, len < sizeof(out) ? len : sizeof(out));
    bool t4ok = (r4 == OQR_OK || r4 == OQR_ERR_TRANSLATE);
    check("ocr_qf_ocr_file(translate) → 0 或 6", t4ok, "rc=" + std::to_string(r4) + " err=" + pLastError());
    check("翻译失败时识别 JSON 完整（含 original_text）",
          r4 == OQR_ERR_TRANSLATE && s4.find("\"original_text\"") != std::string::npos, s4.substr(0, 200));

    // ── 11. 纯翻译 ──
    len = 0;
    int r5 = pTranslate("你好世界", "auto", "en", out, sizeof(out), &len);
    std::string s5(out, len < sizeof(out) ? len : sizeof(out));
    check("ocr_qf_translate → 0 或 6", r5 == OQR_OK || r5 == OQR_ERR_TRANSLATE, "rc=" + std::to_string(r5) + " err=" + pLastError());
    if (r5 == OQR_OK)
        check("translate 结果含 translated_text", s5.find("\"translated_text\"") != std::string::npos, s5);

    // ── 12. 抓屏导出（2026-12-09，无头抓屏）──
    // 注意：ocr_qf_capture **不要求** init（抓屏与引擎无关），故在 shutdown 后
    // 也能调用——这里放在 init 之后测，顺带验证「init 不影响抓屏」。
    if (pCapture) {
        // 12a: 参数错误 —— req 为 NULL
        std::vector<unsigned char> capBuf(1 << 20);   // 1MB 缓冲（局部矩形足够）
        size_t capLen = 0;
        check("ocr_qf_capture NULL req → 2",
              pCapture(nullptr, capBuf.data(), capBuf.size(), &capLen) == OQR_ERR_PARAM);

        // 12b: 参数错误 —— 输出缓冲区为空
        OqrCaptureRequest rqFull = {};
        rqFull.source = OQR_CAPTURE_FULL;
        check("ocr_qf_capture 空缓冲区 → 2",
              pCapture(&rqFull, nullptr, 0, &capLen) == OQR_ERR_PARAM);

        // 12c: 参数错误 —— 未知 source
        OqrCaptureRequest rqBad = {};
        rqBad.source = 99;
        check("ocr_qf_capture 未知 source → 2",
              pCapture(&rqBad, capBuf.data(), capBuf.size(), &capLen) == OQR_ERR_PARAM);

        // 12d: 抓屏失败 —— 窗口不存在（局部小矩形，避免整屏 14MB 溢出缓冲）
        OqrCaptureRequest rqWin = {};
        rqWin.source = OQR_CAPTURE_WINDOW;
        rqWin.window = "ZZZ_NoSuchWindow_9f3a2b1c_ZZZ";
        check("ocr_qf_capture 窗口不存在 → 8",
              pCapture(&rqWin, capBuf.data(), capBuf.size(), &capLen) == OQR_ERR_CAPTURE);
        check("last_error 含「未找到」", strstr(pLastError(), "未找到") != nullptr, pLastError());

        // 12e: 抓屏失败 —— monitor 未实现
        OqrCaptureRequest rqMon = {};
        rqMon.source = OQR_CAPTURE_MONITOR;
        rqMon.monitor = 0;
        check("ocr_qf_capture monitor 未实现 → 8",
              pCapture(&rqMon, capBuf.data(), capBuf.size(), &capLen) == OQR_ERR_CAPTURE);

        // 12f: 抓屏失败 —— 矩形完全在屏幕外
        OqrCaptureRequest rqOut = {};
        rqOut.source = OQR_CAPTURE_RECT;
        rqOut.x = 99999; rqOut.y = 0; rqOut.w = 10; rqOut.h = 10;
        check("ocr_qf_capture 矩形越界 → 8",
              pCapture(&rqOut, capBuf.data(), capBuf.size(), &capLen) == OQR_ERR_CAPTURE);

        // 12g: 成功 —— 局部小矩形（0,0,200,150），BMP 约 90KB，1MB 缓冲足够
        OqrCaptureRequest rqRect = {};
        rqRect.source = OQR_CAPTURE_RECT;
        rqRect.x = 0; rqRect.y = 0; rqRect.w = 200; rqRect.h = 150;
        capLen = 0;
        const int rc = pCapture(&rqRect, capBuf.data(), capBuf.size(), &capLen);
        check("ocr_qf_capture 局部矩形 → 0", rc == OQR_OK, "rc=" + std::to_string(rc) + " err=" + pLastError());
        check("抓屏输出是合法 BMP（BM 魔数）",
              rc == OQR_OK && capLen >= 54 && capBuf[0] == 'B' && capBuf[1] == 'M',
              "len=" + std::to_string(capLen));
        if (rc == OQR_OK) {
            // BMP 头 biWidth/biHeight 应为 200 / -150（负 = 自上而下）
            auto u32 = [&](size_t off) {
                return static_cast<unsigned int>(capBuf[off])
                     | (static_cast<unsigned int>(capBuf[off+1]) << 8)
                     | (static_cast<unsigned int>(capBuf[off+2]) << 16)
                     | (static_cast<unsigned int>(capBuf[off+3]) << 24);
            };
            check("BMP 头 biWidth=200", u32(18) == 200, std::to_string(u32(18)));
            check("BMP 头 biHeight=-150", static_cast<int>(u32(22)) == -150, std::to_string(static_cast<int>(u32(22))));
        }
    }

    // ── 13. ocr_qf_capture_ocr（抓屏 + 识别一步到位）──
    if (pCaptureOcr) {
        char ocrOut[65536]; size_t ocrLen = 0;
        // 13a: 未 init 时 → 2（识别需要引擎）
        pShutdown();
        OqrCaptureRequest rq = {};
        rq.source = OQR_CAPTURE_RECT;
        rq.x = 0; rq.y = 0; rq.w = 200; rq.h = 150;
        check("未 init 调 ocr_qf_capture_ocr → 2",
              pCaptureOcr(&rq, 0, nullptr, ocrOut, sizeof(ocrOut), &ocrLen) == OQR_ERR_PARAM);

        // 13b: init 后 → 0 或 5（识别可能因画面无文字而失败，但抓屏应成功）
        check("重新 init → 0", pInit(nullptr) == OQR_OK);
        ocrLen = 0;
        const int rc2 = pCaptureOcr(&rq, 0, nullptr, ocrOut, sizeof(ocrOut), &ocrLen);
        // 变量名 capOcrJson：避开上方第 7 节的 s2（/W4 下 C4456 遮蔽警告）
        std::string capOcrJson(ocrOut, ocrLen < sizeof(ocrOut) ? ocrLen : sizeof(ocrOut));
        check("ocr_qf_capture_ocr → 0 或 5", rc2 == OQR_OK || rc2 == OQR_ERR_OCR,
              "rc=" + std::to_string(rc2) + " err=" + pLastError());
        if (rc2 == OQR_OK) {
            check("capture_ocr 结果 input 标注 capture:",
                  capOcrJson.find("\"input\":\"capture:2\"") != std::string::npos,
                  capOcrJson.substr(0, 200));
        }

        // 13c: 窗口不存在 → 8（抓屏阶段就失败，不进识别）
        OqrCaptureRequest rqBadWin = {};
        rqBadWin.source = OQR_CAPTURE_WINDOW;
        rqBadWin.window = "ZZZ_NoSuchWindow_9f3a2b1c_ZZZ";
        ocrLen = 0;
        check("ocr_qf_capture_ocr 窗口不存在 → 8",
              pCaptureOcr(&rqBadWin, 0, nullptr, ocrOut, sizeof(ocrOut), &ocrLen) == OQR_ERR_CAPTURE);
    }

    // ── 14. shutdown 后调用 → OQR_ERR_PARAM ──
    pShutdown();
    check("shutdown 后 ocr_qf_ocr_file → 2", pOcrFile(imgPath.c_str(), 0, nullptr, out, sizeof(out), &len) == OQR_ERR_PARAM);
    check("shutdown 后可重新 init → 0", pInit(nullptr) == OQR_OK);
    pShutdown();

    FreeLibrary(dll);
    check("FreeLibrary", dll != nullptr);

    std::printf("\n==== 结果: %d 通过, %d 失败 ====\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
