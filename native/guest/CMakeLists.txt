# PhantomCore: Guest 程序（NDK bionic 构建，部署到 rootfs 的 /data/local/tmp）
set(PC_GUEST_PROGRAMS guest_init pc_gfxdemo pc_testservice pc_bindertest t_exec t_syscall t_vpid pc_soak pc_codecd pc_codectest pc_audiotest pc_sensortest pc_inputtest pc_overlay_test pc_ksu_test pc_resetprop pc_vmount pc_zygisk_harness pc_meta_test pc_sink_test pc_freeze_test pc_fusion_test pc_ime_test pc_bridge_test pc_proc_test pc_net_test)

foreach(p ${PC_GUEST_PROGRAMS})
  if(p STREQUAL "pc_gfxdemo")
    add_executable(${p} ${p}.c pc_gfx_gles.c pc_gfx_vk.c)
  else()
    add_executable(${p} ${p}.c)
  endif()
  target_include_directories(${p} PRIVATE ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_options(${p} PRIVATE -pie)
endforeach()

# pc_gfxdemo 使用原子三缓冲接口（头文件内联）与 dlopen 加载 Vulkan ICD
target_link_libraries(pc_gfxdemo PRIVATE dl)
target_link_libraries(pc_testservice PRIVATE dl binder_ndk)
target_link_libraries(pc_bindertest PRIVATE dl binder_ndk)
target_link_libraries(pc_soak PRIVATE dl binder_ndk)
target_link_libraries(pc_codecd PRIVATE dl binder_ndk)
target_link_libraries(pc_codectest PRIVATE dl binder_ndk)
target_link_libraries(pc_audiotest PRIVATE m)
target_link_libraries(pc_zygisk_harness PRIVATE dl)
target_link_libraries(pc_meta_test PRIVATE pc_workbench)

# M3-1c: 示例 Zygisk API v4 模块动态库（16KB 对齐、BTI/PAC）
add_library(pc_zygisk_sample SHARED pc_zygisk_sample.c)
target_include_directories(pc_zygisk_sample PRIVATE ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR})

# 静态链接版本，用于 AC-02 静态 ELF 加载测试
# NDK r30 的 crtbegin_static.o 缺少 NT_GNU_PROPERTY_TYPE_0 BTI 标记，仅该静态测试目标关闭 bti-report；
# 其余 12 个目标全部强制 -Wl,-z,bti-report=error，且 t_exec_static 源码仍以 -mbranch-protection=standard 编译。
add_executable(t_exec_static t_exec.c)
target_include_directories(t_exec_static PRIVATE ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR})
target_link_options(t_exec_static PRIVATE -static -Wl,-z,bti-report=none)

# 复制到 assets 目录（由 Gradle 的 assets 目录引用；独立构建时输出到 guest-assets）
set(PC_ASSET_DIR "${CMAKE_CURRENT_BINARY_DIR}/guest-assets")
