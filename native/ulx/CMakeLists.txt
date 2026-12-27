# PhantomCore: libphantom_ulx.so —— 用户态 ELF 加载器（静态、freestanding、固定基址 EXEC）
add_executable(phantom_ulx tramp_bounds.S start.S enter.S ulx_main.c elf_map.c stack.c shebang.c)
target_include_directories(phantom_ulx PRIVATE ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(phantom_ulx PRIVATE -ffreestanding -fno-stack-protector -ffixed-x18 -mgeneral-regs-only -mno-outline-atomics)
add_library(pc_tramp_end STATIC tramp_end.S)
# 动态定位 NDK clang builtins 静态库，消除硬编码构建机绝对路径（F-6）
execute_process(
  COMMAND ${CMAKE_C_COMPILER} --target=aarch64-none-linux-android34 -print-libgcc-file-name
  OUTPUT_VARIABLE PC_RT_BUILTINS
  OUTPUT_STRIP_TRAILING_WHITESPACE
  RESULT_VARIABLE PC_RT_RC
)
if(NOT PC_RT_RC EQUAL 0 OR NOT EXISTS "${PC_RT_BUILTINS}")
  message(FATAL_ERROR "无法定位 libclang_rt.builtins：${CMAKE_C_COMPILER}")
endif()
target_link_libraries(phantom_ulx PRIVATE pc_engine pc_tramp_end "${PC_RT_BUILTINS}")
target_link_options(phantom_ulx PRIVATE
  -static -nostdlib -Wl,--image-base=0x2000000000
  -Wl,--undefined=__stop_pc_tramp)
pc_exe_as_lib(phantom_ulx)
