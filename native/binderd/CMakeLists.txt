# PhantomCore: libphantom_binderd.so —— 用户态 binderd（可执行文件，命名为 lib*.so）
add_executable(phantom_binderd main.c proc.c node.c txn.c death.c freeze.c stats.c)
target_include_directories(phantom_binderd PRIVATE ${PC_INC})
target_link_libraries(phantom_binderd PRIVATE pc_common)
target_link_options(phantom_binderd PRIVATE -pie)
pc_exe_as_lib(phantom_binderd)
