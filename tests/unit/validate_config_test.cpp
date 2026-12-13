// tests/unit/validate_config_test.cpp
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
#include <iterator>    // std::istreambuf_iterator：readAll 读回整个文件（case22）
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

// 读回整个文件内容（case22 需要断言「落盘文本里含/不含某个键」——
// 例如确认废弃的 ai.provider 不再被写出）。二进制模式读，避免 Windows
// 文本模式把 \n 转成 \r\n 干扰 find 匹配。
static std::string readAll(const std::string& path) {
    std::ifstream fin(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(fin)),
                        std::istreambuf_iterator<char>());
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

    // ── case18: HTTP 服务控制台窗口隐藏开关（2026-12-09，默认值 2026-12-10 起改为 true）──
    // 覆盖默认值 + loadConfig 布尔解析 + 旧配置升级兼容 + round-trip。
    {
        // 18a: 默认值（新构造的 AppConfig）——2026-12-10 起默认隐藏（true）
        AppConfig dflt;
        check(dflt.external_http_no_window == true,
              "case18a: no_window defaults to true (hidden)");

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

        // 18e: 旧配置升级（键缺失）→ 保持默认（隐藏窗口，2026-12-10 起）
        writeIni(iniPath, "engine=Onnx\n");
        AppConfig c4;
        bool ok4 = loadConfig(iniPath, c4);
        check(ok4 && c4.external_http_no_window == true,
              "case18e: missing key -> keep default true (hidden)");

        // 18f: saveConfig round-trip（false 稳定——显式写 0 表示显示窗口）
        AppConfig c5;
        c5.external_http_no_window = false;
        bool ok5 = saveConfig(iniPath, c5);
        AppConfig c6;
        bool ok6 = loadConfig(iniPath, c6);
        check(ok5 && ok6 && c6.external_http_no_window == false,
              "case18f: round-trip stable (false)");
    }

    // ── case19: HTTP 服务跟随 UI 同开同关开关（2026-12-10）──
    // 覆盖默认值 + loadConfig 布尔解析 + 旧配置升级兼容 + round-trip。
    // follow_ui 默认 false（不跟随），与 no_window 的「默认开」语义相反。
    {
        // 19a: 默认值（新构造的 AppConfig）
        AppConfig dflt;
        check(dflt.external_http_follow_ui == false,
              "case19a: follow_ui defaults to false");

        // 19b: 开关解析（yes/1/true 三种写法）
        writeIni(iniPath, "external.http.follow_ui=yes\n");
        AppConfig c1;
        bool ok1 = loadConfig(iniPath, c1);
        check(ok1 && c1.external_http_follow_ui == true,
              "case19b: follow_ui=yes -> true");

        writeIni(iniPath, "external.http.follow_ui=1\n");
        AppConfig c2;
        bool ok2 = loadConfig(iniPath, c2);
        check(ok2 && c2.external_http_follow_ui == true,
              "case19c: follow_ui=1 -> true");

        writeIni(iniPath, "external.http.follow_ui=0\n");
        AppConfig c3;
        bool ok3 = loadConfig(iniPath, c3);
        check(ok3 && c3.external_http_follow_ui == false,
              "case19d: follow_ui=0 -> false");

        // 19e: 旧配置升级（键缺失）→ 保持默认（不跟随）
        writeIni(iniPath, "engine=Onnx\n");
        AppConfig c4;
        bool ok4 = loadConfig(iniPath, c4);
        check(ok4 && c4.external_http_follow_ui == false,
              "case19e: missing key -> keep default false");

        // 19f: saveConfig round-trip（true 稳定）
        AppConfig c5;
        c5.external_http_follow_ui = true;
        bool ok5 = saveConfig(iniPath, c5);
        AppConfig c6;
        bool ok6 = loadConfig(iniPath, c6);
        check(ok5 && ok6 && c6.external_http_follow_ui == true,
              "case19f: round-trip stable (true)");
    }

    // ── case20: 早期读取函数 readIniBoolEarlyDefault / readIniStringEarly（2026-12-10）──
    // 这两个函数供 onStart/onShutdown 在配置加载前读键；重点验证「键缺失时的
    // 默认值语义」与 readIniBoolEarly（缺失→true）相反。
    {
        // 20a: readIniBoolEarlyDefault 键缺失 → 返回调用方默认值（非一律 true）
        writeIni(iniPath, "engine=Onnx\n");
        check(ocr_qf::readIniBoolEarlyDefault(iniPath, "external.http.follow_ui", false) == false,
              "case20a: readIniBoolEarlyDefault missing key -> defaultVal(false)");
        check(ocr_qf::readIniBoolEarlyDefault(iniPath, "external.http.follow_ui", true) == true,
              "case20b: readIniBoolEarlyDefault missing key -> defaultVal(true)");

        // 20c: 键存在时按值解析（与 readIniBoolEarly 同规则）
        writeIni(iniPath, "external.http.follow_ui=1\n");
        check(ocr_qf::readIniBoolEarlyDefault(iniPath, "external.http.follow_ui", false) == true,
              "case20c: readIniBoolEarlyDefault key=1 -> true");
        writeIni(iniPath, "external.http.follow_ui=0\n");
        check(ocr_qf::readIniBoolEarlyDefault(iniPath, "external.http.follow_ui", true) == false,
              "case20d: readIniBoolEarlyDefault key=0 -> false");

        // 20e: readIniStringEarly 键缺失 → 返回 fallback
        writeIni(iniPath, "engine=Onnx\n");
        check(ocr_qf::readIniStringEarly(iniPath, "external.http.port", "8080") == "8080",
              "case20e: readIniStringEarly missing key -> fallback");

        // 20f: 键存在 → 返回 trim 后的值
        writeIni(iniPath, "external.http.port= 9090 \n");
        check(ocr_qf::readIniStringEarly(iniPath, "external.http.port", "8080") == "9090",
              "case20f: readIniStringEarly key present -> trimmed value");
    }

    // ── case21: 默认值调整（2026-12-10）+ resolveIntraThreads ──
    // 用户要求的默认值变更：自动复制开、翻译关、分块检测开、二次识别开、
    // 增强预处理开、扩展图优化开；线程数保持 0（自动）但新增归一函数。
    {
        // 21a: defaultConfig() 的新默认值
        AppConfig d = defaultConfig();
        check(d.auto_copy == true, "case21a: auto_copy defaults true");
        check(d.enable_translate == false, "case21b: enable_translate defaults false");
        check(d.det_tile_size == 384, "case21c: det_tile_size defaults 384");
        check(d.rec_refine == true, "case21d: rec_refine defaults true");
        check(d.rec_enhance == true, "case21e: rec_enhance defaults true");
        check(d.rec_graph_opt == 1, "case21f: rec_graph_opt defaults 1 (extended)");
        check(d.rec_intra_threads == 0, "case21g: rec_intra_threads stays 0 (auto)");
        check(d.rec_refine_threshold == 0.75, "case21h: refine threshold unchanged 0.75");
        // 2026-12-10：arena 上限默认从 0 改为 2048（limit=0 的旧行为会让
        // 大截图把私有字节撑到数 GB 且不回落；2048 下引擎常驻仅 ~35MB）。
        check(d.rec_arena_limit_mb == 2048, "case21r: arena limit defaults 2048");

        // 21i: loadConfig 旧配置（无这些键）→ 保持新默认（不被旧文件覆盖）
        writeIni(iniPath, "engine=Onnx\n");
        AppConfig c1;
        bool ok1 = loadConfig(iniPath, c1);
        check(ok1 && c1.auto_copy == true && c1.enable_translate == false &&
              c1.det_tile_size == 384 && c1.rec_refine == true &&
              c1.rec_enhance == true && c1.rec_graph_opt == 1 &&
              c1.rec_arena_limit_mb == 2048,
              "case21i: missing keys -> keep new defaults");

        // 21j: 显式写旧值 → 按文件值解析（用户选择优先于默认）
        // arena 显式 0 也按文件值（用户主动关闭上界），不被默认 2048 覆盖
        writeIni(iniPath,
            "ui.auto_copy=0\n"
            "translate.enabled=1\n"
            "det.tile_size=0\n"
            "rec.refine=0\n"
            "rec.enhance=0\n"
            "rec.graph_opt=0\n"
            "rec.arena_limit_mb=0\n"
        );
        AppConfig c2;
        bool ok2 = loadConfig(iniPath, c2);
        check(ok2 && c2.auto_copy == false && c2.enable_translate == true &&
              c2.det_tile_size == 0 && c2.rec_refine == false &&
              c2.rec_enhance == false && c2.rec_graph_opt == 0 &&
              c2.rec_arena_limit_mb == 0,
              "case21j: explicit old values win over defaults");

        // 21k: saveConfig round-trip（新默认值落盘后稳定）
        AppConfig c3 = defaultConfig();
        bool ok3 = saveConfig(iniPath, c3);
        AppConfig c4;
        bool ok4 = loadConfig(iniPath, c4);
        check(ok3 && ok4 && c4.auto_copy == true && c4.enable_translate == false &&
              c4.det_tile_size == 384 && c4.rec_refine == true &&
              c4.rec_enhance == true && c4.rec_graph_opt == 1 &&
              c4.rec_arena_limit_mb == 2048,
              "case21k: new defaults round-trip stable");

        // 21l: resolveIntraThreads——正数原样返回（尊重用户显式配置）
        check(resolveIntraThreads(4) == 4, "case21l: explicit 4 unchanged");
        check(resolveIntraThreads(16) == 16, "case21m: explicit 16 unchanged");
        check(resolveIntraThreads(kClampThreadsMax) == kClampThreadsMax,
              "case21n: explicit max unchanged");

        // 21o: resolveIntraThreads——0（自动）归一到 ≤ cap，且 ≥1
        const int autoN = resolveIntraThreads(0);
        check(autoN >= 1 && autoN <= kAutoIntraThreadsCap,
              "case21o: auto resolves within [1, cap]");
        // 21p: 归一幂等（再归一一次结果不变）
        check(resolveIntraThreads(autoN) == autoN,
              "case21p: resolveIntraThreads idempotent");
        // 21q: 负值（非法）按自动处理（clampIntraThreads 已把负值归 0）
        check(resolveIntraThreads(-1) == autoN,
              "case21q: negative treated as auto");
    }

    // ── case22: ai.provider 废弃 + translate.online_api_model 新增（2026-12-10）──
    // ai.provider 是死配置（5 家服务商全走 OpenAI 兼容接口，无消费点），枚举与
    // 解析分支已删除；翻译 OnlineApi 后端此前借用 ai_model，现独立成键。
    {
        // 22a: defaultConfig() 的 online_api_model 默认为空
        AppConfig d = defaultConfig();
        check(d.online_api_model.empty(),
              "case22a: online_api_model defaults empty");

        // 22b: 旧配置残留 ai.provider=xxx → 静默忽略，整份配置仍加载成功
        writeIni(iniPath,
            "engine=Onnx\n"
            "ai.provider=Doubao\n"
            "ui.auto_copy=1\n"
        );
        AppConfig c;
        bool ok = loadConfig(iniPath, c);
        check(ok, "case22b: deprecated ai.provider does not fail loadConfig");
        check(c.engine == EngineType::Onnx && c.auto_copy == true,
              "case22c: other keys still parsed after deprecated key");

        // 22d: 五个历史值全部被忽略（不报错），且不影响其余键
        const char* providers[] = {"OpenAiCompatible", "Doubao", "Kimi", "Zhipu", "Ollama"};
        bool allOk = true;
        for (const char* p : providers) {
            writeIni(iniPath, std::string("ai.provider=") + p + "\ntranslate.backend=MyMemory\n");
            AppConfig t;
            if (!loadConfig(iniPath, t) || t.translate_backend != TranslateBackend::MyMemory) {
                allOk = false;
                break;
            }
        }
        check(allOk, "case22d: all 5 legacy provider values ignored silently");

        // 22e: translate.online_api_model 正常解析（含 trim）
        writeIni(iniPath, "translate.online_api_model=  gpt-4o-mini  \n");
        AppConfig m;
        bool okm = loadConfig(iniPath, m);
        check(okm && m.online_api_model == "gpt-4o-mini",
              "case22e: online_api_model parsed and trimmed");

        // 22f: 旧配置无此键 → 保持空串（翻译层据此回落借 ai_model 的旧行为）
        writeIni(iniPath, "translate.online_api_url=https://x/v1/chat/completions\n");
        AppConfig n;
        bool okn = loadConfig(iniPath, n);
        check(okn && n.online_api_model.empty(),
              "case22f: missing online_api_model -> empty (fallback to ai_model)");

        // 22g: saveConfig 落盘 online_api_model 且**不再**落盘 ai.provider
        writeIni(iniPath, "engine=Onnx\n");
        AppConfig s = defaultConfig();
        s.online_api_model = "qwen-plus";
        s.ai_model = "qwen2.5-vl";
        check(saveConfig(iniPath, s), "case22g: saveConfig succeeds");
        std::string txt = readAll(iniPath);
        check(txt.find("translate.online_api_model=qwen-plus") != std::string::npos,
              "case22h: online_api_model written to disk");
        check(txt.find("ai.provider") == std::string::npos,
              "case22i: deprecated ai.provider no longer written");
        check(txt.find("ai.model=qwen2.5-vl") != std::string::npos,
              "case22j: ai.model still written (unrelated key intact)");

        // 22k: round-trip——落盘后重新加载，online_api_model 一致
        AppConfig r;
        bool okr = loadConfig(iniPath, r);
        check(okr && r.online_api_model == "qwen-plus" && r.ai_model == "qwen2.5-vl",
              "case22k: online_api_model round-trip stable");

        // 22l: 空串也照写照读（回落语义可持久化，不会每次启动都变）
        AppConfig e = defaultConfig();
        e.online_api_model = "";
        check(saveConfig(iniPath, e), "case22l: saveConfig with empty model succeeds");
        AppConfig e2;
        bool oke = loadConfig(iniPath, e2);
        check(oke && e2.online_api_model.empty(),
              "case22m: empty online_api_model round-trip stable");
    }

    // ── case23: 低置信块 AI 复核三键（2026-12-10 新增，默认关）──
    // ai.refine_enabled / ai.refine_threshold / ai.refine_max_blocks：
    // onnx 识别 + refine 后仍低的块交 AI 视觉模型重读。默认关闭——
    // 网络往返秒级且可能被幻觉改错，必须用户显式开启。
    {
        // 23a: 默认值——开关关、阈值 0.9、上限 5
        // （2026-12-10 实测后从 0.5 调到 0.9：onnx 对糊图「自信地错」，
        //  字符级错误的块置信度仍 >0.88，0.5 阈值零触发。）
        AppConfig d = defaultConfig();
        check(d.ai_refine_enabled == false, "case23a: ai_refine_enabled defaults false");
        check(d.ai_refine_threshold == 0.9, "case23b: ai_refine_threshold defaults 0.9");
        check(d.ai_refine_max_blocks == 5, "case23c: ai_refine_max_blocks defaults 5");

        // 23d: 旧配置无这三键 → 保持默认（升级不炸）
        writeIni(iniPath, "engine=Onnx\nui.auto_copy=1\n");
        AppConfig c;
        bool ok = loadConfig(iniPath, c);
        check(ok && c.ai_refine_enabled == false && c.ai_refine_threshold == 0.9
              && c.ai_refine_max_blocks == 5,
              "case23d: missing ai.refine keys -> keep defaults");

        // 23e: 正常解析——开关开 + 阈值 + 上限
        writeIni(iniPath,
            "ai.refine_enabled=1\n"
            "ai.refine_threshold=0.6\n"
            "ai.refine_max_blocks=8\n"
        );
        AppConfig m;
        bool okm = loadConfig(iniPath, m);
        check(okm && m.ai_refine_enabled == true && m.ai_refine_threshold == 0.6
              && m.ai_refine_max_blocks == 8,
              "case23e: ai.refine keys parsed correctly");

        // 23f: 阈值越界钳制（1.5 → 0.99；-1 → 0.1，复用 refine 阈值钳制）
        writeIni(iniPath, "ai.refine_threshold=1.5\n");
        AppConfig t1;
        loadConfig(iniPath, t1);
        check(t1.ai_refine_threshold == 0.99, "case23f: threshold 1.5 clamped to 0.99");
        writeIni(iniPath, "ai.refine_threshold=-1\n");
        AppConfig t2;
        loadConfig(iniPath, t2);
        check(t2.ai_refine_threshold == 0.1, "case23g: threshold -1 clamped to 0.1");

        // 23h: 阈值非法文本 → 回落默认 0.9
        writeIni(iniPath, "ai.refine_threshold=abc\n");
        AppConfig t3;
        loadConfig(iniPath, t3);
        check(t3.ai_refine_threshold == 0.9, "case23h: invalid threshold -> default 0.9");

        // 23i: 块数上限钳制（100 → 20；0 → 默认 5；负 → 默认 5）
        writeIni(iniPath, "ai.refine_max_blocks=100\n");
        AppConfig b1;
        loadConfig(iniPath, b1);
        check(b1.ai_refine_max_blocks == 20, "case23i: max_blocks 100 clamped to 20");
        writeIni(iniPath, "ai.refine_max_blocks=0\n");
        AppConfig b2;
        loadConfig(iniPath, b2);
        check(b2.ai_refine_max_blocks == 5, "case23j: max_blocks 0 -> default 5");
        writeIni(iniPath, "ai.refine_max_blocks=-3\n");
        AppConfig b3;
        loadConfig(iniPath, b3);
        check(b3.ai_refine_max_blocks == 5, "case23k: max_blocks -3 -> default 5");

        // 23l: 块数非法文本 → 回落默认 5
        writeIni(iniPath, "ai.refine_max_blocks=xyz\n");
        AppConfig b4;
        loadConfig(iniPath, b4);
        check(b4.ai_refine_max_blocks == 5, "case23l: invalid max_blocks -> default 5");

        // 23m: clampAiRefineMaxBlocks 纯函数直测（GUI onChange 复用同一实现）
        check(clampAiRefineMaxBlocks(1) == 1, "case23m: clamp 1 unchanged");
        check(clampAiRefineMaxBlocks(20) == 20, "case23n: clamp 20 unchanged");
        check(clampAiRefineMaxBlocks(50) == 20, "case23o: clamp 50 -> 20");

        // 23p: saveConfig 落盘三键 + round-trip
        writeIni(iniPath, "engine=Onnx\n");
        AppConfig s = defaultConfig();
        s.ai_refine_enabled = true;
        s.ai_refine_threshold = 0.65;
        s.ai_refine_max_blocks = 7;
        check(saveConfig(iniPath, s), "case23p: saveConfig succeeds");
        std::string txt = readAll(iniPath);
        check(txt.find("ai.refine_enabled=1") != std::string::npos,
              "case23q: ai.refine_enabled written to disk");
        check(txt.find("ai.refine_threshold=0.65") != std::string::npos,
              "case23r: ai.refine_threshold written to disk");
        check(txt.find("ai.refine_max_blocks=7") != std::string::npos,
              "case23s: ai.refine_max_blocks written to disk");
        AppConfig r;
        bool okr = loadConfig(iniPath, r);
        check(okr && r.ai_refine_enabled == true && r.ai_refine_threshold == 0.65
              && r.ai_refine_max_blocks == 7,
              "case23t: ai.refine keys round-trip stable");

        // 23u: 开关关也落盘（0），round-trip 一致
        AppConfig off = defaultConfig();
        off.ai_refine_enabled = false;
        check(saveConfig(iniPath, off), "case23u: saveConfig with switch off succeeds");
        AppConfig off2;
        bool oko = loadConfig(iniPath, off2);
        check(oko && off2.ai_refine_enabled == false,
              "case23v: switch-off round-trip stable");
    }

    std::remove(iniPath.c_str());
    std::printf("\n=== %d failure(s) ===\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}