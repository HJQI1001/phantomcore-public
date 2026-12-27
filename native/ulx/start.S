/* PhantomCore ULX: 入口 _start。内核进入时 sp 指向 argc/argv/envp/auxv，调用 ulx_start(sp)。 */
    .text
    .balign 4
    .global _start
    .hidden _start
    .type _start, %function
_start:
    hint #34                 /* bti c：间接调用落地指令，旧核为 NOP */
    mov x29, #0              /* 清帧指针，标记最外层栈帧 */
    mov x30, #0
    mov x0, sp               /* 初始栈指针作为参数 */
    and sp, x0, #~15         /* 保证 16 字节对齐 */
    bl ulx_start
    /* ulx_start 不应返回；若返回则以 127 退出 */
    mov x0, #127
    mov x8, #94              /* exit_group */
    svc #0
    .size _start, .-_start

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
