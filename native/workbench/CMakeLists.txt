# PhantomCore M3-2a: 离线镜像工作台库（Sidecar WAL DB、_a/_b 槽位、Android Sparse 与只读 EROFS）
add_library(pc_workbench STATIC
  meta_db.c
  sparse.c
  erofs.c
)
target_include_directories(pc_workbench PUBLIC ${PC_INC})
