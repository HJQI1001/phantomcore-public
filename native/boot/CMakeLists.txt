# PhantomCore: libphantom_init.so —— 监督进程（可执行文件，命名为 lib*.so）
add_executable(phantom_init init_main.c probe.c rlimit.c ctl_server.c props.c logsink.c diag.c rootfs_gate.c backend.c lifecycle.c fusion.c)
target_include_directories(phantom_init PRIVATE ${PC_INC})
target_link_libraries(phantom_init PRIVATE pc_common)
target_link_options(phantom_init PRIVATE -pie)
pc_exe_as_lib(phantom_init)
