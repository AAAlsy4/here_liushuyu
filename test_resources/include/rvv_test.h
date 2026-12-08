#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * ch7：RVV 整数算子与指令测试辅助函数。
 *
 * 所有内嵌汇编都显式指定 SEW/LMUL、负载/存储和运算指令，方便区分“C 层
 * 算法是否正确”和“模拟器是否实现了对应 RVV 指令”。点积与 4x4 GEMM 是本
 * 次汇报的核心；其余 wrapper 用于扩充指令覆盖。
 */

static inline void rvv_enable(void) {
    uintptr_t mstatus;
    asm volatile("csrr %0, mstatus" : "=r"(mstatus));
    /*
     * mstatus.VS 位于 bit10:9。写 11 表示 vector 状态为 Dirty，既声明本程序
     * 使用向量寄存器，也要求上下文切换时保存/恢复向量状态。HERE 的裸机测试
     * 在执行任何向量指令前先调用本函数。
     */
    mstatus |= (uintptr_t)0x3 << 9;
    asm volatile("csrw mstatus, %0" : : "r"(mstatus) : "memory");
}

static inline size_t rvv_vsetvl_e8m1(size_t avl) {
    size_t vl;
    asm volatile("vsetvli %0, %1, e8, m1, tu, mu" : "=r"(vl) : "r"(avl));
    return vl;
}

static inline size_t rvv_vsetvl_e16m1(size_t avl) {
    size_t vl;
    asm volatile("vsetvli %0, %1, e16, m1, tu, mu" : "=r"(vl) : "r"(avl));
    return vl;
}

static inline size_t rvv_vsetvl_e32m1(size_t avl) {
    size_t vl;
    /*
     * vsetvli 同时配置向量类型并返回实际处理的元素数 vl：
     *   e32 = 32 位元素，m1 = 一个向量寄存器组，tu/mu = tail/mask undisturbed。
     */
    asm volatile("vsetvli %0, %1, e32, m1, tu, mu" : "=r"(vl) : "r"(avl));
    return vl;
}

static inline size_t rvv_vsetvl_e64m1(size_t avl) {
    size_t vl;
    asm volatile("vsetvli %0, %1, e64, m1, tu, mu" : "=r"(vl) : "r"(avl));
    return vl;
}

static inline void rvv_load_i32_v8(const int32_t* src) {
    asm volatile("vle32.v v8, (%0)" : : "r"(src) : "memory");
}

static inline void rvv_load_i32_v16(const int32_t* src) {
    asm volatile("vle32.v v16, (%0)" : : "r"(src) : "memory");
}

static inline void rvv_load_i32_v24(const int32_t* src) {
    asm volatile("vle32.v v24, (%0)" : : "r"(src) : "memory");
}

static inline void rvv_store_i32_v8(int32_t* dst) {
    asm volatile("vse32.v v8, (%0)" : : "r"(dst) : "memory");
}

static inline void rvv_store_i32_v24(int32_t* dst) {
    asm volatile("vse32.v v24, (%0)" : : "r"(dst) : "memory");
}

static inline void rvv_load_i16_v8(const int16_t* src) {
    asm volatile("vle16.v v8, (%0)" : : "r"(src) : "memory");
}

static inline void rvv_store_i16_v8(int16_t* dst) {
    asm volatile("vse16.v v8, (%0)" : : "r"(dst) : "memory");
}

static inline void rvv_load_i8_v8(const int8_t* src) {
    asm volatile("vle8.v v8, (%0)" : : "r"(src) : "memory");
}

static inline void rvv_store_i8_v8(int8_t* dst) {
    asm volatile("vse8.v v8, (%0)" : : "r"(dst) : "memory");
}

#define RVV_WRAP_VV_I32(name, asm_name)                                                  \
    static inline void rvv_##name##_vv_i32(                                              \
        int32_t* dst, const int32_t* lhs, const int32_t* rhs, size_t n) {                \
        while (n) {                                                                      \
            size_t vl = rvv_vsetvl_e32m1(n);                                             \
            rvv_load_i32_v16(lhs);                                                       \
            rvv_load_i32_v8(rhs);                                                        \
            asm volatile(asm_name " v24, v16, v8" ::: "memory");                         \
            rvv_store_i32_v24(dst);                                                      \
            lhs += vl;                                                                   \
            rhs += vl;                                                                   \
            dst += vl;                                                                   \
            n -= vl;                                                                     \
        }                                                                                \
    }

