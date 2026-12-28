# PhantomCore M2-3: 媒体与基础外设桥接库（:hw_bridge 进程）
add_library(phantom_hw SHARED hw_server.c codec.c audio.c sensor.c input.c hw_ime.c hw_bridge.c)
target_include_directories(phantom_hw PRIVATE ${PC_INC} ${CMAKE_CURRENT_SOURCE_DIR}/../common)
target_link_libraries(phantom_hw PRIVATE pc_common android mediandk aaudio log)
