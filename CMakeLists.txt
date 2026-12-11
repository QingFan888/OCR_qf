cmake_minimum_required(VERSION 3.14)
project(OCR_qf LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 默认 Release（P2-2）：未显式指定 -DCMAKE_BUILD_TYPE 时采用 Release，
# 避免 Ninja 单配置生成器下默认空配置导致无优化 + 无 NDEBUG。
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ── 编译警告等级（P2-1）──
# /W4 对全项目开启高警告等级；第三方头（ONNX Runtime / OpenCV / pyclipper）
# 经 /external:I 标记为外部代码，其内部警告被抑制，只暴露自有代码的问题。
# 注：/external:I 需 MSVC 19.29+（VS2019 16.10+），本项目用 VS Insiders 2026。
if(MSVC)
    add_compile_options(/W4 /utf-8)
    add_compile_options(
        "/external:I${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include"
    )
endif()

# 统一使用动态 CRT（/MD），与 EUI-NEO 预编译静态库（MD_DynamicRelease）对齐，
# 避免 LNK2038 RuntimeLibrary 不匹配（MT vs MD）导致 GUI 链接失败。
# 注：CMake 4.4 Ninja 生成器未将 CMAKE_MSVC_RUNTIME_LIBRARY 注入 MSVC 编译标志，
# 故改为对 GUI 目标显式加 /MD（仅链接 EUI-NEO 的目标需要，非 GUI 目标保持默认）。

# ── 引擎注册表说明（2026-12-09 架构重构）──
# 所有 OCR 引擎实现集中登记于 OCRQF_ENGINE_SOURCES（定义在 OCRQF_ONNX_SOURCES
# 之后），各可执行目标（GUI/CLI/HTTP/DLL/bench/测试）统一引用，不再各自罗列。
# 接入新引擎只需两步：
#   1. 在 engines/<name>/ 实现 IOcrEngine（见 core/ocr_engine.hpp 的注册说明）；
#   2. 把源文件加进 OCRQF_ENGINE_SOURCES，并在 config/app_config.{hpp,cpp}
#      增加 EngineType 枚举值与名字映射、在 core/ocr_engine.cpp 注册表加一行工厂。
# 历史：tiny（Python 子进程）/ paddle（外部 exe）两条路线已于 2026-12-09 移除，
# 其子进程管道基础设施（core/pipe_reader）一并下线；pipe_utils 仍被 ai/翻译引擎
# 使用（base64/宽字符转换），保留。

# ── 是否构建 GUI 目标（2026-12-08）──
# GUI 目标 OCR_qf 是全项目唯一依赖 EUI-NEO 的目标（eui_neo_configure_app）；
# 其余目标（cli / http / dll / bench / 13 个测试）均不链接 EUI-NEO。
# 但 find_package 在 configure 阶段即生效，SDK 缺失时整个工程无法配置。
# 故把 GUI 构建做成开关：默认 ON 保持本机构建行为不变；
# 无 SDK 的环境（如 CI runner）传 -DOCRQF_BUILD_GUI=OFF 即可只构建纯逻辑部分。
# 注：OFF 时 GUI 不参与 CI 回归，改动 app/main.cpp 引入的编译错误需靠本地构建发现。
option(OCRQF_BUILD_GUI "构建 GUI 目标 OCR_qf（需要 EUI-NEO SDK）" ON)

set(OCRQF_GUI_ENABLED OFF)
if(OCRQF_BUILD_GUI)
    # EUI-NEO SDK 路径（可通过 -DEUI_NEO_DIR 覆盖）
    if(NOT DEFINED EUI_NEO_DIR)
        set(EUI_NEO_DIR "E:/Functional/IntelliJ IDEA 2024.3.6/project/EUI-NEO-v0.6.7-windows-x64-sdk")
    endif()
    # REQUIRED：开了 GUI 却找不到 SDK 属于配置错误，必须显式失败而非静默跳过，
    # 否则会得到一个「没有 GUI 的可执行文件」这种更难排查的结果。
    find_package(EuiNeo CONFIG REQUIRED PATHS "${EUI_NEO_DIR}" NO_DEFAULT_PATH)
    set(OCRQF_GUI_ENABLED ON)
else()
    message(STATUS "OCR_qf: GUI 构建已关闭（OCRQF_BUILD_GUI=OFF），跳过 EUI-NEO 依赖")
endif()

# OnnxEngine（原生 C++ ORT）：OpenCV world 导入库（静态链接，运行期依赖 opencv_world455.dll）
set(OCRQF_OPENCV_LIB "${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/runtime/opencv_world455.lib")
# OnnxEngine 源码（ORT C API 动态加载 + pyclipper + 分块滑窗几何辅助）
set(OCRQF_ONNX_SOURCES
    engines/onnx/ort_engine.cpp
    engines/onnx/ort_lifecycle.cpp
    engines/onnx/ort_pipeline.cpp
    engines/onnx/ort_refine.cpp
    engines/onnx/det_tile.cpp
    engines/onnx/char_dict.cpp
    engines/onnx/deps/src/pyclipper/clipper.cpp
)
# P2-1：clipper.cpp（第三方）含非 UTF-8 注释字符，/W4 下触发大量 C4828；
# 另有 C4456（局部变量隐藏外层声明）。该文件为上游源码不宜改动，
# 对其单独禁用这两项警告（其余警告等级不变）。
# /external:I 只对被 include 的头生效，源文件不适用。
if(MSVC)
    set_source_files_properties(engines/onnx/deps/src/pyclipper/clipper.cpp
        PROPERTIES COMPILE_OPTIONS "/wd4828;/wd4456")
endif()

# ── 引擎注册表（必须在 OCRQF_ONNX_SOURCES 之后定义）──
set(OCRQF_ENGINE_SOURCES
    engines/ai/ai_engine.cpp
    ${OCRQF_ONNX_SOURCES}
)

# ── 无头抓屏静态库（2026-12-09，docs/decisions-capture-capability.md 第一步）──
# 从 app/screen_capture.cpp 提取的无交互抓屏能力（整屏 / 指定窗口 / 指定矩形），
# 供 CLI / HTTP / DLL 三个非 GUI 入口共用。零 EUI-NEO 依赖，只链 user32 + gdi32。
#
# 为什么用静态库而不是把 .cpp 塞进各目标的源列表：
# OCRQF_ENGINE_SOURCES 变量已被 4 个目标重复引用，再加一个同样的变量会让
# CMakeLists 更臃肿；静态库让「链接 user32 gdi32」只写一次，且
# target_link_libraries(... PUBLIC) 自动把链接依赖传播给使用方。
add_library(ocr_qf_screen_grab STATIC
    core/screen_grab/screen_grab.cpp
)
target_include_directories(ocr_qf_screen_grab PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(ocr_qf_screen_grab PRIVATE /utf-8)
target_compile_definitions(ocr_qf_screen_grab PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_screen_grab PUBLIC user32 gdi32)

# ── 运行时 DLL 自动部署（2026-12-09，修 CI 红叉）──
# enhance_crop_test / session_json_test 静态链接 opencv_world455.lib，进程启动
# 时即需 opencv_world455.dll；CI（GitHub runner）上该 dll 不入库（.gitignore
# 忽略 engines/onnx/runtime/*.dll），ctest 一跑就 0xc0000135（DLL 缺失）。
# 修复：configure 阶段探测 engines/onnx/runtime/ 下的运行时 dll，存在则记录
# 到 OCRQF_RUNTIME_DLLS，由各目标 POST_BUILD 拷到产物目录（见文件后部
# 「运行时 DLL 部署」段）；不存在（如 CI）则为空，同时这两个测试不注册进
# ctest（见「依赖 OpenCV 运行库的测试」段），本地/CI 行为一致，零破坏。
set(OCRQF_RUNTIME_DLL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/runtime")
set(OCRQF_RUNTIME_DLLS "")
foreach(_dll opencv_world455.dll onnxruntime.dll onnxruntime_providers_shared.dll)
    if(EXISTS "${OCRQF_RUNTIME_DLL_DIR}/${_dll}")
        list(APPEND OCRQF_RUNTIME_DLLS "${OCRQF_RUNTIME_DLL_DIR}/${_dll}")
    endif()
endforeach()
if(OCRQF_RUNTIME_DLLS)
    message(STATUS "OCR_qf: 检测到运行时 dll，将自动部署到产物目录")
else()
    message(STATUS "OCR_qf: 未检测到运行时 dll（engines/onnx/runtime/），跳过部署；"
                   "依赖 OpenCV 的测试（session_json / enhance_crop）不注册进 ctest")
endif()

if(OCRQF_GUI_ENABLED)

add_executable(OCR_qf
    app/launcher.cpp      # 统一入口：--cli / --http 转发，默认 GUI
    app/main.cpp
    app/screen_capture.cpp
    app/tray.cpp          # 自写 Win32 系统托盘（符号遮蔽 eui_neo.lib 内置托盘，中文菜单）
    app/instance_control.cpp  # 单实例控制（互斥体/窗口激活/重启交接，2026-12-09）
    # GUI 分层模块（2026-12-07 重构：main.cpp 拆分）
    app/ui/ui_state.cpp
    app/ui/ui_flow.cpp           # runFlow + restartApp（输入源流程入口）
    app/ui/ui_flow_work.cpp      # doWork（后台 OCR/翻译工作线程，2026-12-09 拆分）
    app/ui/ui_clipboard.cpp      # 剪贴板 + 提示弹窗 + 刷新线程（2026-12-09 拆分）
    app/ui/ui_theme.cpp      # 语义化主题系统（6 套配色 + toast 配色导出）
    app/ui/ui_widgets.cpp
    app/ui/ui_recognize_page.cpp
    app/ui/ui_settings_page.cpp
    app/ui/ui_external_page.cpp
    config/app_config.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/text_fix.cpp
    core/cli_utils.cpp     # JSON 转义/路径解析/剪贴板（GUI 与 CLI/DLL 共用）
    core/pipe_utils.cpp    # base64/utf8ToWide/appendUtf8 共享实现（P2-MAINT1）
    core/json_extract.cpp  # 引擎 JSON 字段提取收敛（M1）
    ${OCRQF_ENGINE_SOURCES}
    engines/translate/translators.cpp
)

target_include_directories(OCR_qf PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(OCR_qf PRIVATE /utf-8)

# 定义 EUI_APP_RUNNER_LIBRARY：SDK 注入的 app_main.cpp 不再生成 main()，
# 由 launcher.cpp 提供 main()，实现 GUI / CLI / HTTP 单一入口分发。
target_compile_definitions(OCR_qf PRIVATE EUI_APP_RUNNER_LIBRARY)

# /MD 动态 CRT：对齐 EUI-NEO 静态库（MD_DynamicRelease），消除 LNK2038
target_compile_options(OCR_qf PRIVATE /MD)

# 链接 EUI-NEO（宏内部注入 app_main.cpp、eui::neo、资源拷贝、MSVC 子系统）
eui_neo_configure_app(OCR_qf)

# ── 应用自有字体：微软雅黑（全局默认文本字体）──
# SDK 的 eui_neo_copy_assets 只拷贝 SDK 自带 assets；本应用默认字体已切换为
# 微软雅黑（原「优设标题黑」艺术字体观感突兀，弃用），需把系统字体随构建
# 一并拷到 exe 旁 assets/，保证打包/换机后可用。字体来源 C:/Windows/Fonts/msyh.ttc。
#
# 同时拷入应用自有图标（2026-12-08）：
#   icon.png —— 窗口图标（SDK stbi_load → GLFW）与托盘 PNG 回退源
#   icon.ico —— 托盘 IMAGE_ICON 首选源，同时也是资源管理器图标的唯一来源
# 必须在 SDK 的 eui_neo_copy_assets 之后执行（本 POST_BUILD 晚于 SDK 注入的
# 拷贝步骤），否则会被 SDK assets 里的同名旧图标覆盖 —— 这正是此前
# 「换了图但界面仍是默认图标」的直接原因。
add_custom_command(TARGET OCR_qf POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:OCR_qf>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/msyh.ttc"
        "$<TARGET_FILE_DIR:OCR_qf>/assets/msyh.ttc"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/icon.png"
        "$<TARGET_FILE_DIR:OCR_qf>/assets/icon.png"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/icon.ico"
        "$<TARGET_FILE_DIR:OCR_qf>/assets/icon.ico"
    VERBATIM
)

# ── exe 内嵌图标资源（资源管理器 / 任务栏固定项）──
# 资源管理器不读 assets/*.png，只读 exe 的 .rsrc 段里的图标资源。缺了它，
# 即便窗口标题栏正常，文件管理器里仍显示默认程序图标。
# icon.rc 用 MakeIntResource 引用 ID 1，路径由下面两条 include 目录决定。
if(MSVC AND OCRQF_GUI_ENABLED)
    target_sources(OCR_qf PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app/icon.rc")
    target_include_directories(OCR_qf PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons")
endif()

# WinHTTP（翻译后端）、shell32（CommandLineToArgvW）、GDI+（截图剪贴板 + 托盘图标）、OpenCV world（OnnxEngine）
# ocr_qf_screen_grab：无头抓屏静态库（2026-12-09，为第二步覆盖层接入预链接；
# 当前 GUI 仍用 app/screen_capture.cpp 的交互框选，尚未切换到本库）
# psapi：性能卡「内存峰值」采样（GetProcessMemoryInfo，2026-12-10 L2）
target_link_libraries(OCR_qf PRIVATE winhttp shell32 gdiplus psapi ocr_qf_screen_grab ${OCRQF_OPENCV_LIB})

# 右键菜单无需管理员权限（uac manifest 由 SDK 处理）

endif()  # OCRQF_GUI_ENABLED

# ── CLI 命令行工具（ocr_qf_cli）──
# 独立于 GUI：复用 core / engines（OCR + 翻译），不链接 EUI-NEO 与 app/main.cpp。
# 提供 --image / --clipboard-image / --text / --clipboard-text 四种输入，
# stdout 输出单行 JSON，退出码区分错误类型（2/4/5/6/7）。
add_executable(ocr_qf_cli
    cli/main.cpp
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    core/text_fix.cpp
    core/pipe_utils.cpp
    core/json_extract.cpp
    config/app_config.cpp
    ${OCRQF_ENGINE_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_cli PRIVATE /utf-8)
target_compile_definitions(ocr_qf_cli PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_cli PRIVATE winhttp ocr_qf_screen_grab ${OCRQF_OPENCV_LIB})

# ── HTTP API 服务（ocr_qf_http）──
# 独立于 GUI：复用 core / engines（OCR + 翻译），Winsock 原生 socket 实现 RESTful 服务，
# 零外部依赖。路由：/health /ocr /translate /ocr_translate。引擎常驻 + 互斥保护。
add_executable(ocr_qf_http
    http/main.cpp
    http/http_util.cpp   # HTTP 纯函数工具集（T2 抽取，可单测）
    http/compat_layer.cpp # 外部客户端兼容层（Umi / OpenAI，2026-12-09 方案 3）
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    core/json_parse.cpp    # 递归下降 JSON 解析（HTTP 请求体，P0-3）
    core/text_fix.cpp
    core/pipe_utils.cpp
    core/json_extract.cpp
    config/app_config.cpp
    ${OCRQF_ENGINE_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_http PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_http PRIVATE /utf-8)
target_compile_definitions(ocr_qf_http PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_http PRIVATE winhttp ws2_32 ocr_qf_screen_grab ${OCRQF_OPENCV_LIB})

# ── DLL 动态链接库（ocr_qf_api.dll）──
# 独立于 GUI：复用 core / engines（OCR + 翻译），导出纯 C ABI（ocr_qf_api.hpp），
# 引擎常驻 + 互斥保护 + 线程安全。相对路径按 DLL 目录解析，需与 engines/assets 同目录。
add_library(ocr_qf_api SHARED
    dll/ocr_qf_dll.cpp
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    core/text_fix.cpp
    core/pipe_utils.cpp
    core/json_extract.cpp
    config/app_config.cpp
    ${OCRQF_ENGINE_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_api PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_api PRIVATE /utf-8)
target_compile_definitions(ocr_qf_api PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_api PRIVATE winhttp ocr_qf_screen_grab ${OCRQF_OPENCV_LIB})

# 低置信块 AI 复核管线复现（2026-12-10）：复刻 ui_flow_work.cpp 的编排逻辑
# （onnx 识别 → 筛低置信块 → 裁块 → AIEngine::recognizeRegions → 替换对比），
# 用于无人值守实测 AI 复核效果——GUI 流程无法脚本化触发，此工具补上验证缺口。
add_executable(test_ai_refine
    tools/test_ai_refine.cpp
    core/ocr_engine.cpp
    core/pipe_utils.cpp
    core/json_extract.cpp
    core/text_fix.cpp
    config/app_config.cpp
    ${OCRQF_ENGINE_SOURCES}
)
target_include_directories(test_ai_refine PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(test_ai_refine PRIVATE /utf-8)
target_compile_definitions(test_ai_refine PRIVATE NOMINMAX)
target_link_libraries(test_ai_refine PRIVATE winhttp ${OCRQF_OPENCV_LIB})

# DLL 集成验证宿主（动态 LoadLibrary + GetProcAddress）
add_executable(ocr_qf_dll_test
    dll/test_dll.cpp
)
target_include_directories(ocr_qf_dll_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(ocr_qf_dll_test PRIVATE /utf-8)
target_compile_definitions(ocr_qf_dll_test PRIVATE NOMINMAX)

# 截图管线独立测试（无 EUI-NEO）：验证「独立线程 + 覆盖窗 + 阻塞消息循环」管线。
add_executable(capture_test
    app/screen_capture.cpp
    app/capture_test.cpp
)
target_include_directories(capture_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(capture_test PRIVATE /utf-8)
target_compile_definitions(capture_test PRIVATE NOMINMAX)
target_link_libraries(capture_test PRIVATE user32 gdi32)

# 取消逻辑验证：注入「拖动中取消」「松开后取消」两种场景，确认均返回空（不触发识别）。
add_executable(capture_cancel_test
    app/screen_capture.cpp
    app/capture_cancel_test.cpp
)
target_include_directories(capture_cancel_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(capture_cancel_test PRIVATE /utf-8)
target_compile_definitions(capture_cancel_test PRIVATE NOMINMAX)
target_link_libraries(capture_cancel_test PRIVATE user32 gdi32)

# 无头抓屏模块单元测试（2026-12-09，docs/decisions-capture-capability.md §4.6）：
# clampRect / regionToBmp 纯函数用例无需桌面会话；findWindowRect / grabFullScreen /
# grabScreenRegion 的实机用例在无桌面环境（纯 CI 容器）下打印 SKIP 不计失败。
add_executable(screen_grab_test
    core/screen_grab/screen_grab_test.cpp
)
target_link_libraries(screen_grab_test PRIVATE ocr_qf_screen_grab)

# 分段性能基准：对每个引擎分别测量 start/recognize/stop 三段耗时
add_executable(ocr_qf_bench
    bench/bench_main.cpp
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    core/text_fix.cpp
    core/pipe_utils.cpp
    core/json_extract.cpp
    config/app_config.cpp
    ${OCRQF_ENGINE_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_bench PRIVATE /utf-8)
target_compile_definitions(ocr_qf_bench PRIVATE NOMINMAX)
# psapi：--mem 内存回落验证模式用 GetProcessMemoryInfo 采样私有字节/工作集。
target_link_libraries(ocr_qf_bench PRIVATE winhttp psapi ${OCRQF_OPENCV_LIB})

# 阅读顺序测试（纯逻辑）：验证 sortInReadingOrder 与 fullText 段落拼接。
add_executable(reading_order_test
    app/reading_order_test.cpp
)
target_include_directories(reading_order_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(reading_order_test PRIVATE /utf-8)
target_compile_definitions(reading_order_test PRIVATE NOMINMAX)
# 控制台输出按 UTF-8 打印，避免中文断言标签乱码

# l/1 混淆纠正测试（纯逻辑）：验证 fixOneToEll 只纠正字母间的 '1'。
add_executable(text_fix_test
    app/text_fix_test.cpp
    core/text_fix.cpp
)
target_include_directories(text_fix_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(text_fix_test PRIVATE /utf-8)
target_compile_definitions(text_fix_test PRIVATE NOMINMAX)

# cli_utils 工具测试（P2-6，纯逻辑）：验证 jsonEscape/jsonStr/jsonArr 转义
# 与 resolvePath 路径解析（绝对/相对/UNC/空值）。
add_executable(cli_utils_test
    app/cli_utils_test.cpp
    core/cli_utils.cpp
)
target_include_directories(cli_utils_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(cli_utils_test PRIVATE /utf-8)
target_compile_definitions(cli_utils_test PRIVATE NOMINMAX)

# session JSON 序列化测试（P2-6，纯数据）：验证 toJson 成功/失败路径字段、
# has_confidence 语义（P1-4）、blocksToJson 转义与格式、toTranslateJson。
add_executable(session_json_test
    app/session_json_test.cpp
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    core/text_fix.cpp
    core/pipe_utils.cpp
    core/json_extract.cpp
    config/app_config.cpp
    ${OCRQF_ENGINE_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(session_json_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(session_json_test PRIVATE /utf-8)
target_compile_definitions(session_json_test PRIVATE NOMINMAX)
target_link_libraries(session_json_test PRIVATE winhttp ${OCRQF_OPENCV_LIB})

# det 分块滑窗几何测试（纯逻辑，不依赖 ORT/OpenCV）：
# 验证 planTiles 分块规划、polyIoU 多边形交并比、dedupByIou 跨块去重。
add_executable(tile_dedup_test
    app/tile_dedup_test.cpp
    engines/onnx/det_tile.cpp
)
target_include_directories(tile_dedup_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(tile_dedup_test PRIVATE /utf-8)
target_compile_definitions(tile_dedup_test PRIVATE NOMINMAX)

# 二次识别（rec refine）候选选择与合并测试（纯逻辑，不依赖 ORT/OpenCV）：
# 验证 selectRefineBlocks 阈值/尺寸筛选与 applyRefineBlocks 替换语义。
add_executable(refine_select_test
    app/refine_select_test.cpp
)
target_include_directories(refine_select_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(refine_select_test PRIVATE /utf-8)
target_compile_definitions(refine_select_test PRIVATE NOMINMAX)

# 分块检测后文本级重复框去重测试（纯逻辑，不依赖 ORT/OpenCV）：
# 验证 normalizeBlockText 空白归一化、blocksGeomNear 几何近似判定、
# dedupByText 合并策略（高置信/长文本保留、空文本不参与）。
add_executable(block_dedup_test
    app/block_dedup_test.cpp
)
target_include_directories(block_dedup_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(block_dedup_test PRIVATE /utf-8)
target_compile_definitions(block_dedup_test PRIVATE NOMINMAX)

# CTC 解码测试（纯逻辑，不依赖 ORT/OpenCV）：验证 ctcDecodeProbs 的
# blank 丢弃、相邻重复合并、blank 断开重复、空格列映射、置信度均值、
# argmax 并列取小、字典大小参数化。
add_executable(ctc_decode_test
    app/ctc_decode_test.cpp
)
target_include_directories(ctc_decode_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(ctc_decode_test PRIVATE /utf-8)
target_compile_definitions(ctc_decode_test PRIVATE NOMINMAX)

# refine 放大裁剪矩形几何测试（纯逻辑，不依赖 ORT/OpenCV）：验证
# refineCropRect 的中心扩展、边界钳制、退化/过小跳过、scale=1 恒等。
add_executable(refine_crop_test
    app/refine_crop_test.cpp
)
target_include_directories(refine_crop_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(refine_crop_test PRIVATE /utf-8)
target_compile_definitions(refine_crop_test PRIVATE NOMINMAX)

# 低置信块定向增强预处理测试（仅依赖 OpenCV，不依赖 ORT）：验证
# enhanceCrop 尺寸/通道保持、均匀图近似恒等、低对比度放大、确定性。
add_executable(enhance_crop_test
    app/enhance_crop_test.cpp
)
target_include_directories(enhance_crop_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(enhance_crop_test PRIVATE /utf-8)
target_compile_definitions(enhance_crop_test PRIVATE NOMINMAX)
target_link_libraries(enhance_crop_test PRIVATE ${OCRQF_OPENCV_LIB})

# HTTP 纯函数工具集测试（T2，2026-12-08）：验证 http/http_util.cpp 的
# base64Decode / parseBody / 头解析 / contentLength 三态 / headerValue /
# queryParam / tokenOk / parseRequest / jsonError / httpResponse（含 S1 CORS 头）。
# 零外部依赖（不链接引擎 / OpenCV / Winsock），任意机器可跑。
add_executable(http_util_test
    app/http_util_test.cpp
    http/http_util.cpp
    core/json_parse.cpp
    core/cli_utils.cpp
)
target_include_directories(http_util_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(http_util_test PRIVATE /utf-8)
target_compile_definitions(http_util_test PRIVATE NOMINMAX)

# 外部客户端兼容层契约测试（2026-12-09，方案 3 标准化）：验证
# http/compat_layer.cpp 的 Umi-OCR 兼容（toUmiJson / sessionToUmiJson）
# 与 OpenAI 兼容（extractOpenAiImageBase64 / toOpenAiJson / toOpenAiErrorJson）
# 的**对外契约**——字段名、类型、状态码、单位换算（ms→秒）。
# 第三方客户端按文档直连，字段一变即破坏兼容，故用契约测试钉死。
# 零外部依赖（不链接引擎 / OpenCV / Winsock），任意机器可跑。
add_executable(compat_layer_test
    app/compat_layer_test.cpp
    http/compat_layer.cpp
    core/json_parse.cpp
    core/cli_utils.cpp
)
target_include_directories(compat_layer_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(compat_layer_test PRIVATE /utf-8)
target_compile_definitions(compat_layer_test PRIVATE NOMINMAX)

# 引擎 JSON 字段提取测试（M1，2026-12-08）：验证 core/json_extract.cpp 的
# jsonExtractString / jsonExtractNumber / jsonExtractArray / jsonParseBlocks
# （从 ai/translators/tiny/paddle 四处重复实现收敛），含转义还原、\uXXXX、
# 引号数字、嵌套数组、块解析外接矩形。零外部依赖，任意机器可跑。
add_executable(json_extract_test
    app/json_extract_test.cpp
    core/json_extract.cpp
    core/pipe_utils.cpp
)
target_include_directories(json_extract_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(json_extract_test PRIVATE /utf-8)
target_compile_definitions(json_extract_test PRIVATE NOMINMAX)

# 配置校验集中化测试（步骤 G，纯逻辑，不依赖 ORT/OpenCV）：
# 验证 clampTileSize/clampRefineThreshold/clampIntraThreads/clampGraphOpt
# 边界钳制、validateConfig 整体校验与幂等、loadConfig/saveConfig 全链路
# （手改越界值钳制、非法文本回落、落盘兜底、round-trip 一致性）。
add_executable(validate_config_test
    app/validate_config_test.cpp
    config/app_config.cpp
)
target_include_directories(validate_config_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(validate_config_test PRIVATE /utf-8)
target_compile_definitions(validate_config_test PRIVATE NOMINMAX)

# 设置页数值输入核心逻辑测试（2026-12-08 闪退修复回归）：
# 验证 applyClampedInput 的「解析失败不改配置」契约（空串 / 非数字 / 溢出）、
# 钳制写回、0 的关闭/自动语义保留、与 saveConfig 的 round-trip。
# 逻辑从头文件单独抽出正是为了能脱离 EUI-NEO 测试 —— GUI 目标不参与 ctest。
add_executable(settings_input_test
    app/settings_input_test.cpp
    config/app_config.cpp
)
target_include_directories(settings_input_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(settings_input_test PRIVATE /utf-8)
target_compile_definitions(settings_input_test PRIVATE NOMINMAX)

# 单实例控制逻辑测试（2026-12-09）：验证「重启后多实例并存」修复的三条判定路径。
# 与 settings_input_test 同理，逻辑从头文件抽出即可脱离 EUI-NEO 测试。
add_executable(instance_control_test
    app/instance_control_test.cpp
)
target_include_directories(instance_control_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(instance_control_test PRIVATE /utf-8)
target_compile_definitions(instance_control_test PRIVATE NOMINMAX)
target_link_libraries(instance_control_test PRIVATE user32)
add_test(NAME instance_control_test COMMAND instance_control_test)

# 状态行布局纯逻辑测试（2026-12-09 状态栏文字显示 bug 修复）：验证字号钳制
# 与按宽截断。逻辑在 app/ui/status_layout.hpp（纯函数、零 EUI-NEO 依赖）。
add_executable(status_layout_test
    app/status_layout_test.cpp
)
target_include_directories(status_layout_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(status_layout_test PRIVATE /utf-8)
target_compile_definitions(status_layout_test PRIVATE NOMINMAX)
add_test(NAME status_layout_test COMMAND status_layout_test)

# 低对比度测试图生成（步骤 F 验证辅助）：生成灰字浅底 + 噪声的低对比度文字图，
# 用于对比 rec.enhance（灰度化 + CLAHE）开/关时低置信块二次识别的收益。
# 依赖 OpenCV（与 onnx 引擎同一 opencv_world455）。
add_executable(make_lowcontrast_img
    tools/make_lowcontrast_img.cpp
)
target_include_directories(make_lowcontrast_img PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(make_lowcontrast_img PRIVATE /utf-8)
target_compile_definitions(make_lowcontrast_img PRIVATE NOMINMAX)
target_link_libraries(make_lowcontrast_img PRIVATE ${OCRQF_OPENCV_LIB})

# 连续重复字符测试图生成（CTC 解码修复验证辅助）：生成 QingFan888 / 777777 /
# "aaa bbb" 文字图，用于验证 blank 重置 last_idx 后重复字符不再被吞。
# 依赖 OpenCV（与 onnx 引擎同一 opencv_world455）。
add_executable(make_repeat_test_img
    app/make_repeat_test_img.cpp
)
target_include_directories(make_repeat_test_img PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(make_repeat_test_img PRIVATE /utf-8)
target_compile_definitions(make_repeat_test_img PRIVATE NOMINMAX)
target_link_libraries(make_repeat_test_img PRIVATE ${OCRQF_OPENCV_LIB})

# 物理点击复现（SendInput，真实输入路径）：验证覆盖窗能否收到「真实物理点击」。
add_executable(capture_phys_test
    app/screen_capture.cpp
    app/capture_phys_test.cpp
)
target_include_directories(capture_phys_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(capture_phys_test PRIVATE /utf-8)
target_compile_definitions(capture_phys_test PRIVATE NOMINMAX)
target_link_libraries(capture_phys_test PRIVATE user32 gdi32)

# ════════════════════ CTest 集成（T1，2026-12-08）════════════════════
# 把纯逻辑测试注册为 CTest 用例，支持 `ctest` 一键回归（本地与 CI 共用）。
# 注册原则：
#   · 只注册「无 GUI / 无真实屏幕交互 / 无需外部模型或网络」的测试——
#     这些测试在任意 Windows x64 机器上可重复运行，退出码 0=通过。
#   · 截图类测试（capture_test / capture_cancel_test / capture_phys_test）
#     依赖覆盖窗与真实鼠标输入，无法无人值守运行，不注册；
#     如需运行，手动执行对应 exe（见 docs/DEVELOPMENT.md 的测试说明）。
#   · 无头抓屏测试（screen_grab_test，2026-12-09）：纯函数部分（clampRect /
#     regionToBmp）任意机器可跑；实机部分（findWindowRect / grabFullScreen /
#     grabScreenRegion）在无桌面会话环境下打印 SKIP 不计失败，故可安全注册。
#   · 依赖 OpenCV 运行库的测试（enhance_crop_test / session_json_test）
#     仅在 configure 阶段检测到 engines/onnx/runtime/ 下有运行时 dll 时才注册
#     （2026-12-09：CI runner 上 dll 不入库，无条件注册会让 ctest 直接
#     0xc0000135 红叉；本地有 dll 时行为不变，仍全部注册）。
enable_testing()

# ── 纯逻辑测试（零外部依赖，任意机器可跑）──
add_test(NAME reading_order   COMMAND reading_order_test)
add_test(NAME text_fix        COMMAND text_fix_test)
add_test(NAME cli_utils       COMMAND cli_utils_test)
add_test(NAME http_util       COMMAND http_util_test)
add_test(NAME compat_layer    COMMAND compat_layer_test)
add_test(NAME json_extract    COMMAND json_extract_test)
add_test(NAME tile_dedup      COMMAND tile_dedup_test)
add_test(NAME refine_select   COMMAND refine_select_test)
add_test(NAME block_dedup     COMMAND block_dedup_test)
add_test(NAME ctc_decode      COMMAND ctc_decode_test)
add_test(NAME refine_crop     COMMAND refine_crop_test)
add_test(NAME validate_config COMMAND validate_config_test)
add_test(NAME settings_input COMMAND settings_input_test)
add_test(NAME instance_control COMMAND instance_control_test)
add_test(NAME screen_grab     COMMAND screen_grab_test)

# ── 依赖 OpenCV / 引擎链接的测试（仅在运行时 dll 可用时注册）──
if(OCRQF_RUNTIME_DLLS)
    add_test(NAME session_json    COMMAND session_json_test)
    add_test(NAME enhance_crop    COMMAND enhance_crop_test)
endif()

# ── 测试聚合目标（2026-12-08，CI 用）──
# 一次构建全部测试可执行文件，避免 CI 里重复罗列 -t 参数。
# 本地也可用：cmake --build build --target tests
# 注：与 ctest 的分工——本目标只负责「编译」，ctest 负责「运行」。
set(OCRQF_TEST_TARGETS
    reading_order_test text_fix_test cli_utils_test http_util_test
    json_extract_test tile_dedup_test refine_select_test block_dedup_test
    ctc_decode_test refine_crop_test validate_config_test settings_input_test
    session_json_test enhance_crop_test instance_control_test status_layout_test
    screen_grab_test compat_layer_test
)
add_custom_target(tests DEPENDS ${OCRQF_TEST_TARGETS})

# ── 运行时 DLL 部署（2026-12-09，修 CI 红叉；目标定义见文件后部）──
# 把 configure 阶段探测到的运行时 dll（OCRQF_RUNTIME_DLLS）拷到每个产物目录，
# 保证 exe/dll 与依赖同目录可直接运行（ctest / 手动跑测试 / 打包均受益）。
# CI 上 dll 不入库 → 列表为空 → 本段全部跳过，不产生任何副作用。
foreach(_rt_target OCR_qf ocr_qf_cli ocr_qf_http ocr_qf_api ocr_qf_bench
                   ocr_qf_dll_test session_json_test enhance_crop_test
                   make_lowcontrast_img make_repeat_test_img)
    if(TARGET ${_rt_target})
        foreach(_rt_dll ${OCRQF_RUNTIME_DLLS})
            add_custom_command(TARGET ${_rt_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_rt_dll}" "$<TARGET_FILE_DIR:${_rt_target}>"
                VERBATIM)
        endforeach()
    endif()
endforeach()
