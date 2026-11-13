#include "io.h"
#include "power.h"
#include "rvv_test.h"
#include <stddef.h>
#include <stdint.h>

static void
scalar_gemm_4x4_i32(int32_t* c, const int32_t* a, const int32_t* b) {
    for (size_t i = 0; i < 4; ++i) {
        for (size_t j = 0; j < 4; ++j) {
            int32_t sum = 0;
            for (size_t k = 0; k < 4; ++k)
                sum += a[i * 4 + k] * b[k * 4 + j];
            c[i * 4 + j] = sum;
        }
    }
}

static int
check_matrix_i32(
    const char* name,
    const int32_t* got,
    const int32_t* expected,
    size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (got[i] != expected[i]) {
            printf(
                "%s mismatch at %ld: got %ld expected %ld\n", name, (long)i, (long)got[i],
                (long)expected[i]);
            return 0;
        }
    }
    return 1;
}

int main(void) {
    TEST_START(__BASE_FILE__);
    rvv_enable();

    static int32_t a[4][4] = {
        { 1, 2, 3, 4 },
        { -2, 0, 5, 1 },
        { 7, -3, 2, 6 },
        { 4, 1, -1, 8 },
    };
    static int32_t b[4][4] = {
        { 2, -1, 3, 0 },
        { 5, 4, -2, 1 },
        { -3, 2, 1, 7 },
        { 6, 0, 4, -5 },
    };
    static int32_t expected[4][4];
    static int32_t got[4][4];

    scalar_gemm_4x4_i32(&expected[0][0], &a[0][0], &b[0][0]);
    vector_gemm_4x4_int32(&got[0][0], &a[0][0], &b[0][0]);

    if (!check_matrix_i32("gemm_4x4_i32", &got[0][0], &expected[0][0], 16))
        fail();

    int32_t checksum = 0;
    for (size_t i = 0; i < 16; ++i)
        checksum += (&got[0][0])[i];
    printf("gemm_4x4_i32 checksum: %ld\n", (long)checksum);

    pass();
    return 0;
}
