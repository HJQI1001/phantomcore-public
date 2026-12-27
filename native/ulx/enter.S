/* PhantomCore ULX: 切换到新栈并跳转到入口。x0=sp, x1=entry */
    .text
    .balign 4
    .global pc_ulx_enter
    .hidden pc_ulx_enter
    .type pc_ulx_enter, %function
pc_ulx_enter:
    hint #34                 /* bti c：间接调用落地指令，旧核为 NOP */
    mov sp, x0
    mov x16, x1
    mov x0, #0
    mov x1, #0
    mov x2, #0
    mov x3, #0
    mov x4, #0
    mov x5, #0
    mov x6, #0
    mov x7, #0
    mov x29, #0
    mov x30, #0
    br x16
    .size pc_ulx_enter, .-pc_ulx_enter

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
