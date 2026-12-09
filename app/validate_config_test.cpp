// app/validate_config_test.cpp
// 配置校验集中化（步骤 G）的单元测试：clampTileSize / clampRefineThreshold /
// clampIntraThreads / clampGraphOpt / validateConfig / loadConfig / saveConfig
// 全链路。不依赖 ONNX Runtime 与 OpenCV，可独立构建运行。
//
// 验证目标（与 config/app_config.cpp 的集中化规则一一对应）：
//   1. 单字段钳制：边界值、越界收敛、0 的「关闭/自动」语义保留；
//   2. validateConfig：整体校验把全部数值字段收敛到合法域，幂等；
//   3. loadConfig：手改 config.ini 的越界值（负数/超范围/非法文本）
//      落盘前即被钳制或回落默认——这是「GUI/CLI 共用」的核心保证；
//   4. saveConfig：代码写入的非法值（含 GUI onChange 路径）落盘前被兜底钳制，
//      重新 load 后与钳制后期望一致（round-trip 一致性）。
//
// 注意（本项目编码坑的教训）：期望值一律用显式 ASCII/数字构造，
// 断言标签用英文，避免 MSVC 源文件编码（GBK/UTF-8）差异干扰。
#include "config/app_config.hpp"
#include <cmath>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>

using namespace ocr_qf;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

// 写一个临时 config.ini（UTF-8 无 BOM；本项目 loadConfig 用 std::ifstream 逐行解析）
static void writeIni(const std::string& path, const std::string& content) {
    std::ofstream fout(path, std::ios::binary);
    fout << content;
}

