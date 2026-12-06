cmake_minimum_required(VERSION 3.14)
project(OCR_qf LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 统一使用动态 CRT（/MD），与 EUI-NEO 预编译静态库（MD_DynamicRelease）对齐，
# 避免 LNK2038 RuntimeLibrary 不匹配（MT vs MD）导致 GUI 链接失败。
# 注：CMake 4.4 Ninja 生成器未将 CMAKE_MSVC_RUNTIME_LIBRARY 注入 MSVC 编译标志，
# 故改为对 GUI 目标显式加 /MD（仅链接 EUI-NEO 的目标需要，非 GUI 目标保持默认）。

# EUI-NEO SDK 路径（可通过 -DEUI_NEO_DIR 覆盖）
if(NOT DEFINED EUI_NEO_DIR)
    set(EUI_NEO_DIR "E:/Functional/IntelliJ IDEA 2024.3.6/project/EUI-NEO-v0.6.7-windows-x64-sdk")
endif()
find_package(EuiNeo CONFIG REQUIRED PATHS "${EUI_NEO_DIR}" NO_DEFAULT_PATH)

# OnnxEngine（原生 C++ ORT）：OpenCV world 导入库（静态链接，运行期依赖 opencv_world455.dll）
set(OCRQF_OPENCV_LIB "${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/runtime/opencv_world455.lib")
# OnnxEngine 源码（ORT C API 动态加载 + pyclipper）
set(OCRQF_ONNX_SOURCES
    engines/onnx/ort_engine.cpp
    engines/onnx/deps/src/pyclipper/clipper.cpp
)

add_executable(OCR_qf
    app/launcher.cpp      # 统一入口：--cli / --http 转发，默认 GUI
    app/main.cpp
    app/screen_capture.cpp
    app/tray.cpp          # 自写 Win32 系统托盘（shadow 掉 eui_neo.lib 内置托盘）
    config/app_config.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    engines/tiny/tiny_engine.cpp
    engines/paddle/paddle_engine.cpp
    engines/ai/ai_engine.cpp
    ${OCRQF_ONNX_SOURCES}
    engines/translate/translators.cpp
)

target_include_directories(OCR_qf PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)

# 定义 EUI_APP_RUNNER_LIBRARY：SDK 注入的 app_main.cpp 不再生成 main()，
# 由 launcher.cpp 提供 main()，实现 GUI / CLI / HTTP 单一入口分发。
target_compile_definitions(OCR_qf PRIVATE EUI_APP_RUNNER_LIBRARY)

# /MD 动态 CRT：对齐 EUI-NEO 静态库（MD_DynamicRelease），消除 LNK2038
target_compile_options(OCR_qf PRIVATE /MD)

# 链接 EUI-NEO（宏内部注入 app_main.cpp、eui::neo、资源拷贝、MSVC 子系统）
eui_neo_configure_app(OCR_qf)

# WinHTTP（翻译后端）、shell32（CommandLineToArgvW）、GDI+（截图剪贴板）、OpenCV world（OnnxEngine）
target_link_libraries(OCR_qf PRIVATE winhttp shell32 ${OCRQF_OPENCV_LIB})

# 右键菜单无需管理员权限（uac manifest 由 SDK 处理）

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
    config/app_config.cpp
    engines/tiny/tiny_engine.cpp
    engines/paddle/paddle_engine.cpp
    engines/ai/ai_engine.cpp
    ${OCRQF_ONNX_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_cli PRIVATE /utf-8)
target_compile_definitions(ocr_qf_cli PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_cli PRIVATE winhttp ${OCRQF_OPENCV_LIB})

# ── HTTP API 服务（ocr_qf_http）──
# 独立于 GUI：复用 core / engines（OCR + 翻译），Winsock 原生 socket 实现 RESTful 服务，
# 零外部依赖。路由：/health /ocr /translate /ocr_translate。引擎常驻 + 互斥保护。
add_executable(ocr_qf_http
    http/main.cpp
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    config/app_config.cpp
    engines/tiny/tiny_engine.cpp
    engines/paddle/paddle_engine.cpp
    engines/ai/ai_engine.cpp
    ${OCRQF_ONNX_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_http PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_http PRIVATE /utf-8)
target_compile_definitions(ocr_qf_http PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_http PRIVATE winhttp ws2_32 ${OCRQF_OPENCV_LIB})

# ── DLL 动态链接库（ocr_qf_api.dll）──
# 独立于 GUI：复用 core / engines（OCR + 翻译），导出纯 C ABI（ocr_qf_api.hpp），
# 引擎常驻 + 互斥保护 + 线程安全。相对路径按 DLL 目录解析，需与 runtime/engines/assets 同目录。
add_library(ocr_qf_api SHARED
    dll/ocr_qf_dll.cpp
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    config/app_config.cpp
    engines/tiny/tiny_engine.cpp
    engines/paddle/paddle_engine.cpp
    engines/ai/ai_engine.cpp
    ${OCRQF_ONNX_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_api PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_api PRIVATE /utf-8)
target_compile_definitions(ocr_qf_api PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_api PRIVATE winhttp ${OCRQF_OPENCV_LIB})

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

# 分段性能基准：对每个引擎分别测量 start/recognize/stop 三段耗时
add_executable(ocr_qf_bench
    bench/bench_main.cpp
    core/session.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    core/cli_utils.cpp
    config/app_config.cpp
    engines/tiny/tiny_engine.cpp
    engines/paddle/paddle_engine.cpp
    engines/ai/ai_engine.cpp
    ${OCRQF_ONNX_SOURCES}
    engines/translate/translators.cpp
)
target_include_directories(ocr_qf_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engines/onnx/deps/include)
target_compile_options(ocr_qf_bench PRIVATE /utf-8)
target_compile_definitions(ocr_qf_bench PRIVATE NOMINMAX)
target_link_libraries(ocr_qf_bench PRIVATE winhttp ${OCRQF_OPENCV_LIB})

# 物理点击复现（SendInput，真实输入路径）：验证覆盖窗能否收到「真实物理点击」。
add_executable(capture_phys_test
    app/screen_capture.cpp
    app/capture_phys_test.cpp
)
target_include_directories(capture_phys_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(capture_phys_test PRIVATE /utf-8)
target_compile_definitions(capture_phys_test PRIVATE NOMINMAX)
target_link_libraries(capture_phys_test PRIVATE user32 gdi32)
