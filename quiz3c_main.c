// quiz3c_main.c
#include <stdint.h>
#include <stddef.h>   // for size_t

#define printstr(ptr, length)                   \
    do {                                        \
        asm volatile(                           \
            "mv a1, %0\n"       /* a1 = ptr   */\
            "mv a2, %1\n"       /* a2 = len   */\
            "li a0, 1\n"        /* fd = 1     */\
            "li a7, 64\n"       /* SYS_write  */\
            "ecall\n"                          \
            :                                   \
            : "r"(ptr), "r"(length)             \
            : "a0", "a1", "a2", "a7", "memory");\
    } while (0)

#define TEST_OUTPUT(msg, length) printstr(msg, length)

#define TEST_LOGGER(msg)                     \
    {                                        \
        char _msg[] = msg;                   \
        TEST_OUTPUT(_msg, sizeof(_msg) - 1); \
    }
#define DETAILED_OUTPUT 1   // baseline = 1, optimized = 0



extern uint64_t get_cycles(void);
extern uint64_t get_instret(void);


/* Bare metal memcpy implementation */
void *memcpy(void *dest, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *) dest;
    const uint8_t *s = (const uint8_t *) src;
    while (n--)
        *d++ = *s++;
    return dest;
}

/* Software division for RV32I (no M extension) */
static unsigned long udiv(unsigned long dividend, unsigned long divisor)
{
    if (divisor == 0)
        return 0;

    unsigned long quotient = 0;
    unsigned long remainder = 0;

    for (int i = 31; i >= 0; i--) {
        remainder <<= 1;
        remainder |= (dividend >> i) & 1;

        if (remainder >= divisor) {
            remainder -= divisor;
            quotient |= (1UL << i);
        }
    }

    return quotient;
}

static unsigned long umod(unsigned long dividend, unsigned long divisor)
{
    if (divisor == 0)
        return 0;

    unsigned long remainder = 0;

    for (int i = 31; i >= 0; i--) {
        remainder <<= 1;
        remainder |= (dividend >> i) & 1;

        if (remainder >= divisor) {
            remainder -= divisor;
        }
    }

    return remainder;
}

/* Software multiplication for RV32I (no M extension) */
static uint32_t umul(uint32_t a, uint32_t b)
{
    uint32_t result = 0;
    while (b) {
        if (b & 1)
            result += a;
        a <<= 1;
        b >>= 1;
    }
    return result;
}

/* Provide __mulsi3 for GCC */
uint32_t __mulsi3(uint32_t a, uint32_t b)
{
    return umul(a, b);
}

/* Simple integer to hex string conversion */
static void print_hex(unsigned long val)
{
    char buf[20];
    char *p = buf + sizeof(buf) - 1;
    *p = '\n';
    p--;

    if (val == 0) {
        *p = '0';
        p--;
    } else {
        while (val > 0) {
            int digit = val & 0xf;
            *p = (digit < 10) ? ('0' + digit) : ('a' + digit - 10);
            p--;
            val >>= 4;
        }
    }

    p++;
    printstr(p, (buf + sizeof(buf) - p));
}

/* Simple integer to decimal string conversion */
static void print_dec(unsigned long val)
{
    char buf[20];
    char *p = buf + sizeof(buf) - 1;
    *p = '\n';
    p--;

    if (val == 0) {
        *p = '0';
        p--;
    } else {
        while (val > 0) {
            *p = '0' + umod(val, 10);
            p--;
            val = udiv(val, 10);
        }
    }

    p++;
    printstr(p, (buf + sizeof(buf) - p));
}

// Newton iteration: `new_y = y * (3/2 - x * y^2 / 2)`

static void newton_step(uint32_t *rec_inv_sqrt, uint32_t x)
{
    uint32_t invsqrt, invsqrt2;
    uint64_t val;

    invsqrt  = *rec_inv_sqrt;                    /* Dereference pointer */
    invsqrt2 = ((uint64_t)invsqrt * invsqrt) >> 32;
    val      = (3LL << 32) - ((uint64_t)x * invsqrt2);

    val >>= 2;                                   /* Avoid overflow in following multiply */
    val  = (val * invsqrt) >> 31;                /* Right shift by 31 = (32 - 2 + 1) */

    *rec_inv_sqrt = (uint32_t)val;
}

