cmake_minimum_required(VERSION 3.14)
project(OCR_qf LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# EUI-NEO SDK 路径（可通过 -DEUI_NEO_DIR 覆盖）
if(NOT DEFINED EUI_NEO_DIR)
    set(EUI_NEO_DIR "E:/Functional/IntelliJ IDEA 2024.3.6/project/EUI-NEO-v0.6.7-windows-x64-sdk")
endif()
find_package(EuiNeo CONFIG REQUIRED PATHS "${EUI_NEO_DIR}" NO_DEFAULT_PATH)

add_executable(OCR_qf
    app/main.cpp
    app/screen_capture.cpp
    config/app_config.cpp
    core/ocr_engine.cpp
    core/translator.cpp
    engines/tiny/tiny_engine.cpp
    engines/paddle/paddle_engine.cpp
    engines/ai/ai_engine.cpp
    engines/translate/translators.cpp
)

target_include_directories(OCR_qf PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# 链接 EUI-NEO（宏内部注入 app_main.cpp、eui::neo、资源拷贝、MSVC 子系统）
eui_neo_configure_app(OCR_qf)

# WinHTTP（翻译后端）、GDI+（截图剪贴板，如用到）
target_link_libraries(OCR_qf PRIVATE winhttp)

# 右键菜单无需管理员权限（uac manifest 由 SDK 处理）

# 截图管线独立测试（无 EUI-NEO）：验证「独立线程 + 覆盖窗 + 阻塞消息循环」管线。
add_executable(capture_test
    app/screen_capture.cpp
    app/capture_test.cpp
)
target_include_directories(capture_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(capture_test PRIVATE /utf-8)
target_compile_definitions(capture_test PRIVATE NOMINMAX)
target_link_libraries(capture_test PRIVATE user32 gdi32)

# 物理点击复现（SendInput，真实输入路径）：验证覆盖窗能否收到「真实物理点击」。
add_executable(capture_phys_test
    app/screen_capture.cpp
    app/capture_phys_test.cpp
)
target_include_directories(capture_phys_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(capture_phys_test PRIVATE /utf-8)
target_compile_definitions(capture_phys_test PRIVATE NOMINMAX)
target_link_libraries(capture_phys_test PRIVATE user32 gdi32)
