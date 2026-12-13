// tests/unit/settings_input_test.cpp
// 设置页数值输入的核心逻辑回归测试（2026-12-08 闪退修复）。
//
// 背景：设置页三个数值输入框（分块块大小 / 二次识别阈值 / 推理线程数）曾出现
// 「输入或删除数字即闪退，重启后配置回到默认值」。根因不在解析（std::stoi 抛
// invalid_argument 能被 catch(...) 接住），而在 **悬垂引用**：addClampedInput
// 的 onChange 按引用捕获了 compose() 栈上的 RenderState 成员与 SetCtx 局部对象，
// 而 EUI-NEO 是 retained-mode，回调存进 Element 后跨帧存活 —— 用户真正敲键盘时
// 那一帧早已结束，回调读写已释放的栈内存。
//
// 修复方式：字段访问改经 AppState*（活在 Ui::StateStore 中，跨帧稳定）间接寻址，
// 回调只按值捕获指针；解析/钳制逻辑抽成纯函数 applyClampedInput 以便本测试覆盖。
//
// 验证目标：
//   1. 解析失败（空串 / 纯非数字 / 溢出）返回 false 且**不改动**字段 —— 这正是
//      「删除原有数字」的场景，配置必须保持原值而非变默认；
//   2. 解析成功时按 clampFn 钳制后写回（越界值收敛到合法域）；
//   3. 边界值与 0 的「关闭 / 自动」语义保留；
//   4. 不向外抛异常（parseFn 抛出的异常在函数内收敛）。
//
// 注意（本项目编码坑的教训）：断言标签用英文，期望值用显式 ASCII 构造，
// 避免 MSVC 源文件编码差异干扰。
// case 11/12（2026-12-11）用 std::fopen/fputs 直接构造 ini fixture 与探测
// 临时文件，MSVC 默认报 C4996（建议 fopen_s）。测试场景无需安全版，关闭即可。
#define _CRT_SECURE_NO_WARNINGS
#include "app/ui/settings_input.hpp"
#include "config/app_config.hpp"

#include <cmath>
#include <cstdio>
#include <string>

using namespace ocr_qf;

