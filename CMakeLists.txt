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
