.altmacro
.macro SAVE_REG n
    sd x\n, \n*8(sp)
.endm

.macro LOAD_REG n
    ld x\n, \n*8(sp)
.endm

.globl __traps_entry
.globl __traps_return
.align 2
__traps_entry:
    /*
     * 正常执行时 sp 是 U-mode 栈，mscratch 是 M-mode trap 栈顶。
     * 交换后：sp -> M-mode 栈，mscratch -> 被中断任务的用户栈。
     */
    csrrw sp, mscratch, sp
    # now sp->kernel stack, mscratch->user stack
    # TrapContext 固定为 34 个 64 位槽位：
    # x0..x31(其中 x2 后补)、mstatus、mepc。
    # 必须在专用 M-mode 栈上分配，因为 handler 可能选择另一个任务返回。
    addi sp, sp, -34*8
    # save general-purpose registers
    sd x1, 1*8(sp)
    # skip sp(x2), we will save it later
    sd x3, 3*8(sp)
    # skip tp(x4), application does not use it
    # 先保存 t0~t2 再拿它们做临时寄存器，否则原任务的 t0/t1/t2 会被破坏。
    sd x5, 5*8(sp)
    sd x6, 6*8(sp)
    sd x7, 7*8(sp)
    la t0, __trap_frame_pointer
    sd sp, 0(t0)
    # save x8~x31
    .set n, 8
    .rept 24
        SAVE_REG %n
        .set n, n+1
    .endr
    # t0/t1/t2 are now saved and may be used freely.
    csrr t0, mstatus
    csrr t1, mepc
    sd t0, 32*8(sp)
    sd t1, 33*8(sp)
    # read user stack from mscratch and save it on the kernel stack
    csrr t2, mscratch
    sd t2, 2*8(sp)
    # set input argument of trap_handler(cx: &mut TrapContext)
    mv a0, sp
    call trap_handler


__traps_return:
    # case1: start running app by __restore
    # case2: back to U after handling trap
    # a0 可能指向被中断任务，也可能指向调度器选中的另一个任务。
    # 从这里开始，sp 所指的 TrapContext 决定最终恢复哪个任务。
    mv sp, a0
    # now sp->kernel stack(after allocated), mscratch->user stack
    # restore mstatus/mepc
    ld t0, 32*8(sp)
    ld t1, 33*8(sp)
    ld t2, 2*8(sp)
    csrw mstatus, t0
    csrw mepc, t1
    csrw mscratch, t2
    # restore general-purpuse registers except sp/tp
    ld x1, 1*8(sp)
    ld x3, 3*8(sp)
    .set n, 5
    .rept 27
        LOAD_REG %n
        .set n, n+1
    .endr
    # 关键：不能直接通过当前 sp 释放栈帧，因为它现在属于“目标任务”，
    # 而不是本次 trap 最初使用的 M-mode 栈。__trap_frame_pointer 保存的是
    # 原始 trap 帧地址；加回帧大小后恢复 M-mode 栈顶。
    # 最后 csrrw 让 sp=目标任务用户栈、mscratch=M-mode 栈顶，再 mret。
    # tp(x4) 只作临时寄存器使用，因此不纳入本实验的 TrapContext。
    la tp, __trap_frame_pointer
    ld tp, 0(tp)
    addi tp, tp, 34*8
    csrrw sp, mscratch, tp
    mret

.section .bss
.align 3
.globl __trap_frame_pointer
__trap_frame_pointer:
    .dword 0
