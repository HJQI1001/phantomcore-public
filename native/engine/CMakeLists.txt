# PhantomCore: pc_engine 静态库（freestanding，链接进 libphantom_ulx.so）
add_library(pc_engine STATIC
  libc_min.c seccomp_filter.c sigsys.c dispatch.c path.c procfs.c proc_sanitize.c selinuxfs.c
  cred.c vpid.c proc.c binder_client.c fdcloak.c overlay.c ksu_trap.c meta_hook.c net_filter.c)
target_include_directories(pc_engine PUBLIC ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(pc_engine PRIVATE -ffreestanding -fno-stack-protector -ffixed-x18 -mgeneral-regs-only -mno-outline-atomics)