#define RVV_WRAP_VX_I32(name, asm_name)                                                  \
    static inline void rvv_##name##_vx_i32(                                              \
        int32_t* dst, const int32_t* src, int32_t x, size_t n) {                         \
        while (n) {                                                                      \
            size_t vl = rvv_vsetvl_e32m1(n);                                             \
            rvv_load_i32_v8(src);                                                        \
            asm volatile(asm_name " v24, v8, %0" : : "r"(x) : "memory");                 \
            rvv_store_i32_v24(dst);                                                      \
            src += vl;                                                                   \
            dst += vl;                                                                   \
            n -= vl;                                                                     \
        }                                                                                \
    }

#define RVV_WRAP_VI_I32(name, asm_name, imm)                                             \
    static inline void rvv_##name##_vi_i32(int32_t* dst, const int32_t* src, size_t n) { \
        while (n) {                                                                      \
            size_t vl = rvv_vsetvl_e32m1(n);                                             \
            rvv_load_i32_v8(src);                                                        \
            asm volatile(asm_name " v24, v8, " #imm ::: "memory");                       \
            rvv_store_i32_v24(dst);                                                      \
            src += vl;                                                                   \
            dst += vl;                                                                   \
            n -= vl;                                                                     \
        }                                                                                \
    }

RVV_WRAP_VV_I32(add, "vadd.vv")
RVV_WRAP_VV_I32(sub, "vsub.vv")
RVV_WRAP_VV_I32(mul, "vmul.vv")
RVV_WRAP_VV_I32(and, "vand.vv")
RVV_WRAP_VV_I32(or, "vor.vv")
RVV_WRAP_VV_I32(xor, "vxor.vv")
RVV_WRAP_VV_I32(sll, "vsll.vv")
RVV_WRAP_VV_I32(srl, "vsrl.vv")
RVV_WRAP_VV_I32(sra, "vsra.vv")
RVV_WRAP_VV_I32(min, "vmin.vv")
RVV_WRAP_VV_I32(max, "vmax.vv")
RVV_WRAP_VV_I32(minu, "vminu.vv")
RVV_WRAP_VV_I32(maxu, "vmaxu.vv")

RVV_WRAP_VX_I32(add, "vadd.vx")
RVV_WRAP_VX_I32(sub, "vsub.vx")
RVV_WRAP_VX_I32(rsub, "vrsub.vx")
RVV_WRAP_VX_I32(mul, "vmul.vx")
RVV_WRAP_VX_I32(and, "vand.vx")
RVV_WRAP_VX_I32(or, "vor.vx")
RVV_WRAP_VX_I32(xor, "vxor.vx")
RVV_WRAP_VX_I32(sll, "vsll.vx")
RVV_WRAP_VX_I32(srl, "vsrl.vx")
RVV_WRAP_VX_I32(sra, "vsra.vx")

RVV_WRAP_VI_I32(add3, "vadd.vi", 3)
RVV_WRAP_VI_I32(and7, "vand.vi", 7)
RVV_WRAP_VI_I32(or5, "vor.vi", 5)
RVV_WRAP_VI_I32(xor6, "vxor.vi", 6)
RVV_WRAP_VI_I32(sll1, "vsll.vi", 1)
RVV_WRAP_VI_I32(srl1, "vsrl.vi", 1)
RVV_WRAP_VI_I32(sra1, "vsra.vi", 1)

#define RVV_WRAP_MASK_VV_I32(name, asm_name)                                             \
    static inline void rvv_##name##_vv_i32(                                              \
        uint8_t* mask_out, const int32_t* lhs, const int32_t* rhs, size_t n) {           \
        while (n) {                                                                      \
            size_t vl = rvv_vsetvl_e32m1(n);                                             \
            rvv_load_i32_v16(lhs);                                                       \
            rvv_load_i32_v8(rhs);                                                        \
            asm volatile(asm_name " v0, v16, v8\n\tvsm.v v0, (%0)"                       \
                         :                                                               \
                         : "r"(mask_out)                                                 \
                         : "memory");                                                    \
            lhs += vl;                                                                   \
            rhs += vl;                                                                   \
            mask_out += (vl + 7) / 8;                                                    \
            n -= vl;                                                                     \
        }                                                                                \
    }

/* These helpers materialize mask registers with vsm.v. They are useful for
 * ISA coverage once mask load/store is available in the emulator. The runnable
 * smoke tests below use register-local mask producers instead. */
RVV_WRAP_MASK_VV_I32(mseq, "vmseq.vv")
RVV_WRAP_MASK_VV_I32(msne, "vmsne.vv")
RVV_WRAP_MASK_VV_I32(mslt, "vmslt.vv")
RVV_WRAP_MASK_VV_I32(msle, "vmsle.vv")
RVV_WRAP_MASK_VV_I32(msltu, "vmsltu.vv")
RVV_WRAP_MASK_VV_I32(msleu, "vmsleu.vv")

