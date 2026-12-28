# PhantomCore: libphantom_jni.so —— 宿主 App 进程内的 JNI 库
add_library(phantom_jni SHARED jni_ctl.c jni_gfx.c jni_input.c jni_ime.c)
target_include_directories(phantom_jni PRIVATE ${PC_INC})
target_link_libraries(phantom_jni PRIVATE pc_common android EGL GLESv2)
