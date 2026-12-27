# PhantomCore M2-2: GPU 探测与槽位渲染隔离库（:gpu_probe / :gpu_slot）
add_library(phantom_gpuprobe SHARED probe_jni.c)
target_include_directories(phantom_gpuprobe PRIVATE ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR}/../common)
target_link_libraries(phantom_gpuprobe PRIVATE pc_common android EGL GLESv3 log dl)

add_library(phantom_gpuslot SHARED slot_jni.c slot_gles.c slot_ahb.c)
target_include_directories(phantom_gpuslot PRIVATE ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR}/../common)
target_link_libraries(phantom_gpuslot PRIVATE pc_common android EGL GLESv3 log m dl)
