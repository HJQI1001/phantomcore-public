# PhantomCore: pc_common 静态库（bionic 进程：监督进程、binderd、jni 共用）
add_library(pc_common STATIC page.c log.c ctl_proto.c shm.c ${CMAKE_CURRENT_SOURCE_DIR}/../engine/vpid.c)
target_include_directories(pc_common PUBLIC ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(pc_common PUBLIC log)
set_target_properties(pc_common PROPERTIES POSITION_INDEPENDENT_CODE ON)