int main() {
    // 禁用 stdout 缓冲：防止重定向到文件时缓冲不 flush 导致误判挂起。
    setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string iniPath = "validate_config_test_tmp.ini";

    // ── 用例 1：clampTileSize 边界与语义 ──
    {
        check(clampTileSize(0) == 0, "case1: 0 stays 0 (disabled)");
        check(clampTileSize(-5) == 0, "case1b: negative -> 0 (disabled)");
        check(clampTileSize(512) == 512, "case1c: in-range unchanged");
        check(clampTileSize(1) == kClampTileMin, "case1d: 1 clamps up to 64");
        check(clampTileSize(63) == kClampTileMin, "case1e: 63 clamps up to 64");
        check(clampTileSize(64) == 64, "case1f: 64 is lower bound, unchanged");
        check(clampTileSize(4096) == 4096, "case1g: 4096 is upper bound");
        check(clampTileSize(4097) == kClampTileMax, "case1h: 4097 clamps down to 4096");
        check(clampTileSize(99999) == kClampTileMax, "case1i: huge clamps to 4096");
    }

    // ── 用例 2：clampRefineThreshold 边界 ──
    {
        check(clampRefineThreshold(0.75) == 0.75, "case2: default unchanged");
        check(clampRefineThreshold(0.0) == kClampRefineThrMin, "case2b: 0 clamps to 0.1");
        check(clampRefineThreshold(-1.0) == kClampRefineThrMin, "case2c: negative clamps to 0.1");
        check(clampRefineThreshold(0.1) == 0.1, "case2d: 0.1 is lower bound");
        check(clampRefineThreshold(0.99) == 0.99, "case2e: 0.99 is upper bound");
        check(clampRefineThreshold(1.0) == kClampRefineThrMax, "case2f: 1.0 clamps to 0.99");
        check(clampRefineThreshold(5.0) == kClampRefineThrMax, "case2g: huge clamps to 0.99");
    }

    // ── 用例 3：clampIntraThreads 边界与语义 ──
    {
        check(clampIntraThreads(0) == 0, "case3: 0 stays 0 (auto)");
        check(clampIntraThreads(-3) == 0, "case3b: negative -> 0 (auto)");
        check(clampIntraThreads(8) == 8, "case3c: in-range unchanged");
        check(clampIntraThreads(1) == kClampThreadsMin, "case3d: 1 is lower bound");
        check(clampIntraThreads(256) == kClampThreadsMax, "case3e: 256 is upper bound");
        check(clampIntraThreads(257) == kClampThreadsMax, "case3f: 257 clamps to 256");
        check(clampIntraThreads(100000) == kClampThreadsMax, "case3g: huge clamps to 256");
    }

    // ── 用例 4：clampGraphOpt 仅 0/1 ──
    {
        check(clampGraphOpt(0) == 0, "case4: 0 stays 0");
        check(clampGraphOpt(1) == 1, "case4b: 1 stays 1");
        check(clampGraphOpt(2) == 0, "case4c: 2 -> 0");
        check(clampGraphOpt(-1) == 0, "case4d: negative -> 0");
        check(clampGraphOpt(99) == 0, "case4e: large -> 0");
    }

    // ── 用例 5：validateConfig 整体校验 + 幂等 ──
    {
        AppConfig c;
        c.det_tile_size = 99999;            // 越上界 → 4096
        c.rec_refine_threshold = 5.0;       // 越上界 → 0.99
        c.rec_intra_threads = -7;           // 负值 → 0（自动）
        c.rec_graph_opt = 3;                // 非法 → 0
        c.font_size = 1000.0f;             // UI 越界（C1）→ 40
        c.toast_duration_sec = 999.0f;     // UI 越界（C1）→ 10
        c.toast_font_size_line1 = -5.0f;   // UI 越界（C1）→ 8
        c.toast_font_size = 100.0f;        // UI 越界（C1）→ 48
        validateConfig(c);
        check(c.det_tile_size == kClampTileMax, "case5: tile clamped by validateConfig");
        check(c.rec_refine_threshold == kClampRefineThrMax, "case5b: threshold clamped");
        check(c.rec_intra_threads == 0, "case5c: threads fallback 0");
        check(c.rec_graph_opt == 0, "case5d: graph_opt fallback 0");
        check(c.font_size == kClampFontSizeMax, "case5g: font_size clamped to 40 (C1)");
        check(c.toast_duration_sec == kClampToastDurMax, "case5h: toast_dur clamped to 10 (C1)");
        check(c.toast_font_size_line1 == kClampToastFsMin, "case5i: toast_fs1 clamped to 8 (C1)");
        check(c.toast_font_size == kClampToastFsMax, "case5j: toast_fs clamped to 48 (C1)");
        // 幂等：再跑一遍结果不变
        AppConfig c2 = c;
        validateConfig(c2);
        check(c2.det_tile_size == c.det_tile_size &&
              c2.rec_refine_threshold == c.rec_refine_threshold &&
              c2.rec_intra_threads == c.rec_intra_threads &&
              c2.rec_graph_opt == c.rec_graph_opt &&
              c2.font_size == c.font_size &&
              c2.toast_duration_sec == c.toast_duration_sec &&
              c2.toast_font_size_line1 == c.toast_font_size_line1 &&
              c2.toast_font_size == c.toast_font_size,
              "case5e: validateConfig idempotent");
        // 合法值不受影响
        AppConfig ok;
        ok.det_tile_size = 512;
        ok.rec_refine_threshold = 0.6;
        ok.rec_intra_threads = 4;
        ok.rec_graph_opt = 1;
        ok.font_size = 16.0f;
        ok.toast_duration_sec = 2.5f;
        ok.toast_font_size_line1 = 11.0f;
        ok.toast_font_size = 12.0f;
        validateConfig(ok);
        check(ok.det_tile_size == 512 && ok.rec_refine_threshold == 0.6 &&
              ok.rec_intra_threads == 4 && ok.rec_graph_opt == 1 &&
              ok.font_size == 16.0f && ok.toast_duration_sec == 2.5f &&
              ok.toast_font_size_line1 == 11.0f && ok.toast_font_size == 12.0f,
              "case5f: valid values untouched");
    }

    // ── 用例 6：loadConfig 钳制手改的越界值（GUI/CLI 共用的核心保证）──
    {
        writeIni(iniPath,
            "engine=Onnx\n"
            "det.tile_size=99999\n"        // 越上界 → 4096
            "rec.refine_threshold=2.5\n"   // 越上界 → 0.99
            "rec.intra_threads=-4\n"       // 负值 → 0
            "rec.graph_opt=7\n"            // 非法 → 0
        );
        AppConfig c;
        bool ok = loadConfig(iniPath, c);
        check(ok, "case6: loadConfig succeeds");
        check(c.engine == EngineType::Onnx, "case6b: engine parsed");
        check(c.det_tile_size == kClampTileMax, "case6c: tile clamped on load");
        check(c.rec_refine_threshold == kClampRefineThrMax, "case6d: threshold clamped on load");
        check(c.rec_intra_threads == 0, "case6e: threads fallback on load");
        check(c.rec_graph_opt == 0, "case6f: graph_opt fallback on load");
    }

    // ── 用例 7：loadConfig 非法文本回落（stoi/stod 抛异常路径）──
    // 实测 MSVC stoi 行为："1e99" 只解析前缀 "1" 返回 1（不抛）；
    // "99999999999"（超 int 范围）与 "abc"（非法字符）才抛 out_of_range/
    // invalid_argument → catch 回落。此处用真实越界值验证回落路径。
    {
        writeIni(iniPath,
            "engine=Onnx\n"
            "det.tile_size=abc\n"              // 非法 → 0（关闭）
            "rec.refine_threshold=xyz\n"       // 非法 → 默认 0.75
            "rec.intra_threads=99999999999\n"  // 超 int 范围 → stoi 抛异常 → 回落 0
        );
        AppConfig c;
        bool ok = loadConfig(iniPath, c);
        check(ok, "case7: loadConfig succeeds with bad text");
        check(c.det_tile_size == 0, "case7b: bad tile text -> 0");
        check(std::fabs(c.rec_refine_threshold - 0.75) < 1e-9, "case7c: bad threshold -> 0.75");
        check(c.rec_intra_threads == 0, "case7d: out-of-range int -> 0 (auto)");
    }

    // ── 用例 8：loadConfig 合法值原样通过（不误伤）──
    {
        writeIni(iniPath,
            "engine=Onnx\n"
            "det.tile_size=512\n"
            "rec.refine_threshold=0.6\n"
            "rec.intra_threads=8\n"
            "rec.graph_opt=1\n"
        );
        AppConfig c;
        bool ok = loadConfig(iniPath, c);
        check(ok && c.det_tile_size == 512 &&
              std::fabs(c.rec_refine_threshold - 0.6) < 1e-9 &&
              c.rec_intra_threads == 8 && c.rec_graph_opt == 1,
              "case8: valid ini passes through unchanged");
    }

    // ── 用例 9：saveConfig 兜底钳制（代码写入非法值 → 落盘合法）──
    {
        AppConfig c;
        c.det_tile_size = 99999;          // 代码越界写入
        c.rec_refine_threshold = -2.0;    // 代码越界写入
        c.rec_intra_threads = 5000;       // 代码越界写入
        c.rec_graph_opt = 9;              // 代码非法写入
        bool ok = saveConfig(iniPath, c);
        check(ok, "case9: saveConfig succeeds");
        // 重新加载：落盘值应已被钳制
        AppConfig back;
        bool ok2 = loadConfig(iniPath, back);
        check(ok2 && back.det_tile_size == kClampTileMax,
              "case9b: saved tile clamped on disk");
        check(back.rec_refine_threshold == kClampRefineThrMin,
              "case9c: saved threshold clamped on disk");
        check(back.rec_intra_threads == kClampThreadsMax,
              "case9d: saved threads clamped on disk");
        check(back.rec_graph_opt == 0, "case9e: saved graph_opt fallback on disk");
        // 原 cfg 不被修改（saveConfig 用局部副本，入参 const）
        check(c.det_tile_size == 99999 && c.rec_intra_threads == 5000,
              "case9f: input cfg untouched by saveConfig");
    }

    // ── 用例 10：round-trip 一致性（save → load 后值稳定）──
    {
        AppConfig c;
        c.det_tile_size = 512;
        c.rec_refine_threshold = 0.85;
        c.rec_intra_threads = 6;
        c.rec_graph_opt = 1;
        saveConfig(iniPath, c);
        AppConfig back;
        loadConfig(iniPath, back);
        check(back.det_tile_size == 512 &&
              std::fabs(back.rec_refine_threshold - 0.85) < 1e-9 &&
              back.rec_intra_threads == 6 && back.rec_graph_opt == 1,
              "case10: round-trip stable for valid values");
    }

    // ── 用例 11：配置写盘防抖（2026-12-08，P1-I4）──
    // requestConfigSave 只记录请求，worker 静默期后落盘；flushConfigSave 强制落盘。
    // 验证：① 多次请求只保留最新值；② flush 后落盘内容正确；③ 落盘经 validateConfig 兜底。
    // 注意：防抖 worker 是 detached 常驻线程，进程退出时不 join。若在
    // flush 之后仍有 worker 正在落盘（或静默期未到），进程析构阶段
    // std::thread 析构会触发 terminate。因此本用例末尾必须等待 worker
    // 完全空闲（再 flush 一次直到 pending 清空）后才允许 main 返回。
    {
        const std::string debPath = "validate_config_test_debounce.ini";
        std::remove(debPath.c_str());
        // 连续 3 次请求（模拟滑块拖动），最后一次 det_tile_size=777 必须落盘
        AppConfig c1, c2, c3;
        c1.det_tile_size = 100;
        c2.det_tile_size = 200;
        c3.det_tile_size = 777;
        requestConfigSave(debPath, c1);
        requestConfigSave(debPath, c2);
        requestConfigSave(debPath, c3);
        flushConfigSave();
        AppConfig back;
        bool loaded = loadConfig(debPath, back);
        check(loaded && back.det_tile_size == 777,
              "case11: debounce flush writes last request");
        // flush 幂等：无挂起请求时立即返回（不阻塞、不产生多余写）
        flushConfigSave();
        std::remove(debPath.c_str());
    }

    // ── 用例 12：readIniBoolEarly（2026-12-08，P1-C2 抽取）──
    // 语义：0/false/False/no → false；其余非空值/键缺失/文件缺失 → true（默认开启）。
    {
        const std::string iniPath2 = "validate_config_test_ini2.ini";
        writeIni(iniPath2,
                 "ui.tray_on_close=0\n"
                 "external.cli.enabled=false\n"
                 "external.http.enabled=False\n"
                 "external.dll.enabled=no\n"
                 "ui.custom=1\n");
        check(!readIniBoolEarly(iniPath2, "ui.tray_on_close"),
              "case12: 0 -> false");
        check(!readIniBoolEarly(iniPath2, "external.cli.enabled"),
              "case12b: false -> false");
        check(!readIniBoolEarly(iniPath2, "external.http.enabled"),
              "case12c: False -> false");
        check(!readIniBoolEarly(iniPath2, "external.dll.enabled"),
              "case12d: no -> false");
        check(readIniBoolEarly(iniPath2, "ui.custom"),
              "case12e: non-empty non-false -> true");
        check(readIniBoolEarly(iniPath2, "missing.key"),
              "case12f: missing key -> true (default on)");
        check(readIniBoolEarly("validate_config_test_missing_file.ini", "any.key"),
              "case12g: missing file -> true (default on)");
        std::remove(iniPath2.c_str());
    }

    // ── 用例 13：security.allow_invalid_cert 开关（2026-12-08，P0-SEC1）──
    // 默认 false（严格校验）；显式 1 落盘后 round-trip 稳定为 true。
    {
        AppConfig c;
        check(c.allow_invalid_cert == false,
              "case13: default allow_invalid_cert is false (strict TLS)");
        c.allow_invalid_cert = true;
        saveConfig(iniPath, c);
        AppConfig back;
        loadConfig(iniPath, back);
        check(back.allow_invalid_cert == true,
              "case13b: saved allow_invalid_cert=1 round-trips to true");
        writeIni(iniPath, "security.allow_invalid_cert=0\n");
        AppConfig back2;
        loadConfig(iniPath, back2);
        check(back2.allow_invalid_cert == false,
              "case13c: explicit 0 -> false (strict TLS)");
        writeIni(iniPath, "security.allow_invalid_cert=1\n");
        AppConfig back3;
        loadConfig(iniPath, back3);
        check(back3.allow_invalid_cert == true,
              "case13d: explicit 1 -> true (user opted in)");
    }

    // ── 用例 14：UI 字号/时长单字段钳制（2026-12-08，C1）──
    // 与设置页 slider .range() 一致：font 10~40 / toast_dur 0~10（0=不弹）/ toast_fs 8~48
    {
        // font_size：10~40
        check(clampFontSize(13.0f) == 13.0f, "case14: font in-range unchanged");
        check(clampFontSize(10.0f) == kClampFontSizeMin, "case14b: font 10 is lower bound");
        check(clampFontSize(40.0f) == kClampFontSizeMax, "case14c: font 40 is upper bound");
        check(clampFontSize(9.9f) == kClampFontSizeMin, "case14d: font 9.9 clamps to 10");
        check(clampFontSize(1000.0f) == kClampFontSizeMax, "case14e: font 1000 clamps to 40");
        check(clampFontSize(-3.0f) == kClampFontSizeMin, "case14f: font negative clamps to 10");
        // toast_duration：0 保留语义；负值→0；正数钳 0~10
        check(clampToastDuration(0.0f) == 0.0f, "case14g: dur 0 stays 0 (no toast)");
        check(clampToastDuration(-2.0f) == 0.0f, "case14h: dur negative -> 0");
        check(clampToastDuration(3.0f) == 3.0f, "case14i: dur in-range unchanged");
        check(clampToastDuration(10.0f) == kClampToastDurMax, "case14j: dur 10 is upper bound");
        check(clampToastDuration(999.0f) == kClampToastDurMax, "case14k: dur 999 clamps to 10");
        // toast 字号：8~48（两行共用同一钳制）
        check(clampToastFontSize(11.0f) == 11.0f, "case14l: toast_fs in-range unchanged");
        check(clampToastFontSize(8.0f) == kClampToastFsMin, "case14m: toast_fs 8 is lower bound");
        check(clampToastFontSize(48.0f) == kClampToastFsMax, "case14n: toast_fs 48 is upper bound");
        check(clampToastFontSize(7.0f) == kClampToastFsMin, "case14o: toast_fs 7 clamps to 8");
        check(clampToastFontSize(100.0f) == kClampToastFsMax, "case14p: toast_fs 100 clamps to 48");
        check(clampToastFontSize(-1.0f) == kClampToastFsMin, "case14q: toast_fs negative clamps to 8");
    }

    // ── 用例 15：UI 字号/时长 loadConfig/saveConfig 全链路（C1）──
    // 手改 config.ini 的越界值在 load 后被钳制；代码写入的非法值在 save 后被兜底。
    {
        writeIni(iniPath,
            "ui.font_size=1000\n"           // 越上界 → 40
            "ui.toast_duration_sec=-3\n"    // 负值 → 0（不弹）
            "ui.toast_font_size_line1=100\n"// 越上界 → 48
            "ui.toast_font_size=0.5\n"      // 越下界 → 8
        );
        AppConfig c;
        bool ok = loadConfig(iniPath, c);
        check(ok, "case15: loadConfig succeeds with ui overflow");
        check(c.font_size == kClampFontSizeMax, "case15b: font clamped on load");
        check(c.toast_duration_sec == 0.0f, "case15c: dur negative -> 0 on load");
        check(c.toast_font_size_line1 == kClampToastFsMax, "case15d: toast_fs1 clamped on load");
        check(c.toast_font_size == kClampToastFsMin, "case15e: toast_fs clamped on load");

        // save 兜底：代码越界写入 → 落盘合法
        AppConfig bad;
        bad.font_size = 999.0f;
        bad.toast_duration_sec = 50.0f;
        bad.toast_font_size_line1 = 2.0f;
        bad.toast_font_size = -10.0f;
        bool ok2 = saveConfig(iniPath, bad);
        check(ok2, "case15f: saveConfig succeeds with ui overflow");
        AppConfig back;
        bool ok3 = loadConfig(iniPath, back);
        check(ok3 && back.font_size == kClampFontSizeMax &&
              back.toast_duration_sec == kClampToastDurMax &&
              back.toast_font_size_line1 == kClampToastFsMin &&
              back.toast_font_size == kClampToastFsMin,
              "case15g: saved ui values clamped on disk");

        // 非法文本回落（stof 抛异常路径）：保持默认，再经 validateConfig
        writeIni(iniPath,
            "ui.font_size=abc\n"
            "ui.toast_duration_sec=nan\n"       // stof("nan") 返回 NaN → isfinite 拦截 → 默认 3
            "ui.toast_font_size_line1=xyz\n"
            "ui.toast_font_size=\n"
        );
        AppConfig c2;
        bool ok4 = loadConfig(iniPath, c2);
        check(ok4, "case15h: loadConfig succeeds with bad ui text");
        check(c2.font_size == 13.0f, "case15i: bad font text -> default 13");
        check(c2.toast_duration_sec == 3.0f, "case15j: nan dur -> default 3");
        check(c2.toast_font_size_line1 == 11.0f, "case15k: bad fs1 text -> default 11");
        check(c2.toast_font_size == 12.0f, "case15l: empty fs text -> default 12");

        // round-trip：合法 UI 值稳定
        writeIni(iniPath,
            "ui.font_size=16\n"
            "ui.toast_duration_sec=2.5\n"
            "ui.toast_font_size_line1=11\n"
            "ui.toast_font_size=12\n"
        );
        AppConfig c3;
        bool ok5 = loadConfig(iniPath, c3);
        check(ok5 && c3.font_size == 16.0f && c3.toast_duration_sec == 2.5f &&
              c3.toast_font_size_line1 == 11.0f && c3.toast_font_size == 12.0f,
              "case15m: valid ui values round-trip stable");
    }

    // ── 用例 16：external.http.port 格式校验（2026-12-08，C2）──
    // 非法（非数字/越界/前导零/空）→ validateConfig 回落默认 8080；
    // 合法值原样通过；saveConfig 兜底；loadConfig 全链路。
    {
        check(validHttpPort("8080"), "case16a: valid 8080");
        check(validHttpPort("1"), "case16b: valid lower bound 1");
        check(validHttpPort("65535"), "case16c: valid upper bound 65535");
        check(!validHttpPort("0"), "case16d: 0 rejected (below min)");
        check(!validHttpPort("65536"), "case16e: 65536 rejected (above max)");
        check(!validHttpPort("99999"), "case16f: 99999 rejected");
        check(!validHttpPort("abc"), "case16g: non-numeric rejected");
        check(!validHttpPort(""), "case16h: empty rejected");
        check(!validHttpPort("08080"), "case16i: leading zero rejected");
        check(!validHttpPort("-1"), "case16j: negative rejected");
        check(!validHttpPort("8080 "), "case16k: trailing space rejected");
        check(!validHttpPort("80 80"), "case16l: embedded space rejected");

        // loadConfig：非法端口在 load 后被钳制为默认
        writeIni(iniPath, "external.http.port=abc\n");
        AppConfig c;
        bool ok = loadConfig(iniPath, c);
        check(ok, "case16m: loadConfig succeeds with bad port");
        check(c.external_http_port == "8080", "case16n: bad port -> default 8080 on load");

        writeIni(iniPath, "external.http.port=99999\n");
        AppConfig c2;
        bool ok2 = loadConfig(iniPath, c2);
        check(ok2 && c2.external_http_port == "8080",
              "case16o: out-of-range port -> default 8080 on load");

        // 合法值 round-trip
        writeIni(iniPath, "external.http.port=9090\n");
        AppConfig c3;
        bool ok3 = loadConfig(iniPath, c3);
        check(ok3 && c3.external_http_port == "9090",
              "case16p: valid port round-trip stable");

        // saveConfig 兜底：代码写入非法端口 → 落盘默认
        AppConfig bad;
        bad.external_http_port = "not-a-port";
        bool ok4 = saveConfig(iniPath, bad);
        check(ok4, "case16q: saveConfig succeeds with bad port");
        AppConfig back;
        bool ok5 = loadConfig(iniPath, back);
        check(ok5 && back.external_http_port == "8080",
              "case16r: saved bad port clamped to default on disk");
    }

    // ── case17: HTTP 交互式截图配置（2026-12-09）──
    // 覆盖 clampCaptureTimeout 边界 + loadConfig 容错 + 旧配置升级兼容。
    {
        // 17a-17e: clampCaptureTimeout 边界
        check(clampCaptureTimeout(0) == 60, "case17a: 0 -> default 60");
        check(clampCaptureTimeout(-5) == 60, "case17b: negative -> default 60");
        check(clampCaptureTimeout(5) == 10, "case17c: below min -> clamped to 10");
        check(clampCaptureTimeout(60) == 60, "case17d: 60 -> as-is");
        check(clampCaptureTimeout(9999) == 300, "case17e: above max -> clamped to 300");
        check(clampCaptureTimeout(10) == 10, "case17f: min bound exact");
        check(clampCaptureTimeout(300) == 300, "case17g: max bound exact");

        // 17h: 默认值（新构造的 AppConfig）
        AppConfig dflt;
        check(dflt.external_http_interactive_capture == false,
              "case17h: interactive_capture defaults to false");
        check(dflt.external_http_capture_timeout_sec == 60,
              "case17i: capture_timeout defaults to 60");

        // 17j-17l: loadConfig 容错（手写非法值）
        writeIni(iniPath, "external.http.capture_timeout_sec=abc\n");
        AppConfig c1;
        bool ok1 = loadConfig(iniPath, c1);
        check(ok1 && c1.external_http_capture_timeout_sec == 60,
              "case17j: non-numeric timeout -> default 60");

        writeIni(iniPath, "external.http.capture_timeout_sec=99999\n");
        AppConfig c2;
        bool ok2 = loadConfig(iniPath, c2);
        check(ok2 && c2.external_http_capture_timeout_sec == 300,
              "case17k: oversized timeout -> clamped to 300");

        writeIni(iniPath, "external.http.capture_timeout_sec=3\n");
        AppConfig c3;
        bool ok3 = loadConfig(iniPath, c3);
        check(ok3 && c3.external_http_capture_timeout_sec == 10,
              "case17l: undersized timeout -> clamped to 10");

        // 17m: 开关解析（yes/1/true 三种写法）
        writeIni(iniPath, "external.http.interactive_capture=yes\n");
        AppConfig c4;
        bool ok4 = loadConfig(iniPath, c4);
        check(ok4 && c4.external_http_interactive_capture == true,
              "case17m: interactive_capture=yes -> true");

        writeIni(iniPath, "external.http.interactive_capture=0\n");
        AppConfig c5;
        bool ok5 = loadConfig(iniPath, c5);
        check(ok5 && c5.external_http_interactive_capture == false,
              "case17n: interactive_capture=0 -> false");

        // 17o: 旧配置升级（两个键都缺失）→ 保持默认
        writeIni(iniPath, "engine=Onnx\n");
        AppConfig c6;
        bool ok6 = loadConfig(iniPath, c6);
        check(ok6 && c6.external_http_interactive_capture == false
                   && c6.external_http_capture_timeout_sec == 60,
              "case17o: missing keys -> keep defaults (false/60)");

        // 17p: saveConfig round-trip（合法值稳定）
        AppConfig c7;
        c7.external_http_interactive_capture = true;
        c7.external_http_capture_timeout_sec = 120;
        bool ok7 = saveConfig(iniPath, c7);
        AppConfig c8;
        bool ok8 = loadConfig(iniPath, c8);
        check(ok7 && ok8 && c8.external_http_interactive_capture == true
                   && c8.external_http_capture_timeout_sec == 120,
              "case17p: round-trip stable (true/120)");

        // 17q: saveConfig 兜底（代码写入越界超时 → 落盘钳制）
        AppConfig bad;
        bad.external_http_capture_timeout_sec = 99999;
        bool ok9 = saveConfig(iniPath, bad);
        AppConfig c9;
        bool ok10 = loadConfig(iniPath, c9);
        check(ok9 && ok10 && c9.external_http_capture_timeout_sec == 300,
              "case17q: saved oversized timeout clamped on disk");
    }

    // ── case18: HTTP 服务控制台窗口隐藏开关（2026-12-09）──
    // 覆盖默认值 + loadConfig 布尔解析 + 旧配置升级兼容 + round-trip。
    {
        // 18a: 默认值（新构造的 AppConfig）
        AppConfig dflt;
        check(dflt.external_http_no_window == false,
              "case18a: no_window defaults to false");

        // 18b: 开关解析（yes/1/true 三种写法）
        writeIni(iniPath, "external.http.no_window=yes\n");
        AppConfig c1;
        bool ok1 = loadConfig(iniPath, c1);
        check(ok1 && c1.external_http_no_window == true,
              "case18b: no_window=yes -> true");

        writeIni(iniPath, "external.http.no_window=1\n");
        AppConfig c2;
        bool ok2 = loadConfig(iniPath, c2);
        check(ok2 && c2.external_http_no_window == true,
              "case18c: no_window=1 -> true");

        writeIni(iniPath, "external.http.no_window=0\n");
        AppConfig c3;
        bool ok3 = loadConfig(iniPath, c3);
        check(ok3 && c3.external_http_no_window == false,
              "case18d: no_window=0 -> false");

        // 18e: 旧配置升级（键缺失）→ 保持默认（显示窗口）
        writeIni(iniPath, "engine=Onnx\n");
        AppConfig c4;
        bool ok4 = loadConfig(iniPath, c4);
        check(ok4 && c4.external_http_no_window == false,
              "case18e: missing key -> keep default false");

        // 18f: saveConfig round-trip（true 稳定）
        AppConfig c5;
        c5.external_http_no_window = true;
        bool ok5 = saveConfig(iniPath, c5);
        AppConfig c6;
        bool ok6 = loadConfig(iniPath, c6);
        check(ok5 && ok6 && c6.external_http_no_window == true,
              "case18f: round-trip stable (true)");
    }

    std::remove(iniPath.c_str());
    std::printf("\n=== %d failure(s) ===\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}