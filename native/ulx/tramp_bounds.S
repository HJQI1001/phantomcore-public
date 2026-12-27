/* PhantomCore: pc_tramp 段边界标记。
 * lld 不支持 INSERT AFTER，无法用增量链接脚本；改为按链接顺序放置边界符号：
 * 同一 pc_tramp 输入段按命令行顺序拼接，故边界之间即全部引擎 svc 入口。 */
.section pc_tramp,"ax",@progbits
.globl __start_pc_tramp
.hidden __start_pc_tramp
__start_pc_tramp:

/* 声明 AArch64 BTI 与 PAC 属性节，确保链接器保留防护标记 */
.section .note.gnu.property,"a",@note
.p2align 3
.long 4
.long 16
.long 5
.asciz "GNU"
.p2align 3
.long 0xc0000000
.long 4
.long 3
.long 0

