# PhantomCore: 宿主单测（仅在开发机 x86_64 上构建运行，不进入 APK）
add_executable(filter_test filter_test.c ../engine/seccomp_filter.c)
target_include_directories(filter_test PRIVATE ${PC_INC})

add_executable(vpid_test vpid_test.c ../engine/vpid.c)
target_include_directories(vpid_test PRIVATE ${PC_INC})

add_executable(fb_test fb_test.c)
target_include_directories(fb_test PRIVATE ${PC_INC})
target_link_libraries(fb_test PRIVATE pthread)

# binderd 以宿主架构重新编译，测试通过线上协议驱动真实 binderd 进程
add_executable(binderd_host ../binderd/main.c ../binderd/proc.c ../binderd/node.c ../binderd/txn.c
  ../binderd/death.c ../binderd/freeze.c ../binderd/stats.c ../engine/vpid.c
  ../common/shm.c ../common/page.c)
target_include_directories(binderd_host PRIVATE ${PC_INC} ../common)

add_executable(binderd_test binderd_test.c)
target_include_directories(binderd_test PRIVATE ${PC_INC})
target_compile_definitions(binderd_test PRIVATE PC_BINDERD_HOST_PATH="$<TARGET_FILE:binderd_host>")
add_dependencies(binderd_test binderd_host)
target_compile_definitions(binderd_host PRIVATE _GNU_SOURCE)

# rootfs 内符号链接解析（ULX 装载器同一实现）
add_executable(rootwalk_test rootwalk_test.c)
target_include_directories(rootwalk_test PRIVATE ${PC_INC})

# 属性区与 property_service（直接编译监督进程的 boot/props.c）
add_executable(props_test props_test.c ../boot/props.c)
target_include_directories(props_test PRIVATE ${PC_INC})

# ELF64 对齐、F-3、PT_GNU_PROPERTY 与超额映射裁剪单测（可移植 C17）
add_executable(elf_map_test elf_map_test.c)
target_include_directories(elf_map_test PRIVATE ${PC_INC})

# GPU 协议 ABI 与指令白名单单测（可移植 C17）
add_executable(gpu_proto_test gpu_proto_test.c)
target_include_directories(gpu_proto_test PRIVATE ${PC_INC})
target_link_libraries(gpu_proto_test PRIVATE m)

# 媒体与基础外设协议 ABI 及环形缓冲单测（可移植 C17）
add_executable(hw_proto_test hw_proto_test.c)
target_include_directories(hw_proto_test PRIVATE ${PC_INC})

# M3-0a 统一能力探针 ABI 与 device-quirks.json 校验单测（可移植 C17）
add_executable(quirks_test quirks_test.c)
target_include_directories(quirks_test PRIVATE ${PC_INC})
target_compile_definitions(quirks_test PRIVATE PC_QUIRKS_JSON_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../profiles/device-quirks.json")

# M3-0b 多后端准入矩阵与虚表生命周期单测（可移植 C17）
add_executable(backend_test backend_test.c)
target_include_directories(backend_test PRIVATE ${PC_INC})

# M3-1a 用户态多层 OverlayFS 规则解析、Whiteout 与 UID 隔离单测（可移植 C17）
add_executable(overlay_test overlay_test.c)
target_include_directories(overlay_test PRIVATE ${PC_INC})
