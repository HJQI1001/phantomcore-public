# PhantomCore Phase 1 native 汇总构建脚本
cmake_minimum_required(VERSION 3.22)
project(phantomcore C ASM)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# 公共编译参数（架构 1.1 节）
add_compile_options(-O3 -fvisibility=hidden -fno-plt -Wall -Wextra -Werror)
# 所有目标链接参数：16KB 段对齐，无例外
add_link_options(-Wl,-z,max-page-size=16384)

# Android 目标：BTI/PAC 防护、消除构建机绝对路径、16KB 通用页对齐与符号裁剪
if(ANDROID)
  add_compile_options(
    -mbranch-protection=standard
    "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=native"
    "-ffile-prefix-map=${CMAKE_BINARY_DIR}=build"
  )
  if(DEFINED CMAKE_ANDROID_NDK)
    add_compile_options("-ffile-prefix-map=${CMAKE_ANDROID_NDK}=ndk")
  endif()
  add_link_options(-Wl,-z,common-page-size=16384 -Wl,-z,bti-report=error)
  # RelWithDebInfo 在 intermediates/cxx/.../obj/ 保留 DWARF 符号供 ci-symbols.yml 归档，APK 由 AGP stripReleaseDebugSymbols 剥离
  if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_link_options(-Wl,-s)
  endif()
endif()

# 编译期多态头文件生成（置于构建目录，不入库；与 Gradle BuildConfig 共用 PC_POLY_SEED）
set(PC_POLY_SEED "" CACHE STRING "Build polymorphism seed")
set(PC_POLY_DIR "${CMAKE_BINARY_DIR}/generated")
set(PC_POLY_HEADER "${PC_POLY_DIR}/pc_build_poly.h")
set(PC_POLY_MANIFEST "${PC_POLY_DIR}/poly_manifest.json")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../tools/gen_poly_header.py"
          --seed "${PC_POLY_SEED}"
          --out-header "${PC_POLY_HEADER}"
          --out-json "${PC_POLY_MANIFEST}"
  RESULT_VARIABLE PC_POLY_RC
)
if(NOT PC_POLY_RC EQUAL 0)
  message(FATAL_ERROR "gen_poly_header.py failed with code ${PC_POLY_RC}")
endif()

set(PC_INC ${CMAKE_CURRENT_SOURCE_DIR}/include ${PC_POLY_DIR})

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/exe_as_lib.cmake)

# 离线镜像工作台库（Android 与宿主单测共用）
add_subdirectory(workbench)

# 宿主单测只需要 engine 里的纯逻辑文件；其余目录依赖 bionic/NDK，仅在 Android 构建中加入
if(ANDROID)
  add_subdirectory(common)
  add_subdirectory(engine)
  add_subdirectory(ulx)
  add_subdirectory(boot)
  add_subdirectory(binderd)
  add_subdirectory(gpu)
  add_subdirectory(hw)
  add_subdirectory(jni)
  add_subdirectory(guest)
endif()

# 宿主单测只在非 Android（开发机）上构建
if(NOT ANDROID)
  add_subdirectory(host_tests)
endif()
