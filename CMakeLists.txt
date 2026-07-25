cmake_minimum_required(VERSION 3.15)
project(onedice-cpp-lib VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ─── Library ─────────────────────────────────────────────────
add_library(onedice STATIC src/onedice.cpp)
target_include_directories(onedice PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
add_library(onedice::onedice ALIAS onedice)

# MSVC reads UTF-8 sources correctly only with /utf-8 (Chinese comments etc.).
if(MSVC)
    target_compile_options(onedice PRIVATE /utf-8)
endif()

# ─── Example / smoke test (optional) ─────────────────────────
option(ONEDICE_BUILD_EXAMPLE "Build the example/test runner" ON)
if(ONEDICE_BUILD_EXAMPLE)
    add_executable(onedice-example example/main.cpp)
    target_link_libraries(onedice-example PRIVATE onedice)
    if(MSVC)
        target_compile_options(onedice-example PRIVATE /utf-8)
    endif()
endif()

install(TARGETS onedice EXPORT onedice-targets ARCHIVE DESTINATION lib)
install(DIRECTORY include/ DESTINATION include)
