/* PhantomCore: pc_tramp 段结束标记 __stop_pc_tramp。
 * 单独打成静态库 pc_tramp_end，链接在 libpc_engine.a 之后，保证它排在所有引擎 svc 入口之后。 */
.section pc_tramp,"ax",@progbits
.balign 4
.globl __stop_pc_tramp
.hidden __stop_pc_tramp
__stop_pc_tramp:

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
