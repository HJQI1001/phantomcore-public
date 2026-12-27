/* 注：lld 不支持 INSERT AFTER，实际构建不再使用本文件，边界符号见 tramp_bounds.S。 */
/* PhantomCore ULX 链接脚本：在默认脚本基础上收集 pc_tramp 段，生成 __start_pc_tramp / __stop_pc_tramp。
 * 过滤器按 [__start_pc_tramp, __stop_pc_tramp) 放行引擎自己发出的 svc。 */
INSERT AFTER .text;

SECTIONS
{
  pc_tramp :
  {
    __start_pc_tramp = .;
    KEEP(*(.text.pc_tramp))
    KEEP(*(pc_tramp))
    . = ALIGN(4);
    __stop_pc_tramp = .;
  }
}
