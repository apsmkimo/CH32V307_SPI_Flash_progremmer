/* Startup: vector table + minimal handle_reset.
 * Based on WCH startup_ch32v30x_D8C.S vector layout, but deliberately
 * omits corecfgr (0xbc0) / INTSYSCR (0x804) / mstatus-FS writes:
 * the 2026-12-16 bring-up build containing those did not run on the
 * user's YD board (confounded by an Erase-All flashing issue, so this
 * is precautionary). Only mtvec (absolute-address table mode, |3) and
 * mstatus.MIE are set. ISR uses clang machine-interrupt prologue,
 * so hardware stack / nesting (INTSYSCR) is not required. */
    .section .init, "ax"
    .globl _start
_start:
    j handle_reset

    .section .vector, "ax"
    .align 2
    .globl _vector_base
_vector_base:
    .option norvc
    .word _start
    .word 0
    .word Default_Handler   /* NMI */
    .word Default_Handler   /* HardFault */
    .word 0
    .word Default_Handler   /* Ecall M */
    .word 0
    .word 0
    .word Default_Handler   /* Ecall U */
    .word Default_Handler   /* Breakpoint */
    .word 0
    .word 0
    .word Default_Handler   /* SysTick */
    .word 0
    .word Default_Handler   /* SW */
    .word 0
    /* External interrupts 0..95; only USBFS (83) is implemented.
       IRQn n sits at table index 16+n. */
    .rept 83
    .word Default_Handler
    .endr
    .word USBFS_IRQHandler  /* 83: USBFS */
    .rept 12
    .word Default_Handler
    .endr
    .option rvc

    .section .text.handle_reset, "ax"
    .align 1
    .globl handle_reset
handle_reset:
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    la sp, _stack_top
    la a0, _sdata
    la a1, _edata
    la a2, _sidata
1:  bgeu a0, a1, 2f
    lw t0, 0(a2)
    sw t0, 0(a0)
    addi a0, a0, 4
    addi a2, a2, 4
    j 1b
2:  la a0, _sbss
    la a1, _ebss
3:  bgeu a0, a1, 4f
    sw zero, 0(a0)
    addi a0, a0, 4
    j 3b
4:  la t0, _vector_base
    ori t0, t0, 3
    csrw mtvec, t0
    li t0, 0x88            /* mstatus: MPIE | MIE */
    csrs mstatus, t0
    call SystemInit
    call main
Default_Handler:
5:  j 5b
