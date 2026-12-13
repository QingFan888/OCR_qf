// ─────────────────────────────────────────────────────────────────────────────
// ui_state_defaults_test.cpp — AppState / RenderState 折叠默认值守护。
//
// 契约（2026-12-13 mockup P1 ③，commit C）：配置卡默认折叠（首屏留给结果卡，
// 卡头状态条常显）；性能指标详细折叠；预览 / AI 快捷配置 / 原文译文区默认展开；
// RenderState 快照字段默认值与 AppState 一致。
// ─────────────────────────────────────────────────────────────────────────────
#include "app/ui/ui_state.hpp"

#include <cstdio>

static int g_fail = 0;

static void check(bool cond, const char* what)
{
    if (cond) { std::printf("[PASS] %s\n", what); }
    else { std::printf("[FAIL] %s\n", what); ++g_fail; }
}

int main()
{
    app::AppState st;
    check(st.collapseConfigCard == true, "配置卡默认折叠（mockup P1 ③）");
    check(st.collapseMetrics == true, "性能指标详细默认折叠");
    check(st.collapsePreview == false, "预览区默认展开");
    check(st.collapseAiQuick == false, "AI 快捷配置默认展开");
    check(st.collapseOrig == false && st.collapseTrans == false, "原文/译文区默认展开");
    app::RenderState rs;
    check(rs.collapseConfigCard == true, "RenderState 配置卡默认一致");
    check(rs.collapseMetrics == true, "RenderState 指标默认一致");
    check(rs.collapseAiQuick == false, "RenderState AI 快捷配置默认一致");
    std::printf("\n==== %d failure(s) ====\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
