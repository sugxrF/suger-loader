cmake_minimum_required(VERSION 3.20)
project(suger-loader LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(suger-loader WIN32
    src/main.cpp
    src/gui.cpp
    src/inject.cpp
    src/mapper.cpp
    src/remote.cpp
    src/resolve.cpp
)

target_compile_definitions(suger-loader PRIVATE UNICODE _UNICODE NDEBUG)
target_compile_options(suger-loader PRIVATE /O2 /MT /EHsc /utf-8 /W4)
target_link_options(suger-loader PRIVATE
    "/MANIFEST:EMBED"
    "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/src/app.manifest")
target_link_libraries(suger-loader PRIVATE dwmapi comdlg32 shell32 gdi32 user32)

set_target_properties(suger-loader PROPERTIES
    OUTPUT_NAME "suger-loader"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin"
)
