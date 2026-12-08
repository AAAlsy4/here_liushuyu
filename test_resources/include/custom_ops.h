#ifndef CUSTOM_OPS_H
#define CUSTOM_OPS_H

#include <stdint.h>

/*
 * ch2/ch3：四条 custom-0 打包 8 位整数指令的 C 封装。
 *
 * GNU 汇编器 .insn r 的字段顺序为：
 *     opcode, funct3, funct7, rd, rs1, rs2
 *
 * 本实验固定 opcode=0x0b、funct3=0，用 funct7 选择具体运算：
 *     0=PADD8, 1=PSUB8, 2=PMINU8, 3=PMAXU8
 *
 * 输入和输出声明为 uint32_t，是为了在 C 层明确只关注低 32 位中的
 * 4 个 8 位通道；模拟器执行逻辑本身按 XLEN/8 个通道统一实现。
 */

static inline uint32_t padd8(uint32_t a, uint32_t b) {
    uint32_t result;
    /* funct7=0：4 个字节通道分别做无符号回绕加法。 */
    asm volatile(
        ".insn r 0x0b, 0, 0, %0, %1, %2"
        : "=r"(result)
        : "r"(a), "r"(b)
    );
    return result;
}

static inline uint32_t psub8(uint32_t a, uint32_t b) {
    uint32_t result;
    /* funct7=1：4 个字节通道分别做无符号回绕减法，通道间不借位。 */
    asm volatile(
        ".insn r 0x0b, 0, 1, %0, %1, %2"
        : "=r"(result)
        : "r"(a), "r"(b)
    );
    return result;
}

static inline uint32_t pminu8(uint32_t a, uint32_t b) {
    uint32_t result;
    /* funct7=2：每个字节通道独立取无符号最小值。 */
    asm volatile(
        ".insn r 0x0b, 0, 2, %0, %1, %2"
        : "=r"(result)
        : "r"(a), "r"(b)
    );
    return result;
}

static inline uint32_t pmaxu8(uint32_t a, uint32_t b) {
    uint32_t result;
    /* funct7=3：每个字节通道独立取无符号最大值。 */
    asm volatile(
        ".insn r 0x0b, 0, 3, %0, %1, %2"
        : "=r"(result)
        : "r"(a), "r"(b)
    );
    return result;
}

#endif // CUSTOM_OPS_H
