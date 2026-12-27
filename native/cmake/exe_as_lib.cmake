# PhantomCore: 把可执行目标产出为 lib*.so，放进库输出目录，便于 AGP 打包进 APK 的 lib/arm64-v8a/
# 用法：pc_exe_as_lib(<target>)
function(pc_exe_as_lib tgt)
  set_target_properties(${tgt} PROPERTIES
    PREFIX "lib"
    SUFFIX ".so"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")
  # 多配置生成器也统一输出位置
  foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set_target_properties(${tgt} PROPERTIES RUNTIME_OUTPUT_DIRECTORY_${cfg} "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")
  endforeach()
endfunction()