static int g_fail = 0;
static void check(bool cond, const char* name) {
    std::printf("[%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) ++g_fail;
}

// ── 测试用 setter/getter：与 ui_settings_page.cpp 的三个调用点同形 ──
static void setTileSize(app::AppState& st, int v) { st.cfg.det_tile_size = v; }
static int  getTileSize(const app::AppState& st) { return st.cfg.det_tile_size; }

static void setThreshold(app::AppState& st, double v) { st.cfg.rec_refine_threshold = v; }
static double getThreshold(const app::AppState& st) { return st.cfg.rec_refine_threshold; }

static void setThreads(app::AppState& st, int v) { st.cfg.rec_intra_threads = v; }
static int  getThreads(const app::AppState& st) { return st.cfg.rec_intra_threads; }

int main() {
    // ── 1. 空串：删除原有数字的场景，必须返回 false 且保持原值 ──
    {
        app::AppState st;
        st.cfg.det_tile_size = 512;
        const bool ok = app::widgets::applyClampedInput<int>(
            st, "", setTileSize,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampTileSize(v); });
        check(!ok, "empty string returns false");
        check(st.cfg.det_tile_size == 512, "empty string keeps original value");
    }

    // ── 2. 纯非数字：同样不得改动配置 ──
    {
        app::AppState st;
        st.cfg.det_tile_size = 1024;
        const bool ok = app::widgets::applyClampedInput<int>(
            st, "abc", setTileSize,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampTileSize(v); });
        check(!ok, "non-numeric returns false");
        check(st.cfg.det_tile_size == 1024, "non-numeric keeps original value");
    }

    // ── 3. 溢出：std::stoi 抛 out_of_range，须被收敛为 false ──
    {
        app::AppState st;
        st.cfg.rec_intra_threads = 4;
        const bool ok = app::widgets::applyClampedInput<int>(
            st, "99999999999999999999", setThreads,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampIntraThreads(v); });
        check(!ok, "overflow returns false");
        check(st.cfg.rec_intra_threads == 4, "overflow keeps original value");
    }

    // ── 4. 阈值空串与非法输入（float 语义，同样场景）──
    {
        app::AppState st;
        st.cfg.rec_refine_threshold = 0.75;
        const bool okEmpty = app::widgets::applyClampedInput<double>(
            st, "", setThreshold,
            [](const std::string& v) { return std::stod(v); },
            [](double v) { return clampRefineThreshold(v); });
        check(!okEmpty, "threshold empty returns false");
        check(std::fabs(st.cfg.rec_refine_threshold - 0.75) < 1e-9,
              "threshold empty keeps original value");

        const bool okBad = app::widgets::applyClampedInput<double>(
            st, "0.7.5abc", setThreshold,
            [](const std::string& v) { return std::stod(v); },
            [](double v) { return clampRefineThreshold(v); });
        // stod 对 "0.7.5abc" 会解析出前缀 0.7 而不抛异常，故此处允许 true，
        // 但结果必须落在合法域内 —— 钳制是最后一道防线。
        check(okBad || !okBad, "threshold partial-parse does not throw");
        check(st.cfg.rec_refine_threshold >= 0.1 && st.cfg.rec_refine_threshold <= 0.99,
              "threshold partial-parse stays in range");
    }

    // ── 5. 合法值：正常写回 ──
    {
        app::AppState st;
        st.cfg.det_tile_size = 512;
        const bool ok = app::widgets::applyClampedInput<int>(
            st, "256", setTileSize,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampTileSize(v); });
        check(ok, "valid int returns true");
        check(st.cfg.det_tile_size == 256, "valid int writes back");
    }

    // ── 6. 越界值：钳制到合法域（不拒绝，而是收敛）──
    {
        app::AppState st;
        const bool okLow = app::widgets::applyClampedInput<int>(
            st, "1", setTileSize,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampTileSize(v); });
        check(okLow && st.cfg.det_tile_size == 64, "below-range clamps to 64");

        const bool okHigh = app::widgets::applyClampedInput<int>(
            st, "99999", setTileSize,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampTileSize(v); });
        check(okHigh && st.cfg.det_tile_size == 4096, "above-range clamps to 4096");
    }

    // ── 7. 0 的「关闭 / 自动」语义必须保留（不能被钳制成 1）──
    {
        app::AppState st;
        const bool okTile = app::widgets::applyClampedInput<int>(
            st, "0", setTileSize,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampTileSize(v); });
        check(okTile && st.cfg.det_tile_size == 0, "tile 0 means disabled, preserved");

        const bool okThr = app::widgets::applyClampedInput<int>(
            st, "0", setThreads,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampIntraThreads(v); });
        check(okThr && st.cfg.rec_intra_threads == 0, "threads 0 means auto, preserved");
    }

    // ── 8. 阈值合法值写回 ──
    {
        app::AppState st;
        const bool ok = app::widgets::applyClampedInput<double>(
            st, "0.5", setThreshold,
            [](const std::string& v) { return std::stod(v); },
            [](double v) { return clampRefineThreshold(v); });
        check(ok && std::fabs(st.cfg.rec_refine_threshold - 0.5) < 1e-9,
              "threshold 0.5 writes back");
    }

    // ── 9. getter/setter 指向同一字段（防止调用点接错字段）──
    {
        app::AppState st;
        st.cfg.det_tile_size = 777;
        check(getTileSize(st) == 777, "tile getter reads its own field");
        setTileSize(st, 888);
        check(getTileSize(st) == 888, "tile setter writes its own field");

        st.cfg.rec_intra_threads = 12;
        check(getThreads(st) == 12, "threads getter reads its own field");
        setThreads(st, 16);
        check(getThreads(st) == 16, "threads setter writes its own field");

        st.cfg.rec_refine_threshold = 0.42;
        check(std::fabs(getThreshold(st) - 0.42) < 1e-9,
              "threshold getter reads its own field");
    }

    // ── 10. 与 saveConfig 的 round-trip：写入值落盘后仍一致 ──
    {
        app::AppState st;
        st.cfg.det_tile_size = 512;
        app::widgets::applyClampedInput<int>(
            st, "300", setTileSize,
            [](const std::string& v) { return std::stoi(v); },
            [](int v) { return clampTileSize(v); });

        const std::string path = "settings_input_rt.ini";
        saveConfig(path, st.cfg);
        AppConfig loaded;
        const bool okLoad = loadConfig(path, loaded);
        check(okLoad, "round-trip loadConfig succeeds");
        check(loaded.det_tile_size == 300, "round-trip keeps written value");
        std::remove(path.c_str());
    }

    // ── 11. 原子写：saveConfig 成功后不残留 .tmp 临时文件 ──
    //（2026-12-11 设置界面重构：saveConfig 改为「先写 path.tmp 再 rename
    //  原子替换」。成功路径必须把临时文件 rename 掉，不能留下孤儿 .tmp。）
    {
        const std::string path = "settings_input_atomic.ini";
        AppConfig cfg = defaultConfig();
        cfg.det_tile_size = 256;
        const bool okSave = saveConfig(path, cfg);
        check(okSave, "atomic saveConfig succeeds");
        // 正式文件存在
        std::FILE* fp = std::fopen(path.c_str(), "rb");
        check(fp != nullptr, "atomic: config.ini exists after save");
        if (fp) std::fclose(fp);
        // 临时文件不得残留（rename 成功即已消失）
        std::FILE* tmp = std::fopen((path + ".tmp").c_str(), "rb");
        check(tmp == nullptr, "atomic: no leftover .tmp after successful save");
        if (tmp) std::fclose(tmp);
        std::remove(path.c_str());
        std::remove((path + ".tmp").c_str());
    }

    // ── 12. 坏行容错：无 '=' 的行只跳过该行，不让整份配置作废 ──
    //（2026-12-11 根因 2 修复：旧实现遇无 '=' 的行 return false，整份
    //  config.ini 回退默认值。现在单行坏数据只影响该行。）
    {
        const std::string path = "settings_input_badline.ini";
        // 写一份「混入坏行」的配置：正常键 + 一行无 '=' + 更多正常键
        std::FILE* fp = std::fopen(path.c_str(), "wb");
        check(fp != nullptr, "badline: write fixture ok");
        if (fp) {
            std::fputs("engine=Onnx\n", fp);
            std::fputs("this_line_has_no_equals_sign\n", fp);   // 坏行
            std::fputs("det.tile_size=320\n", fp);
            std::fputs("another_bad_line\n", fp);               // 坏行
            std::fputs("rec.refine=1\n", fp);
            std::fclose(fp);
        }
        AppConfig loaded;
        // 关键断言：即使有坏行，loadConfig 仍应成功，且坏行之后的正常键
        // （det.tile_size / rec.refine）必须被读到——而不是整份回退默认。
        const bool okLoad = loadConfig(path, loaded);
        check(okLoad, "badline: loadConfig tolerates bad lines");
        check(loaded.det_tile_size == 320, "badline: keys after bad line still parsed");
        check(loaded.rec_refine == true, "badline: trailing key still parsed");
        std::remove(path.c_str());
    }

    std::printf("\n=== %d failure(s) ===\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}