#include "io.h"
#include "power.h"
#include "trap.h"
#include <stdint.h>

#define TRAP_STACK_SIZE 0x4000
static uint8_t TRAP_STACK[TRAP_STACK_SIZE];
/*
 * TrapContext 始终放在专用 M-mode 栈中。trap.S 负责把 34 个 64 位槽位
 * 填成与 C 结构体完全一致的布局，静态断言会阻止两边布局悄悄漂移。
 */
TrapContext* TRAP_CONTEXT = (TrapContext*)(TRAP_STACK + sizeof(TrapContext));

// 使用 X 宏从同一份 CSR_LIST 生成读写函数，避免编号和函数名重复维护。
#define X(name, addr)                                                                    \
    inline uint64_t read_csr_##name(void) {                                              \
        uint64_t result;                                                                 \
        asm volatile("csrr %0, %1" : "=r"(result) : "i"(addr));                          \
        return result;                                                                   \
    }
CSR_LIST
#undef X

// 使用 X 宏生成写入函数
#define X(name, addr)                                                                    \
    inline void write_csr_##name(uint64_t value) {                                       \
        asm volatile("csrw %0, %1" : : "i"(addr), "r"(value));                           \
    }
CSR_LIST
#undef X

/*
 * 弱定义兜底处理：独立的 trap 测试程序没有自定义 handler 时，只打印
 * mcause/mtval 并跳转到 PowerOff，避免异常后继续执行未知代码。
 */
__attribute__((weak)) void trap_handler(TrapContext* trap_ctx) {
    printf("mcause: %x\n", read_csr_mcause());
    printf("mtval: %x\n", read_csr_mtval());
    trap_ctx->mepc = (uint64_t)(PowerOff);
    __traps_return(trap_ctx);
}

void trap_init() {
    /*
     * mie 决定“哪类中断允许被送到 CPU”，mstatus.MIE 决定 M-mode 的全局
     * 中断开关，两者缺一不可。定时器中断位 MTIE=7，外部中断位 MEIE=11。
     */
    uint64_t mie = 1ull << 7;  // MTIE (machine timer interrupt enable)
    mie |= 1ull << 11;  // MEIE (machine external interrupt enable)
    write_csr_mie(mie);
    uint64_t mstatus = read_csr_mstatus();
    write_csr_mstatus(mstatus | 1 << 3);        // set MIE bit in mstatus
    /*
     * mtvec 指向汇编入口；mscratch 保存 M-mode trap 栈顶。trap.S 进入时
     * 会交换 sp/mscratch，因此用户栈指针不会被 trap 处理代码覆盖。
     */
    write_csr_mtvec((uint64_t)(*__traps_entry));
    write_csr_mscratch((uint64_t)(TRAP_STACK + TRAP_STACK_SIZE));
    /*
     * 记录“本次 trap 最初的 M-mode 栈帧”。任务切换后 a0 可能指向另一个
     * 任务的 TrapContext，返回路径不能再用这个新上下文反推原 M 栈位置。
     */
    __trap_frame_pointer =
        (uint64_t)(TRAP_STACK + TRAP_STACK_SIZE - sizeof(TrapContext));
}