/* Lookup Table Initial Estimate: Q16.16 fixed-point values of 1/sqrt(2^exp) */
static const uint32_t rsqrt_table[32] = {
    65536u, 46341u, 32768u, 23170u, 16384u,
    11585u,  8192u,  5793u,  4096u,  2896u,
     2048u,  1448u,  1024u,   724u,   512u,
      362u,   256u,   181u,   128u,    90u,
       64u,    45u,    32u,    23u,    16u,
       11u,     8u,     6u,     4u,     3u,
        2u,     1u
};

/* Count leading zeros helper (x != 0) */
static int clz32(uint32_t x)
{
#if defined(__GNUC__)
    return __builtin_clz(x);
#else
    int n = 0;
    while ((x & 0x80000000u) == 0) {
        n++;
        x <<= 1;
    }
    return n;
#endif
}

/* Fast reciprocal square root in Q16.16 fixed-point. */
static uint32_t fast_rsqrt(uint32_t x)
{
    if (x == 0)
        return 0;

   
    int exp = 31 - clz32(x);

   
    uint32_t y_base = rsqrt_table[exp];
    uint32_t y_next = (exp < 31) ? rsqrt_table[exp + 1] : 0;

  
    //  fraction = ((x - 2^exp) / 2^exp) ，use Q0.16 fixed-point
    
    uint32_t frac = (uint32_t)((((uint64_t)x - (1ULL << exp)) << 16) >> exp);
    uint32_t delta = y_base - y_next;
    uint32_t y = y_base - (uint32_t)(((uint64_t)delta * frac) >> 16);

    /*
     *    y_{n+1} = y_n * (3/2 - x * y_n^2 / 2)
     *      y2  = (y * y)
     *      xy2 = (x * y2) >> 16
     *      y   = (y * ((3<<16) - xy2)) >> 17
     */
    for (int i = 0; i < 2; ++i) {
        uint64_t y2   = (uint64_t)y * y;           // Q16.16 * Q16.16 -> Q32.32
        uint64_t xy2  = ((uint64_t)x * y2) >> 16;  // x * y^2 / 2^16
        uint64_t t    = ((uint64_t)3 << 16) - xy2; // (3<<16) - xy2
        uint64_t prod = (uint64_t)y * t;           // Q16.16 * Q16.16 -> Q32.32
        y = (uint32_t)(prod >> 17);                // /2 and then scaling
    }

    return y;  // Q16.16  1/sqrt(x)
}
static volatile uint32_t rsqrt_sink;


int main(void)
{
    uint64_t start_cycles, end_cycles, cycles_elapsed;
    uint64_t start_instret, end_instret, instret_elapsed;

    
    TEST_LOGGER("\n=== Test: fast_rsqrt (Q16.16) ===\n\n");

    start_cycles = get_cycles();
    start_instret = get_instret();

    const uint32_t xs[] = {1, 2, 3, 4, 16, 100, 1000, 65535};
    const int N = sizeof(xs) / sizeof(xs[0]);
    uint32_t checksum = 0;   // Used to accumulate all the y values so they won’t be optimized away.
    
    for (int i = 0; i < N; ++i) {
        uint32_t x = xs[i];
        uint32_t y = fast_rsqrt(x);
        checksum ^= y;   // XOR the result each time to force the compiler to keep the computation.

        
    #if DETAILED_OUTPUT
        TEST_LOGGER("  x = ");
        print_dec(x);
        TEST_LOGGER(", rsqrt(x) = ");
        if (x == 1)
            y = 65536u;   // Q16.16  1.0
        print_dec(y);
        TEST_LOGGER("\n");
    #endif
    }
    
    // Write the checksum into a volatile variable so the loop’s computations are preserved for the entire run.
    rsqrt_sink = checksum;


    end_cycles = get_cycles();
    end_instret = get_instret();
    cycles_elapsed = end_cycles - start_cycles;
    instret_elapsed = end_instret - start_instret;

    TEST_LOGGER("  Cycles: ");
    print_dec((unsigned long) cycles_elapsed);
    TEST_LOGGER("  Instructions: ");
    print_dec((unsigned long) instret_elapsed);
    TEST_LOGGER("\n");

    TEST_LOGGER("\n=== Tests done ===\n\n");

    

    return 0;
}