static inline void rvv_merge_vvm_i32(
    int32_t* dst,
    const int32_t* a,
    const int32_t* b,
    const uint8_t* mask,
    size_t n) {
    while (n) {
        size_t vl = rvv_vsetvl_e32m1(n);
        rvv_load_i32_v16(a);
        rvv_load_i32_v8(b);
        asm volatile("vlm.v v0, (%0)\n\tvmerge.vvm v24, v8, v16, v0"
                     :
                     : "r"(mask)
                     : "memory");
        rvv_store_i32_v24(dst);
        a += vl;
        b += vl;
        dst += vl;
        mask += (vl + 7) / 8;
        n -= vl;
    }
}

static inline void
rvv_merge_eq_i32(int32_t* dst, const int32_t* a, const int32_t* b, size_t n) {
    while (n) {
        size_t vl = rvv_vsetvl_e32m1(n);
        rvv_load_i32_v16(a);
        rvv_load_i32_v8(b);
        asm volatile("vmseq.vv v0, v16, v8\n\tvmerge.vvm v24, v8, v16, v0" ::: "memory");
        rvv_store_i32_v24(dst);
        a += vl;
        b += vl;
        dst += vl;
        n -= vl;
    }
}

static inline long rvv_mseq_count_first_i32(
    const int32_t* lhs,
    const int32_t* rhs,
    size_t n,
    long* first_out) {
    long total = 0;
    long first = -1;
    long offset = 0;

    while (n) {
        long count;
        long first_in_chunk;
        size_t vl = rvv_vsetvl_e32m1(n);
        rvv_load_i32_v16(lhs);
        rvv_load_i32_v8(rhs);
        asm volatile("vmseq.vv v0, v16, v8\n\tvcpop.m %0, v0\n\tvfirst.m %1, v0"
                     : "=r"(count), "=r"(first_in_chunk)
                     :
                     : "memory");
        if (first < 0 && first_in_chunk >= 0) {
            first = offset + first_in_chunk;
        }
        total += count;
        offset += (long)vl;
        lhs += vl;
        rhs += vl;
        n -= vl;
    }

    *first_out = first;
    return total;
}

static inline void
rvv_saxpy_i32(int32_t* dst, const int32_t* x, const int32_t* y, int32_t a, size_t n) {
    while (n) {
        size_t vl = rvv_vsetvl_e32m1(n);
        rvv_load_i32_v8(x);
        rvv_load_i32_v16(y);
        asm volatile("vmul.vx v8, v8, %0\n\tvadd.vv v24, v8, v16" : : "r"(a) : "memory");
        rvv_store_i32_v24(dst);
        x += vl;
        y += vl;
        dst += vl;
        n -= vl;
    }
}

/*
 * INT32 点积：按硬件 VL 分块处理任意长度 n。
 *
 * 每个分块执行下面这条数据通路：
 *   vle32.v A, vle32.v B -> vmul.vv -> vredsum.vs -> vmv.x.s
 *
 * v24 同时作为规约种子和目标。先清零 v24，再执行
 *   vredsum.vs v24, v8, v24
 * 即 v24[0] = v24[0] + sum(v8[0..vl-1])。
 * 各分块结果按 uint32_t 回绕累加，最终与标量参考实现的补码结果一致。
 */
static inline int32_t
vector_dot_product_int32(const int32_t* a, const int32_t* b, size_t n) {
    uint32_t sum = 0;

    if (n == 0)
        return 0;

    while (n) {
        size_t vl;
        int32_t chunk_sum;
        /*
         * ta/ma 表示 tail/mask agnostic，适合这种“只消费当前 vl 个元素”的
         * 临时向量。输出约束使用 =&r，防止编译器把 vl 和 chunk_sum 分配到
         * 会在汇编内部被覆盖的输入寄存器。
         */
        asm volatile(
            "vsetvli %0, %2, e32, m1, ta, ma\n\t"
            "vle32.v v8, (%3)\n\t"
            "vle32.v v16, (%4)\n\t"
            "vmul.vv v8, v8, v16\n\t"
            "vmv.v.i v24, 0\n\t"
            "vredsum.vs v24, v8, v24\n\t"
            "vmv.x.s %1, v24"
            : "=&r"(vl), "=&r"(chunk_sum)
            : "r"(n), "r"(a), "r"(b)
            : "memory");
        sum += (uint32_t)chunk_sum;
        a += vl;
        b += vl;
        n -= vl;
    }

    return (int32_t)sum;
}

/*
 * 行主序 4x4 INT32 矩阵乘法 C = A * B。
 *
 * 标量公式是 C[i][j] += A[i][k] * B[k][j]。这里固定 k，把 B 的第 k 行整体
 * 装入 v8，用 vmul.vx 让该行每个元素乘以同一个 A[i][k]，再通过 vadd.vv
 * 累加到 v24。因此内层 j 的 4 次标量运算被压成一组向量运算。
 */
static inline void
vector_gemm_4x4_int32(int32_t* c, const int32_t* a, const int32_t* b) {
    size_t vl;
    asm volatile("vsetvli %0, %1, e32, m1, ta, ma" : "=r"(vl) : "r"((size_t)4));
    if (vl != 4)
        return;

    for (size_t i = 0; i < 4; ++i) {
        /* v24 保存 C 当前行的 4 个累加器，每换一行都重新清零。 */
        asm volatile("vmv.v.i v24, 0" ::: "memory");
        for (size_t k = 0; k < 4; ++k) {
            int32_t scalar = a[i * 4 + k];
            const int32_t* b_row = b + k * 4;
            asm volatile(
                "vle32.v v8, (%0)\n\t"
                /* v8[i] = B[k][i] * A[i][k]，随后与当前 C 行向量累加。 */
                "vmul.vx v8, v8, %1\n\t"
                "vadd.vv v24, v24, v8"
                :
                : "r"(b_row), "r"(scalar)
                : "memory");
        }
        /* k 循环结束后，整行 C 的 4 个元素已同时算好，一次向量存储写回。 */
        asm volatile("vse32.v v24, (%0)" : : "r"(c + i * 4) : "memory");
    }
}

static inline void
rvv_dot_i32(int32_t* tmp, const int32_t* a, const int32_t* b, size_t n) {
    while (n) {
        size_t vl = rvv_vsetvl_e32m1(n);
        rvv_load_i32_v8(a);
        rvv_load_i32_v16(b);
        asm volatile("vmul.vv v24, v8, v16" ::: "memory");
        rvv_store_i32_v24(tmp);
        a += vl;
        b += vl;
        tmp += vl;
        n -= vl;
    }
}

static inline void rvv_slideup1_i32(int32_t* dst, const int32_t* src, size_t n) {
    size_t vl = rvv_vsetvl_e32m1(n);
    rvv_load_i32_v8(src);
    asm volatile("vmv.v.i v24, 0\n\tvslideup.vi v24, v8, 1" ::: "memory");
    rvv_store_i32_v24(dst);
}

static inline void rvv_slidedown1_i32(int32_t* dst, const int32_t* src, size_t n) {
    size_t vl = rvv_vsetvl_e32m1(n);
    rvv_load_i32_v8(src);
    asm volatile("vslidedown.vi v24, v8, 1" ::: "memory");
    rvv_store_i32_v24(dst);
}

static inline void
rvv_gather_i32(int32_t* dst, const int32_t* src, const uint32_t* index, size_t n) {
    while (n) {
        size_t vl = rvv_vsetvl_e32m1(n);
        rvv_load_i32_v8(src);
        asm volatile("vle32.v v16, (%0)\n\tvrgather.vv v24, v8, v16"
                     :
                     : "r"(index)
                     : "memory");
        rvv_store_i32_v24(dst);
        dst += vl;
        index += vl;
        n -= vl;
    }
}

static inline void rvv_narrow_shift_i32_to_i16_m2(
    int16_t* dst,
    const int32_t* src,
    uint32_t shift,
    size_t n) {
    while (n) {
        size_t vl;
        asm volatile("vsetvli %0, %3, e32, m2, tu, mu\n\t"
                     "vle32.v v8, (%1)\n\t"
                     "vsetvli %0, %3, e16, m1, tu, mu\n\t"
                     "vnsra.wx v24, v8, %2\n\t"
                     "vse16.v v24, (%4)"
                     : "=&r"(vl)
                     : "r"(src), "r"(shift), "r"(n), "r"(dst)
                     : "memory");
        src += vl;
        dst += vl;
        n -= vl;
    }
}

static inline void
rvv_move_scalar_pair_i32(int32_t* dst, const int32_t* src, int32_t value) {
    int32_t out;
    rvv_vsetvl_e32m1(1);
    rvv_load_i32_v8(src);
    asm volatile("vmv.s.x v8, %1\n\tvmv.x.s %0, v8" : "=r"(out) : "r"(value) : "memory");
    asm volatile("sw %0, 0(%1)" : : "r"(out), "r"(dst) : "memory");
}

static inline long rvv_mask_cpop_first(const uint8_t* mask, size_t n, long* first_out) {
    long count;
    long first;
    rvv_vsetvl_e8m1(n);
    asm volatile("vlm.v v8, (%2)\n\tvcpop.m %0, v8\n\tvfirst.m %1, v8"
                 : "=r"(count), "=r"(first)
                 : "r"(mask)
                 : "memory");
    *first_out = first;
    return count;
}
