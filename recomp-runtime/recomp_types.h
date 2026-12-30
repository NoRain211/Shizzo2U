#ifndef DOAXBV_RECOMP_TYPES_H
#define DOAXBV_RECOMP_TYPES_H

#define RECOMP_RUNTIME_NO_GENERATED_MACROS
#include "runtime.h"
#include "xbox_memory_layout.h"
#undef RECOMP_RUNTIME_NO_GENERATED_MACROS

#include <math.h>
#include <string.h>
/* Generated x87 transcendentals. Netplay compares guest state across hosts, so
   the runner links musl_math for identical bits; tests may use the host libm. */
#ifdef RECOMP_PORTABLE_MATH
#include "portable_math.h"
#else
static inline double recomp_sin(double x) { return sin(x); }
static inline double recomp_cos(double x) { return cos(x); }
static inline double recomp_tan(double x) { return tan(x); }
static inline double recomp_atan2(double y, double x) { return atan2(y, x); }
static inline double recomp_log2(double x) { return log2(x); }
static inline double recomp_log1p(double x) { return log1p(x); }
static inline double recomp_expm1(double x) { return expm1(x); }
#endif
/* Tests define RECOMP_HOST_X86=0 on x86 to check the portable lane code. */
#ifndef RECOMP_HOST_X86
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define RECOMP_HOST_X86 1
#else
#define RECOMP_HOST_X86 0
#endif
#endif
#if RECOMP_HOST_X86
#include <xmmintrin.h>
#include <emmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#endif

static RECOMP_ALWAYS_INLINE uint32_t BSWAP32(uint32_t value)
{
    return (value >> 24) | ((value >> 8) & 0x0000ff00u) |
           ((value << 8) & 0x00ff0000u) | (value << 24);
}

/* Generated INT3 sites report their guest site instead of trapping the host. */
#undef __debugbreak
#define __debugbreak() recomp_generated_breakpoint(__FILE__, __LINE__)

typedef RecompFunction recomp_func_t;

recomp_func_t recomp_lookup(uint32_t guest_address);
recomp_func_t recomp_lookup_manual(uint32_t guest_address);
recomp_func_t recomp_lookup_kernel(uint32_t guest_address);
#include <setjmp.h>

jmp_buf *recomp_setjmp_slot(uint32_t buf_va);
int recomp_guest_longjmp(uint32_t buf_va, uint32_t value);

void recomp_debug_service(uint32_t service, uint32_t arg_va);


#define eax recomp_runtime.registers.eax
#define ecx recomp_runtime.registers.ecx
#define edx recomp_runtime.registers.edx
#define ebx recomp_runtime.registers.ebx
#define esi recomp_runtime.registers.esi
#define edi recomp_runtime.registers.edi
#define esp recomp_runtime.registers.esp
#define g_esp esp
#define g_seh_ebp recomp_runtime.registers.ebp
/* The lifter publishes the established frame as g_ebp and re-publishes it
   before calls; g_seh_ebp is the same guest EBP the SEH helper path reads.
   One register, two emitted names. */
#define g_ebp recomp_runtime.registers.ebp
#define g_fp_stack recomp_runtime.fpu_stack
#define g_fp_top recomp_runtime.fpu_top
#define g_fp_control_word recomp_runtime.fpu_control_word
#define g_fp_cmp recomp_runtime.fpu_compare
#define g_fp_cc recomp_runtime.fpu_status_cc
#define g_df recomp_runtime.direction_flag
#define g_eflags recomp_runtime.arithmetic_flags
/* FS state stays outside guest physical allocations, including page zero. */
#define XBOX_FS_BASE XBOX_PCR_BASE
/* Privileged CR4 writes in unstripped XAPI/CRT SSE-enable routines (never called on host). */
static uint32_t recomp_cr4_stub;
#define cr4 recomp_cr4_stub

/* A direct call takes a manual hook over the generated body. Hooks change only
   with boot settings, so each call site keeps its target for the life of the
   process; asking the hook chain on every call cost
   about 9% of the game thread on busy stages. The lifter emits literal va and
   fn for each expansion, so a site's cached target stays valid. Guest code runs
   one thread at a time, so the site's two statics need no lock. */
extern uint32_t recomp_program_lookup_generation;
#define RECOMP_ABI_CALL(va, fn) do { \
    static RecompFunction recomp_site_target; \
    static uint32_t recomp_site_generation; \
    uint32_t recomp_site_boot = recomp_program_lookup_generation; \
    if (RECOMP_UNLIKELY(recomp_site_generation != recomp_site_boot)) { \
        RecompFunction manual = recomp_lookup_manual((uint32_t)(va)); \
        recomp_site_target = manual != NULL ? manual : (fn); \
        recomp_site_generation = recomp_site_boot; \
    } \
    recomp_site_target(); \
} while (0)
#define RECOMP_ICALL_SAFE_AT(address, saved_esp, site) \
    RECOMP_ICALL_SAFE(address, saved_esp)

/* String-instruction step under EFLAGS.DF. */
#define RECOMP_DF_STEP(n) (g_df ? -(int32_t)(n) : (int32_t)(n))

/* Locked read-modify-write. Guest code runs on one host thread, so a plain
   read-compare-write on guest memory is atomic with respect to the guest. */
static inline uint32_t recomp_atomic_add32(uint32_t address, uint32_t value)
{
    uint32_t *slot = recomp_memory_u32(address);
    uint32_t old = *slot;

    *slot = old + value;
    return old;
}
#define RECOMP_ATOMIC_ADD32(pointer, value) \
    recomp_atomic_add32((uint32_t)(uintptr_t)(pointer), (uint32_t)(value))

static inline uint32_t recomp_atomic_cas32(
    uint32_t address, uint32_t compare, uint32_t value)
{
    uint32_t *slot = recomp_memory_u32(address);
    uint32_t old = *slot;

    if (old == compare) {
        *slot = value;
    }
    return old;
}
#define RECOMP_ATOMIC_CAS32(pointer, compare, value) \
    recomp_atomic_cas32((uint32_t)(uintptr_t)(pointer), \
                        (uint32_t)(compare), (uint32_t)(value))

/* Stop on every reached untranslated instruction during initial bring-up. */
void recomp_unimpl(const char *text, uint32_t va);
#define RECOMP_UNIMPL(text, va) recomp_unimpl((text), (va))

/* rdtsc at the Xbox CPU clock, 733.33 MHz. */
uint64_t xbox_ReadTimeStampCounter(void);

/* x87 precision control (control word bits 8-9), using recomp_fp_round24 from runtime.h. */
#define RECOMP_FP_PC(x) \
    ((g_fp_control_word & 0x300u) ? (double)(x) : recomp_fp_round24(x))
/* RECOMP_FCMP result as status-word C3/C2/C0. */
#define RECOMP_FCMP_CC(c) ((uint16_t)((c) == 2 ? 0x4500u : (c) < 0 ? 0x0100u \
                                      : (c) > 0 ? 0u : 0x4000u))

static inline uint16_t recomp_fxam(double value)
{
    return (uint16_t)((signbit(value) ? 0x0200u : 0u) |
        (isnan(value) ? 0x0100u : isinf(value) ? 0x0500u :
         value == 0.0 ? 0x4000u : 0x0400u));
}

/* FRNDINT under the guest RC bits (control word bits 10-11), which the
   host rounding mode never sees. */
static inline double recomp_frndint(double value, uint16_t control)
{
    double rounded;

    if (!isfinite(value)) {
        return value;
    }
    switch ((control >> 10) & 3) {
    case 1: rounded = floor(value); break;
    case 2: rounded = ceil(value); break;
    case 3: rounded = trunc(value); break;
    default: {
        double low = floor(value);
        double fraction = value - low;

        rounded = low;
        if (fraction > 0.5 || (fraction == 0.5 && fmod(low, 2.0) != 0.0)) {
            rounded = low + 1.0;
        }
        break;
    }
    }
    return rounded == 0.0 ? copysign(0.0, value) : rounded;
}

/* FIST: guest rounding; out of range stores the integer-indefinite value. */
static inline int64_t recomp_fist(double value, uint16_t control, unsigned bits)
{
    double rounded = recomp_frndint(value, control);
    double limit = ldexp(1.0, (int)bits - 1);

    if (!isfinite(rounded) || rounded < -limit || rounded >= limit) {
        return bits == 64u ? INT64_MIN : -(INT64_C(1) << (bits - 1u));
    }
    return (int64_t)rounded;
}

/* FLD/FSTP tbyte: 64-bit significand with an explicit integer bit, 15-bit
   exponent biased by 16383. The CRT's libm loads its constants this way.
   Ported from the lifter's runtime template. */
static inline double recomp_f80_load(uint64_t mant, uint16_t se)
{
    int e = se & 0x7fff;
    double v = e == 0x7fff ? ((mant << 1) ? NAN : INFINITY)
                           : ldexp((double)mant, e - 16383 - 63);

    return (se & 0x8000u) ? -v : v;
}

static inline uint16_t recomp_f80_store(double v, uint64_t *mant)
{
    union { double d; uint64_t u; } bits;
    uint16_t sign = signbit(v) ? 0x8000u : 0u;
    int e;

    bits.d = v;
    if (v != v) {
        *mant = 0x8000000000000000ull | (bits.u << 11);
        return sign | 0x7fffu;
    }
    if (isinf(v)) {
        *mant = 0x8000000000000000ull;
        return sign | 0x7fffu;
    }
    if (v == 0.0) {
        *mant = 0;
        return sign;
    }
    v = frexp(fabs(v), &e);
    *mant = (uint64_t)(int64_t)ldexp(v, 63) << 1;
    return (uint16_t)(sign | (e + 16382));
}

/* FSIN/FCOS/FSINCOS/FPTAN: an operand of 2^63 or more sets C2 and leaves
   the value and the stack depth unchanged. */
static inline int recomp_fp_trig_in_range(double value)
{
    if (isfinite(value) && fabs(value) >= 9223372036854775808.0) {
        g_fp_cc |= 0x0400u;
        return 0;
    }
    g_fp_cc &= (uint16_t)~0x0400u;
    return 1;
}

/* FSCALE: scale chopped toward zero; clamped so the cast stays defined. */
static inline double recomp_fscale(double value, double scale)
{
    if (isnan(value) || isnan(scale)) {
        return value + scale;
    }
    if (scale == INFINITY) {
        return value == 0.0 ? NAN : copysign(INFINITY, value);
    }
    if (scale == -INFINITY) {
        return isinf(value) ? NAN : copysign(0.0, value);
    }
    return scalbn(value,
        scale > 4096 ? 4096 : scale < -4096 ? -4096 : (int)scale);
}

/* FPREM (chop) and FPREM1 (nearest). C2 stays set while the reduction is
   partial; once complete, C0/C3/C1 carry quotient bits 2/1/0. */
static inline double recomp_fprem(double a, double b, int nearest)
{
    int quotient = 0, ea = 0, eb = 0;
    unsigned q;
    double result;

    if (isfinite(a) && isfinite(b) && a != 0.0 && b != 0.0) {
        frexp(a, &ea);
        frexp(b, &eb);
        if (ea - eb >= 64) {
            g_fp_cc |= 0x0400u;
            return fmod(a, scalbn(b, ea - eb - 32));
        }
    }
    result = remquo(a, b, &quotient);
    q = (unsigned)(quotient < 0 ? -quotient : quotient);
    if (!nearest && result != 0.0 && isfinite(result) &&
        signbit(result) != signbit(a)) {
        result += copysign(fabs(b), a);
        q -= 1u;
    }
    g_fp_cc = (uint16_t)(((q & 4u) << 6) | ((q & 2u) << 13) |
                         ((q & 1u) << 9));
    return result;
}

/* Result of an x87 compare, in the shape the status word wants:
 *   -1 less, 0 equal, 1 greater, 2 unordered (either operand is NaN).
 * The unordered case matters: `fucompp` of a value with itself followed by
 * `test ah, 0x44; jp` is how this era's CRT asks "is this a NaN", and
 * collapsing it to "equal" answers no every time.
 * Ported from the lifter's own runtime template. */
#define RECOMP_FCMP(a, b) \
    (((a) != (a) || (b) != (b)) ? 2 : (a) < (b) ? -1 : (a) > (b) ? 1 : 0)

/* x86 parity flag: 1 when the low byte of the result has an EVEN number of set
 * bits. Used by the x87 float-compare idiom `fnstsw ax; test ah, mask; jp/jnp`,
 * which is how all pre-SSE code branches on a float comparison.
 * Ported from the lifter's own runtime template. */
static RECOMP_ALWAYS_INLINE int recomp_parity8(uint32_t x)
{
    x &= 0xFFu; x ^= x >> 4; x ^= x >> 2; x ^= x >> 1;
    return (int)(~x & 1u);   /* 1 = even parity (PF set) */
}
#define RECOMP_PARITY8(x) recomp_parity8((uint32_t)(x))

#define MEM32(address) (*recomp_memory_u32((uint32_t)(address)))
#define MEM16(address) (*recomp_memory_u16((uint32_t)(address)))
#define MEM8(address) \
    (*(uint8_t *)(void *)recomp_memory_i8((uint32_t)(address)))
#define SMEM32(address) \
    (*(int32_t *)(void *)recomp_memory_u32((uint32_t)(address)))
#define SMEM64(address) \
    (*(int64_t *)(void *)recomp_memory_u64((uint32_t)(address)))
#define SMEM16(address) \
    (*(int16_t *)(void *)recomp_memory_u16((uint32_t)(address)))
#define SMEM8(address) (*recomp_memory_i8((uint32_t)(address)))
#define MEMF(address) \
    (*(float *)(void *)recomp_memory_u32((uint32_t)(address)))
#define MEMD(address) \
    (*(double *)(void *)recomp_memory_u64((uint32_t)(address)))
#define XBOX_PTR(address) ((void *)(uintptr_t)(uint32_t)(address))
#undef memcpy
#define memcpy(destination, source, size) \
    recomp_guest_memcpy_fast( \
        (uint32_t)(uintptr_t)(destination), \
        (uint32_t)(uintptr_t)(source), \
        (size_t)(size))
#undef memset
#define memset(destination, value, size) \
    recomp_guest_memset_fast( \
        (uint32_t)(uintptr_t)(destination), \
        (int)(value), \
        (size_t)(size))

#define ZX8(value) ((uint32_t)(uint8_t)(value))
#define ZX16(value) ((uint32_t)(uint16_t)(value))
#define SX8(value) ((uint32_t)(int32_t)(int8_t)(uint8_t)(value))
#define SX16(value) ((uint32_t)(int32_t)(int16_t)(uint16_t)(value))
#define LO8(value) ((uint8_t)((value) & 0xffu))
#define HI8(value) ((uint8_t)(((value) >> 8) & 0xffu))
/* x86 PF: set when the low byte of the result has an even number of set
   bits. The CRT branches on it after FNSTSW AX; TEST AH, mask. */
#define PARITY8(value) \
    ((((0x9669u >> (((uint8_t)(value) ^ ((uint8_t)(value) >> 4)) & 0xfu)) \
       & 1u)) != 0u)
#define LO16(value) ((uint16_t)((value) & 0xffffu))
#define SET_HI8(value, high) \
    ((value) = ((value) & 0xffff00ffu) | \
               ((uint32_t)(uint8_t)(high) << 8))
#define SET_LO8(value, low) \
    ((value) = ((value) & 0xffffff00u) | (uint32_t)(uint8_t)(low))
#define SET_LO16(value, low) \
    ((value) = ((value) & 0xffff0000u) | ((uint32_t)(uint16_t)(low)))

#define CMP_EQ(a, b) ((uint32_t)(a) == (uint32_t)(b))
#define CMP_NE(a, b) ((uint32_t)(a) != (uint32_t)(b))
#define CMP_B(a, b) ((uint32_t)(a) < (uint32_t)(b))
#define CMP_AE(a, b) ((uint32_t)(a) >= (uint32_t)(b))
#define CMP_BE(a, b) ((uint32_t)(a) <= (uint32_t)(b))
#define CMP_A(a, b) ((uint32_t)(a) > (uint32_t)(b))
/* x86 takes SF from the top bit of the operand width, not from bit 31. The
   generated code hands LO8/HI8/LO16 sub-register reads straight to these
   macros, so recover the operand width and sign-extend at that width. A
   sub-register read zero-extends, so casting it to int32_t would make every
   signed test read as non-negative. */
#define RECOMP_FLAG_WIDTH(a, b) (sizeof(a) < sizeof(b) ? sizeof(a) : sizeof(b))
#define RECOMP_SIGNED(value, width) \
    ((width) == 1u ? (int32_t)(int8_t)(uint8_t)(uint32_t)(value) \
     : (width) == 2u ? (int32_t)(int16_t)(uint16_t)(uint32_t)(value) \
     : (int32_t)(uint32_t)(value))
#define CMP_L(a, b) \
    (RECOMP_SIGNED(a, RECOMP_FLAG_WIDTH(a, b)) < \
     RECOMP_SIGNED(b, RECOMP_FLAG_WIDTH(a, b)))
#define CMP_GE(a, b) \
    (RECOMP_SIGNED(a, RECOMP_FLAG_WIDTH(a, b)) >= \
     RECOMP_SIGNED(b, RECOMP_FLAG_WIDTH(a, b)))
#define CMP_LE(a, b) \
    (RECOMP_SIGNED(a, RECOMP_FLAG_WIDTH(a, b)) <= \
     RECOMP_SIGNED(b, RECOMP_FLAG_WIDTH(a, b)))
#define CMP_G(a, b) \
    (RECOMP_SIGNED(a, RECOMP_FLAG_WIDTH(a, b)) > \
     RECOMP_SIGNED(b, RECOMP_FLAG_WIDTH(a, b)))
#define TEST_Z(a, b) (((uint32_t)(a) & (uint32_t)(b)) == 0u)
#define TEST_NZ(a, b) (((uint32_t)(a) & (uint32_t)(b)) != 0u)
#define TEST_S(a, b) \
    (RECOMP_SIGNED((uint32_t)(a) & (uint32_t)(b), \
                   RECOMP_FLAG_WIDTH(a, b)) < 0)

/* FSAVE's protected-mode image. Only state represented by the double-stack
 * model is restored: CW, TOP, condition codes and eight registers.
 * ponytail: tags, exception bits and instruction/data pointers are not modeled;
 * add explicit x87 environment tracking before relying on those image fields. */
static inline void recomp_fnsave(uint32_t address, int short_env) {
    unsigned stride = short_env ? 2u : 4u;
    unsigned env = 7u * stride;
    unsigned i;
    for (i = 0; i < env; ++i) MEM8(address + i) = 0;
    MEM16(address) = g_fp_control_word;
    MEM16(address + stride) = (uint16_t)((g_fp_top << 11) | g_fp_cc);
    for (i = 0; i < 8; ++i) {
        uint64_t mant;
        uint16_t se = recomp_f80_store(g_fp_stack[(g_fp_top + i) & 7u], &mant);
        uint32_t slot = address + env + 10u * i;
        MEM32(slot) = (uint32_t)mant;
        MEM32(slot + 4) = (uint32_t)(mant >> 32);
        MEM16(slot + 8) = se;
    }
    g_fp_control_word = 0x037fu;
    g_fp_top = 0;
    g_fp_cc = 0;
    g_fp_cmp = 0;
}

static inline void recomp_frstor(uint32_t address, int short_env) {
    unsigned stride = short_env ? 2u : 4u;
    unsigned env = 7u * stride;
    unsigned i;
    uint16_t status = MEM16(address + stride);
    g_fp_control_word = MEM16(address);
    g_fp_top = (status >> 11) & 7u;
    g_fp_cc = status & 0x4700u;
    g_fp_cmp = (g_fp_cc & 0x0400u) ? 2 : (g_fp_cc & 0x4000u) ? 0
        : (g_fp_cc & 0x0100u) ? -1 : 1;
    for (i = 0; i < 8; ++i) {
        uint32_t slot = address + env + 10u * i;
        uint64_t mant = ((uint64_t)MEM32(slot + 4) << 32) | MEM32(slot);
        g_fp_stack[(g_fp_top + i) & 7u] = recomp_f80_load(mant, MEM16(slot + 8));
    }
}

static RECOMP_ALWAYS_INLINE uint32_t ROL32(uint32_t value, unsigned int count)
{
    count &= 31u;
    return count == 0u ? value : (value << count) | (value >> (32u - count));
}

static RECOMP_ALWAYS_INLINE uint32_t ROR32(uint32_t value, unsigned int count)
{
    count &= 31u;
    return count == 0u ? value : (value >> count) | (value << (32u - count));
}

static RECOMP_ALWAYS_INLINE uint8_t ROL8(uint8_t value, int count)
{
    count = (count & 31) % 8;
    return count ? (uint8_t)((value << count) | (value >> (8 - count))) : value;
}

static RECOMP_ALWAYS_INLINE uint8_t ROR8(uint8_t value, int count)
{
    count = (count & 31) % 8;
    return count ? (uint8_t)((value >> count) | (value << (8 - count))) : value;
}

static RECOMP_ALWAYS_INLINE uint16_t ROR16(uint16_t value, int count)
{
    count = (count & 31) % 16;
    return count ? (uint16_t)((value >> count) | (value << (16 - count))) : value;
}

/* RCL/RCR: rotate through carry over width+1 bits; cf carries in and out. */
static inline uint32_t RC_ROT(uint32_t value, unsigned count, int *cf,
                              unsigned width, int left)
{
    unsigned mod = width + 1u;
    uint64_t mask = width >= 32u ? 0xffffffffull : (((uint64_t)1 << width) - 1u);
    uint64_t x = ((uint64_t)(*cf & 1) << width) | ((uint64_t)value & mask);

    count &= 31u;
    if (width < 32u) {
        count %= mod;
    }
    if (count != 0u) {
        x = left ? (x << count) | (x >> (mod - count))
                 : (x >> count) | (x << (mod - count));
        x &= ((uint64_t)1 << mod) - 1u;
    }
    *cf = (int)((x >> width) & 1u);
    return (uint32_t)(x & mask);
}

#define PUSH32(sp, value) do { \
    uint32_t push_value = (uint32_t)(value); \
    (sp) -= 4u; \
    MEM32(sp) = push_value; \
} while (0)
#define POP32(sp, value) do { \
    (value) = MEM32(sp); \
    (sp) += 4u; \
} while (0)
#define RECOMP_ICALL_SAFE(address, saved_esp) do { \
    recomp_dispatch_indirect_site( \
        (uint32_t)(address), (uint32_t)(saved_esp), __FILE__, __LINE__); \
} while (0)
#define RECOMP_ITAIL(address) do { \
    recomp_dispatch_indirect_site( \
        (uint32_t)(address), g_esp, __FILE__, __LINE__); \
} while (0)

/* ── SSE ────────────────────────────────────────────────────────────────
   RecompXmm and the register file live in runtime.h beside the other
   architectural state. These names alias it so generated code can keep
   writing xmm0..xmm7 directly. */
#define xmm0 recomp_runtime.xmm[0]
#define xmm1 recomp_runtime.xmm[1]
#define xmm2 recomp_runtime.xmm[2]
#define xmm3 recomp_runtime.xmm[3]
#define xmm4 recomp_runtime.xmm[4]
#define xmm5 recomp_runtime.xmm[5]
#define xmm6 recomp_runtime.xmm[6]
#define xmm7 recomp_runtime.xmm[7]

/* Packed transfers keep the guest side under the normal address translation,
   so bounds checks, the cached alias, and the APU aperture still apply. The
   register itself is a host local and is addressed as a host pointer. */
#define XMM_MEM(address) recomp_xmm_mem((uint32_t)(address))
#define XMM_STORE(address, reg) \
    recomp_packed_store((uint32_t)(address), &(reg), 16u)
#define XMM_LOAD_LOW(reg, address) \
    recomp_packed_load(&(reg).f[0], (uint32_t)(address), 8u)
#define XMM_STORE_LOW(address, reg) \
    recomp_packed_store((uint32_t)(address), &(reg).f[0], 8u)
#define XMM_LOAD_HIGH(reg, address) \
    recomp_packed_load(&(reg).f[2], (uint32_t)(address), 8u)
#define XMM_STORE_HIGH(address, reg) \
    recomp_packed_store((uint32_t)(address), &(reg).f[2], 8u)

/* Guest RAM inline, as the scalar accessors do; everything else translated. */
static RECOMP_ACCESSOR_INLINE void recomp_packed_load(void *destination, uint32_t source, size_t size)
{
    const uint8_t *memory = recomp_memory_ram(source, size);

    if (memory != NULL) (memcpy)(destination, memory, size);
    else recomp_guest_load(destination, source, size);
}

static RECOMP_ACCESSOR_INLINE void recomp_packed_store(uint32_t destination, const void *source, size_t size)
{
    uint8_t *memory = recomp_memory_ram(destination, size);

    if (memory != NULL) (memcpy)(memory, source, size);
    else recomp_guest_store(destination, source, size);
}

static RECOMP_ACCESSOR_INLINE RecompXmm recomp_xmm_mem(uint32_t address)
{
    RecompXmm value;

    recomp_packed_load(&value, address, 16u);
    return value;
}

static RECOMP_ALWAYS_INLINE RecompXmm XMM_ZERO(void)
{
    RecompXmm value;

    value.u[0] = 0u;
    value.u[1] = 0u;
    value.u[2] = 0u;
    value.u[3] = 0u;
    return value;
}

/* MOVSS from memory zeroes bits 127:32; MOVSS between registers does not. */
static RECOMP_ALWAYS_INLINE RecompXmm XMM_SCALAR(float lane0)
{
    RecompXmm value = XMM_ZERO();

    value.f[0] = lane0;
    return value;
}

static RECOMP_ALWAYS_INLINE RecompXmm XMM_SCALAR_BITS(uint32_t lane0)
{
    RecompXmm value = XMM_ZERO();

    value.u[0] = lane0;
    return value;
}

static RECOMP_ALWAYS_INLINE RecompXmm XMM_SCALAR_DOUBLE(double lane0)
{
    RecompXmm value = XMM_ZERO();

    value.d[0] = lane0;
    return value;
}

#if RECOMP_HOST_X86
static RECOMP_ALWAYS_INLINE __m128 recomp_xmm_to_native(RecompXmm value)
{
    return _mm_loadu_ps(value.f);
}

static RECOMP_ALWAYS_INLINE RecompXmm recomp_xmm_from_native(__m128 value)
{
    RecompXmm r;

    _mm_storeu_ps(r.f, value);
    return r;
}

#define RECOMP_XMM_BINOP(name, intrinsic) \
    static RECOMP_ALWAYS_INLINE RecompXmm name(RecompXmm a, RecompXmm b) \
    { \
        return recomp_xmm_from_native( \
            intrinsic(recomp_xmm_to_native(a), recomp_xmm_to_native(b))); \
    }

RECOMP_XMM_BINOP(XMM_ADD, _mm_add_ps)
RECOMP_XMM_BINOP(XMM_SUB, _mm_sub_ps)
RECOMP_XMM_BINOP(XMM_MUL, _mm_mul_ps)
RECOMP_XMM_BINOP(XMM_DIV, _mm_div_ps)
/* MINPS/MAXPS return the second operand when either input is NaN. */
RECOMP_XMM_BINOP(XMM_MIN, _mm_min_ps)
RECOMP_XMM_BINOP(XMM_MAX, _mm_max_ps)
RECOMP_XMM_BINOP(XMM_AND, _mm_and_ps)
RECOMP_XMM_BINOP(XMM_ANDN, _mm_andnot_ps)
RECOMP_XMM_BINOP(XMM_OR, _mm_or_ps)
RECOMP_XMM_BINOP(XMM_XOR, _mm_xor_ps)
RECOMP_XMM_BINOP(XMM_CMP_EQ, _mm_cmpeq_ps)
RECOMP_XMM_BINOP(XMM_CMP_LT, _mm_cmplt_ps)
RECOMP_XMM_BINOP(XMM_CMP_LE, _mm_cmple_ps)
RECOMP_XMM_BINOP(XMM_CMP_NEQ, _mm_cmpneq_ps)
RECOMP_XMM_BINOP(XMM_UNPACK_LOW, _mm_unpacklo_ps)
RECOMP_XMM_BINOP(XMM_UNPACK_HIGH, _mm_unpackhi_ps)
/* MOVLHPS: destination high half takes the source low half. */
RECOMP_XMM_BINOP(XMM_MOVE_LOW_TO_HIGH, _mm_movelh_ps)
/* MOVHLPS: destination low half takes the source high half. */
RECOMP_XMM_BINOP(XMM_MOVE_HIGH_TO_LOW, _mm_movehl_ps)
#undef RECOMP_XMM_BINOP

/* CMPPS/CMPSS immediate: 0 EQ, 1 LT, 2 LE, 3 UNORD, 4 NEQ, 5 NLT, 6 NLE,
   7 ORD. The negated forms are true when either side is NaN. */
static RECOMP_ALWAYS_INLINE RecompXmm XMM_CMP_PRED(RecompXmm a, RecompXmm b, int predicate)
{
    const __m128 va = recomp_xmm_to_native(a);
    const __m128 vb = recomp_xmm_to_native(b);
    __m128 vr;

    switch (predicate & 7) {
    case 0: vr = _mm_cmpeq_ps(va, vb); break;
    case 1: vr = _mm_cmplt_ps(va, vb); break;
    case 2: vr = _mm_cmple_ps(va, vb); break;
    case 3: vr = _mm_cmpunord_ps(va, vb); break;
    case 4: vr = _mm_cmpneq_ps(va, vb); break;
    case 5: vr = _mm_cmpnlt_ps(va, vb); break;
    case 6: vr = _mm_cmpnle_ps(va, vb); break;
    default: vr = _mm_cmpord_ps(va, vb); break;
    }
    return recomp_xmm_from_native(vr);
}

/* SHUFPS takes the low half from the destination and the high half from the
   source. It is the broadcast in every matrix concatenation. */
/* SHUFPS carries an immediate byte; retain it for the native instruction. */
#define XMM_SHUFFLE(a, b, imm) \
    recomp_xmm_from_native(_mm_shuffle_ps( \
        recomp_xmm_to_native(a), recomp_xmm_to_native(b), (imm)))

static RECOMP_ALWAYS_INLINE uint32_t XMM_MOVEMASK(RecompXmm a)
{
    return (uint32_t)_mm_movemask_ps(recomp_xmm_to_native(a));
}
#else
#define RECOMP_XMM_LANEWISE(name, expression) \
    static RECOMP_ALWAYS_INLINE RecompXmm name(RecompXmm a, RecompXmm b) \
    { \
        RecompXmm r; \
        int i; \
        for (i = 0; i < 4; ++i) { \
            expression; \
        } \
        return r; \
    }

RECOMP_XMM_LANEWISE(XMM_ADD, r.f[i] = a.f[i] + b.f[i])
RECOMP_XMM_LANEWISE(XMM_SUB, r.f[i] = a.f[i] - b.f[i])
RECOMP_XMM_LANEWISE(XMM_MUL, r.f[i] = a.f[i] * b.f[i])
RECOMP_XMM_LANEWISE(XMM_DIV, r.f[i] = a.f[i] / b.f[i])
/* MINPS/MAXPS return the second operand when either input is NaN. */
RECOMP_XMM_LANEWISE(XMM_MIN, r.f[i] = a.f[i] < b.f[i] ? a.f[i] : b.f[i])
RECOMP_XMM_LANEWISE(XMM_MAX, r.f[i] = a.f[i] > b.f[i] ? a.f[i] : b.f[i])
RECOMP_XMM_LANEWISE(XMM_AND, r.u[i] = a.u[i] & b.u[i])
RECOMP_XMM_LANEWISE(XMM_ANDN, r.u[i] = ~a.u[i] & b.u[i])
RECOMP_XMM_LANEWISE(XMM_OR, r.u[i] = a.u[i] | b.u[i])
RECOMP_XMM_LANEWISE(XMM_XOR, r.u[i] = a.u[i] ^ b.u[i])
RECOMP_XMM_LANEWISE(XMM_CMP_EQ, r.u[i] = a.f[i] == b.f[i] ? 0xffffffffu : 0u)
RECOMP_XMM_LANEWISE(XMM_CMP_LT, r.u[i] = a.f[i] < b.f[i] ? 0xffffffffu : 0u)
RECOMP_XMM_LANEWISE(XMM_CMP_LE, r.u[i] = a.f[i] <= b.f[i] ? 0xffffffffu : 0u)
RECOMP_XMM_LANEWISE(XMM_CMP_NEQ, r.u[i] = a.f[i] != b.f[i] ? 0xffffffffu : 0u)

/* CMPPS/CMPSS immediate: 0 EQ, 1 LT, 2 LE, 3 UNORD, 4 NEQ, 5 NLT, 6 NLE,
   7 ORD. The negated forms are true when either side is NaN. */
static RECOMP_ALWAYS_INLINE int recomp_cmp_pred(float a, float b, int predicate)
{
    switch (predicate & 7) {
    case 0: return a == b;
    case 1: return a < b;
    case 2: return a <= b;
    case 3: return a != a || b != b;
    case 4: return !(a == b);
    case 5: return !(a < b);
    case 6: return !(a <= b);
    default: return !(a != a || b != b);
    }
}

static RECOMP_ALWAYS_INLINE RecompXmm XMM_CMP_PRED(RecompXmm a, RecompXmm b, int predicate)
{
    RecompXmm r;

    for (int i = 0; i < 4; ++i) {
        r.u[i] = recomp_cmp_pred(a.f[i], b.f[i], predicate) ? 0xffffffffu : 0u;
    }
    return r;
}

static RECOMP_ALWAYS_INLINE RecompXmm recomp_xmm_shuffle(RecompXmm a, RecompXmm b, unsigned imm)
{
    RecompXmm r;

    r.u[0] = a.u[imm & 3u];
    r.u[1] = a.u[(imm >> 2) & 3u];
    r.u[2] = b.u[(imm >> 4) & 3u];
    r.u[3] = b.u[(imm >> 6) & 3u];
    return r;
}

#define XMM_SHUFFLE(a, b, imm) recomp_xmm_shuffle((a), (b), (unsigned)(imm))

static RECOMP_ALWAYS_INLINE RecompXmm XMM_UNPACK_LOW(RecompXmm a, RecompXmm b)
{
    RecompXmm r;

    r.u[0] = a.u[0];
    r.u[1] = b.u[0];
    r.u[2] = a.u[1];
    r.u[3] = b.u[1];
    return r;
}

static RECOMP_ALWAYS_INLINE RecompXmm XMM_UNPACK_HIGH(RecompXmm a, RecompXmm b)
{
    RecompXmm r;

    r.u[0] = a.u[2];
    r.u[1] = b.u[2];
    r.u[2] = a.u[3];
    r.u[3] = b.u[3];
    return r;
}

/* MOVLHPS: destination high half takes the source low half. */
static RECOMP_ALWAYS_INLINE RecompXmm XMM_MOVE_LOW_TO_HIGH(RecompXmm a, RecompXmm b)
{
    RecompXmm r = a;

    r.u[2] = b.u[0];
    r.u[3] = b.u[1];
    return r;
}

/* MOVHLPS: destination low half takes the source high half. */
static RECOMP_ALWAYS_INLINE RecompXmm XMM_MOVE_HIGH_TO_LOW(RecompXmm a, RecompXmm b)
{
    RecompXmm r = a;

    r.u[0] = b.u[2];
    r.u[1] = b.u[3];
    return r;
}

static RECOMP_ALWAYS_INLINE uint32_t XMM_MOVEMASK(RecompXmm a)
{
    return ((a.u[0] >> 31) & 1u) | ((a.u[1] >> 30) & 2u) |
           ((a.u[2] >> 29) & 4u) | ((a.u[3] >> 28) & 8u);
}
#endif

#if RECOMP_HOST_X86
/* CVTSS2SI rounds under MXCSR (host default: nearest); CVTTSS2SI chops.
   Out of range and NaN give the integer indefinite 0x80000000. */
static RECOMP_ALWAYS_INLINE int32_t MMX_CVT_F2I(float v, int truncate)
{
    return truncate ? _mm_cvttss_si32(_mm_set_ss(v))
                    : _mm_cvtss_si32(_mm_set_ss(v));
}
#else
static RECOMP_ALWAYS_INLINE int32_t MMX_CVT_F2I(float v, int truncate)
{
    /* The default MXCSR rounds to nearest even, as lrintf does under the
       host default rounding mode. */
    if (!(v >= -2147483648.0f && v < 2147483648.0f)) return INT32_MIN;
    return truncate ? (int32_t)v : (int32_t)lrintf(v);
}
#endif

/* RCPSS and RSQRTSS are estimates, and the game's own square root (0x282ef0)
   refines one with a single Newton step, so the estimate's low bits reach
   fight logic (issue #199). Intel's result is 1/x or 1/sqrt(x) at the middle
   of the interval that the top 11 bits select (RCPSS: mantissa; RSQRTSS:
   exponent parity and mantissa), rounded to 12 fraction bits. Computing it
   gives every host the same bits; AMD's instruction and the exact quotient
   differ. They are taken to be the Xbox CPU's, unmeasured on a console.
   Zeros and denormals give infinity; tiny results flush to zero. */
/* Precomputed 12-bit fraction tables for recomp_rcpss and recomp_rsqrtss.
   Indexed by top 11 mantissa bits (rcpss) or exponent parity + top 10
   mantissa bits via (bits >> 13) & 0x7ffu (rsqrtss). */
static const uint16_t recomp_rcpss_lut[2048] = {
    4094u, 4090u, 4086u, 4082u, 4078u, 4074u, 4070u, 4066u, 4062u, 4058u, 4054u, 4050u, 4046u, 4042u, 4038u, 4034u,
    4031u, 4027u, 4023u, 4019u, 4015u, 4011u, 4007u, 4003u, 3999u, 3995u, 3991u, 3987u, 3984u, 3980u, 3976u, 3972u,
    3968u, 3964u, 3960u, 3956u, 3953u, 3949u, 3945u, 3941u, 3937u, 3933u, 3929u, 3926u, 3922u, 3918u, 3914u, 3910u,
    3906u, 3903u, 3899u, 3895u, 3891u, 3887u, 3884u, 3880u, 3876u, 3872u, 3868u, 3865u, 3861u, 3857u, 3853u, 3850u,
    3846u, 3842u, 3838u, 3835u, 3831u, 3827u, 3823u, 3820u, 3816u, 3812u, 3808u, 3805u, 3801u, 3797u, 3794u, 3790u,
    3786u, 3782u, 3779u, 3775u, 3771u, 3768u, 3764u, 3760u, 3757u, 3753u, 3749u, 3746u, 3742u, 3738u, 3735u, 3731u,
    3727u, 3724u, 3720u, 3716u, 3713u, 3709u, 3706u, 3702u, 3698u, 3695u, 3691u, 3687u, 3684u, 3680u, 3677u, 3673u,
    3669u, 3666u, 3662u, 3659u, 3655u, 3652u, 3648u, 3644u, 3641u, 3637u, 3634u, 3630u, 3627u, 3623u, 3619u, 3616u,
    3612u, 3609u, 3605u, 3602u, 3598u, 3595u, 3591u, 3588u, 3584u, 3581u, 3577u, 3574u, 3570u, 3567u, 3563u, 3560u,
    3556u, 3553u, 3549u, 3546u, 3542u, 3539u, 3535u, 3532u, 3528u, 3525u, 3521u, 3518u, 3514u, 3511u, 3508u, 3504u,
    3501u, 3497u, 3494u, 3490u, 3487u, 3483u, 3480u, 3477u, 3473u, 3470u, 3466u, 3463u, 3460u, 3456u, 3453u, 3449u,
    3446u, 3443u, 3439u, 3436u, 3432u, 3429u, 3426u, 3422u, 3419u, 3416u, 3412u, 3409u, 3406u, 3402u, 3399u, 3396u,
    3392u, 3389u, 3385u, 3382u, 3379u, 3375u, 3372u, 3369u, 3366u, 3362u, 3359u, 3356u, 3352u, 3349u, 3346u, 3342u,
    3339u, 3336u, 3332u, 3329u, 3326u, 3323u, 3319u, 3316u, 3313u, 3310u, 3306u, 3303u, 3300u, 3296u, 3293u, 3290u,
    3287u, 3283u, 3280u, 3277u, 3274u, 3271u, 3267u, 3264u, 3261u, 3258u, 3254u, 3251u, 3248u, 3245u, 3242u, 3238u,
    3235u, 3232u, 3229u, 3225u, 3222u, 3219u, 3216u, 3213u, 3210u, 3206u, 3203u, 3200u, 3197u, 3194u, 3191u, 3187u,
    3184u, 3181u, 3178u, 3175u, 3172u, 3168u, 3165u, 3162u, 3159u, 3156u, 3153u, 3150u, 3146u, 3143u, 3140u, 3137u,
    3134u, 3131u, 3128u, 3125u, 3122u, 3118u, 3115u, 3112u, 3109u, 3106u, 3103u, 3100u, 3097u, 3094u, 3091u, 3088u,
    3084u, 3081u, 3078u, 3075u, 3072u, 3069u, 3066u, 3063u, 3060u, 3057u, 3054u, 3051u, 3048u, 3045u, 3042u, 3039u,
    3036u, 3033u, 3030u, 3027u, 3024u, 3021u, 3018u, 3014u, 3011u, 3008u, 3005u, 3002u, 2999u, 2996u, 2993u, 2990u,
    2987u, 2984u, 2982u, 2979u, 2976u, 2973u, 2970u, 2967u, 2964u, 2961u, 2958u, 2955u, 2952u, 2949u, 2946u, 2943u,
    2940u, 2937u, 2934u, 2931u, 2928u, 2925u, 2922u, 2919u, 2916u, 2913u, 2911u, 2908u, 2905u, 2902u, 2899u, 2896u,
    2893u, 2890u, 2887u, 2884u, 2881u, 2879u, 2876u, 2873u, 2870u, 2867u, 2864u, 2861u, 2858u, 2855u, 2853u, 2850u,
    2847u, 2844u, 2841u, 2838u, 2835u, 2832u, 2830u, 2827u, 2824u, 2821u, 2818u, 2815u, 2812u, 2810u, 2807u, 2804u,
    2801u, 2798u, 2795u, 2793u, 2790u, 2787u, 2784u, 2781u, 2778u, 2776u, 2773u, 2770u, 2767u, 2764u, 2762u, 2759u,
    2756u, 2753u, 2750u, 2748u, 2745u, 2742u, 2739u, 2737u, 2734u, 2731u, 2728u, 2725u, 2723u, 2720u, 2717u, 2714u,
    2712u, 2709u, 2706u, 2703u, 2701u, 2698u, 2695u, 2692u, 2690u, 2687u, 2684u, 2681u, 2679u, 2676u, 2673u, 2670u,
    2668u, 2665u, 2662u, 2659u, 2657u, 2654u, 2651u, 2649u, 2646u, 2643u, 2640u, 2638u, 2635u, 2632u, 2630u, 2627u,
    2624u, 2622u, 2619u, 2616u, 2614u, 2611u, 2608u, 2606u, 2603u, 2600u, 2597u, 2595u, 2592u, 2589u, 2587u, 2584u,
    2581u, 2579u, 2576u, 2574u, 2571u, 2568u, 2566u, 2563u, 2560u, 2558u, 2555u, 2552u, 2550u, 2547u, 2544u, 2542u,
    2539u, 2537u, 2534u, 2531u, 2529u, 2526u, 2524u, 2521u, 2518u, 2516u, 2513u, 2511u, 2508u, 2505u, 2503u, 2500u,
    2498u, 2495u, 2492u, 2490u, 2487u, 2485u, 2482u, 2479u, 2477u, 2474u, 2472u, 2469u, 2467u, 2464u, 2461u, 2459u,
    2456u, 2454u, 2451u, 2449u, 2446u, 2444u, 2441u, 2438u, 2436u, 2433u, 2431u, 2428u, 2426u, 2423u, 2421u, 2418u,
    2416u, 2413u, 2411u, 2408u, 2406u, 2403u, 2401u, 2398u, 2395u, 2393u, 2390u, 2388u, 2385u, 2383u, 2380u, 2378u,
    2375u, 2373u, 2370u, 2368u, 2365u, 2363u, 2361u, 2358u, 2356u, 2353u, 2351u, 2348u, 2346u, 2343u, 2341u, 2338u,
    2336u, 2333u, 2331u, 2328u, 2326u, 2323u, 2321u, 2319u, 2316u, 2314u, 2311u, 2309u, 2306u, 2304u, 2301u, 2299u,
    2297u, 2294u, 2292u, 2289u, 2287u, 2284u, 2282u, 2280u, 2277u, 2275u, 2272u, 2270u, 2267u, 2265u, 2263u, 2260u,
    2258u, 2255u, 2253u, 2251u, 2248u, 2246u, 2243u, 2241u, 2239u, 2236u, 2234u, 2231u, 2229u, 2227u, 2224u, 2222u,
    2220u, 2217u, 2215u, 2212u, 2210u, 2208u, 2205u, 2203u, 2201u, 2198u, 2196u, 2193u, 2191u, 2189u, 2186u, 2184u,
    2182u, 2179u, 2177u, 2175u, 2172u, 2170u, 2168u, 2165u, 2163u, 2161u, 2158u, 2156u, 2154u, 2151u, 2149u, 2147u,
    2144u, 2142u, 2140u, 2137u, 2135u, 2133u, 2130u, 2128u, 2126u, 2124u, 2121u, 2119u, 2117u, 2114u, 2112u, 2110u,
    2107u, 2105u, 2103u, 2101u, 2098u, 2096u, 2094u, 2091u, 2089u, 2087u, 2085u, 2082u, 2080u, 2078u, 2075u, 2073u,
    2071u, 2069u, 2066u, 2064u, 2062u, 2060u, 2057u, 2055u, 2053u, 2051u, 2048u, 2046u, 2044u, 2042u, 2039u, 2037u,
    2035u, 2033u, 2030u, 2028u, 2026u, 2024u, 2021u, 2019u, 2017u, 2015u, 2013u, 2010u, 2008u, 2006u, 2004u, 2001u,
    1999u, 1997u, 1995u, 1993u, 1990u, 1988u, 1986u, 1984u, 1982u, 1979u, 1977u, 1975u, 1973u, 1971u, 1968u, 1966u,
    1964u, 1962u, 1960u, 1957u, 1955u, 1953u, 1951u, 1949u, 1947u, 1944u, 1942u, 1940u, 1938u, 1936u, 1934u, 1931u,
    1929u, 1927u, 1925u, 1923u, 1921u, 1918u, 1916u, 1914u, 1912u, 1910u, 1908u, 1906u, 1903u, 1901u, 1899u, 1897u,
    1895u, 1893u, 1891u, 1888u, 1886u, 1884u, 1882u, 1880u, 1878u, 1876u, 1873u, 1871u, 1869u, 1867u, 1865u, 1863u,
    1861u, 1859u, 1857u, 1854u, 1852u, 1850u, 1848u, 1846u, 1844u, 1842u, 1840u, 1838u, 1835u, 1833u, 1831u, 1829u,
    1827u, 1825u, 1823u, 1821u, 1819u, 1817u, 1815u, 1813u, 1810u, 1808u, 1806u, 1804u, 1802u, 1800u, 1798u, 1796u,
    1794u, 1792u, 1790u, 1788u, 1786u, 1784u, 1781u, 1779u, 1777u, 1775u, 1773u, 1771u, 1769u, 1767u, 1765u, 1763u,
    1761u, 1759u, 1757u, 1755u, 1753u, 1751u, 1749u, 1747u, 1745u, 1743u, 1741u, 1739u, 1737u, 1734u, 1732u, 1730u,
    1728u, 1726u, 1724u, 1722u, 1720u, 1718u, 1716u, 1714u, 1712u, 1710u, 1708u, 1706u, 1704u, 1702u, 1700u, 1698u,
    1696u, 1694u, 1692u, 1690u, 1688u, 1686u, 1684u, 1682u, 1680u, 1678u, 1676u, 1674u, 1672u, 1670u, 1668u, 1666u,
    1664u, 1662u, 1660u, 1658u, 1657u, 1655u, 1653u, 1651u, 1649u, 1647u, 1645u, 1643u, 1641u, 1639u, 1637u, 1635u,
    1633u, 1631u, 1629u, 1627u, 1625u, 1623u, 1621u, 1619u, 1617u, 1615u, 1613u, 1612u, 1610u, 1608u, 1606u, 1604u,
    1602u, 1600u, 1598u, 1596u, 1594u, 1592u, 1590u, 1588u, 1586u, 1584u, 1583u, 1581u, 1579u, 1577u, 1575u, 1573u,
    1571u, 1569u, 1567u, 1565u, 1563u, 1561u, 1560u, 1558u, 1556u, 1554u, 1552u, 1550u, 1548u, 1546u, 1544u, 1542u,
    1541u, 1539u, 1537u, 1535u, 1533u, 1531u, 1529u, 1527u, 1525u, 1524u, 1522u, 1520u, 1518u, 1516u, 1514u, 1512u,
    1510u, 1509u, 1507u, 1505u, 1503u, 1501u, 1499u, 1497u, 1495u, 1494u, 1492u, 1490u, 1488u, 1486u, 1484u, 1482u,
    1481u, 1479u, 1477u, 1475u, 1473u, 1471u, 1470u, 1468u, 1466u, 1464u, 1462u, 1460u, 1458u, 1457u, 1455u, 1453u,
    1451u, 1449u, 1447u, 1446u, 1444u, 1442u, 1440u, 1438u, 1436u, 1435u, 1433u, 1431u, 1429u, 1427u, 1426u, 1424u,
    1422u, 1420u, 1418u, 1416u, 1415u, 1413u, 1411u, 1409u, 1407u, 1406u, 1404u, 1402u, 1400u, 1398u, 1397u, 1395u,
    1393u, 1391u, 1389u, 1388u, 1386u, 1384u, 1382u, 1380u, 1379u, 1377u, 1375u, 1373u, 1372u, 1370u, 1368u, 1366u,
    1364u, 1363u, 1361u, 1359u, 1357u, 1356u, 1354u, 1352u, 1350u, 1348u, 1347u, 1345u, 1343u, 1341u, 1340u, 1338u,
    1336u, 1334u, 1333u, 1331u, 1329u, 1327u, 1326u, 1324u, 1322u, 1320u, 1319u, 1317u, 1315u, 1313u, 1312u, 1310u,
    1308u, 1306u, 1305u, 1303u, 1301u, 1299u, 1298u, 1296u, 1294u, 1293u, 1291u, 1289u, 1287u, 1286u, 1284u, 1282u,
    1280u, 1279u, 1277u, 1275u, 1274u, 1272u, 1270u, 1268u, 1267u, 1265u, 1263u, 1262u, 1260u, 1258u, 1256u, 1255u,
    1253u, 1251u, 1250u, 1248u, 1246u, 1245u, 1243u, 1241u, 1239u, 1238u, 1236u, 1234u, 1233u, 1231u, 1229u, 1228u,
    1226u, 1224u, 1223u, 1221u, 1219u, 1217u, 1216u, 1214u, 1212u, 1211u, 1209u, 1207u, 1206u, 1204u, 1202u, 1201u,
    1199u, 1197u, 1196u, 1194u, 1192u, 1191u, 1189u, 1187u, 1186u, 1184u, 1182u, 1181u, 1179u, 1177u, 1176u, 1174u,
    1172u, 1171u, 1169u, 1167u, 1166u, 1164u, 1162u, 1161u, 1159u, 1158u, 1156u, 1154u, 1153u, 1151u, 1149u, 1148u,
    1146u, 1144u, 1143u, 1141u, 1140u, 1138u, 1136u, 1135u, 1133u, 1131u, 1130u, 1128u, 1126u, 1125u, 1123u, 1122u,
    1120u, 1118u, 1117u, 1115u, 1114u, 1112u, 1110u, 1109u, 1107u, 1105u, 1104u, 1102u, 1101u, 1099u, 1097u, 1096u,
    1094u, 1093u, 1091u, 1089u, 1088u, 1086u, 1085u, 1083u, 1081u, 1080u, 1078u, 1077u, 1075u, 1073u, 1072u, 1070u,
    1069u, 1067u, 1065u, 1064u, 1062u, 1061u, 1059u, 1057u, 1056u, 1054u, 1053u, 1051u, 1050u, 1048u, 1046u, 1045u,
    1043u, 1042u, 1040u, 1039u, 1037u, 1035u, 1034u, 1032u, 1031u, 1029u, 1028u, 1026u, 1024u, 1023u, 1021u, 1020u,
    1018u, 1017u, 1015u, 1014u, 1012u, 1010u, 1009u, 1007u, 1006u, 1004u, 1003u, 1001u, 1000u,  998u,  996u,  995u,
     993u,  992u,  990u,  989u,  987u,  986u,  984u,  983u,  981u,  980u,  978u,  976u,  975u,  973u,  972u,  970u,
     969u,  967u,  966u,  964u,  963u,  961u,  960u,  958u,  957u,  955u,  954u,  952u,  951u,  949u,  948u,  946u,
     944u,  943u,  941u,  940u,  938u,  937u,  935u,  934u,  932u,  931u,  929u,  928u,  926u,  925u,  923u,  922u,
     920u,  919u,  917u,  916u,  914u,  913u,  911u,  910u,  908u,  907u,  905u,  904u,  902u,  901u,  899u,  898u,
     896u,  895u,  894u,  892u,  891u,  889u,  888u,  886u,  885u,  883u,  882u,  880u,  879u,  877u,  876u,  874u,
     873u,  871u,  870u,  868u,  867u,  865u,  864u,  863u,  861u,  860u,  858u,  857u,  855u,  854u,  852u,  851u,
     849u,  848u,  846u,  845u,  844u,  842u,  841u,  839u,  838u,  836u,  835u,  833u,  832u,  831u,  829u,  828u,
     826u,  825u,  823u,  822u,  820u,  819u,  818u,  816u,  815u,  813u,  812u,  810u,  809u,  807u,  806u,  805u,
     803u,  802u,  800u,  799u,  797u,  796u,  795u,  793u,  792u,  790u,  789u,  787u,  786u,  785u,  783u,  782u,
     780u,  779u,  778u,  776u,  775u,  773u,  772u,  770u,  769u,  768u,  766u,  765u,  763u,  762u,  761u,  759u,
     758u,  756u,  755u,  754u,  752u,  751u,  749u,  748u,  747u,  745u,  744u,  742u,  741u,  740u,  738u,  737u,
     735u,  734u,  733u,  731u,  730u,  729u,  727u,  726u,  724u,  723u,  722u,  720u,  719u,  717u,  716u,  715u,
     713u,  712u,  711u,  709u,  708u,  706u,  705u,  704u,  702u,  701u,  700u,  698u,  697u,  695u,  694u,  693u,
     691u,  690u,  689u,  687u,  686u,  685u,  683u,  682u,  680u,  679u,  678u,  676u,  675u,  674u,  672u,  671u,
     670u,  668u,  667u,  666u,  664u,  663u,  661u,  660u,  659u,  657u,  656u,  655u,  653u,  652u,  651u,  649u,
     648u,  647u,  645u,  644u,  643u,  641u,  640u,  639u,  637u,  636u,  635u,  633u,  632u,  631u,  629u,  628u,
     627u,  625u,  624u,  623u,  621u,  620u,  619u,  617u,  616u,  615u,  613u,  612u,  611u,  609u,  608u,  607u,
     605u,  604u,  603u,  602u,  600u,  599u,  598u,  596u,  595u,  594u,  592u,  591u,  590u,  588u,  587u,  586u,
     584u,  583u,  582u,  581u,  579u,  578u,  577u,  575u,  574u,  573u,  571u,  570u,  569u,  568u,  566u,  565u,
     564u,  562u,  561u,  560u,  559u,  557u,  556u,  555u,  553u,  552u,  551u,  549u,  548u,  547u,  546u,  544u,
     543u,  542u,  541u,  539u,  538u,  537u,  535u,  534u,  533u,  532u,  530u,  529u,  528u,  526u,  525u,  524u,
     523u,  521u,  520u,  519u,  518u,  516u,  515u,  514u,  512u,  511u,  510u,  509u,  507u,  506u,  505u,  504u,
     502u,  501u,  500u,  499u,  497u,  496u,  495u,  494u,  492u,  491u,  490u,  489u,  487u,  486u,  485u,  484u,
     482u,  481u,  480u,  479u,  477u,  476u,  475u,  474u,  472u,  471u,  470u,  469u,  467u,  466u,  465u,  464u,
     462u,  461u,  460u,  459u,  457u,  456u,  455u,  454u,  453u,  451u,  450u,  449u,  448u,  446u,  445u,  444u,
     443u,  441u,  440u,  439u,  438u,  437u,  435u,  434u,  433u,  432u,  430u,  429u,  428u,  427u,  426u,  424u,
     423u,  422u,  421u,  419u,  418u,  417u,  416u,  415u,  413u,  412u,  411u,  410u,  409u,  407u,  406u,  405u,
     404u,  403u,  401u,  400u,  399u,  398u,  396u,  395u,  394u,  393u,  392u,  390u,  389u,  388u,  387u,  386u,
     384u,  383u,  382u,  381u,  380u,  379u,  377u,  376u,  375u,  374u,  373u,  371u,  370u,  369u,  368u,  367u,
     365u,  364u,  363u,  362u,  361u,  360u,  358u,  357u,  356u,  355u,  354u,  352u,  351u,  350u,  349u,  348u,
     347u,  345u,  344u,  343u,  342u,  341u,  339u,  338u,  337u,  336u,  335u,  334u,  332u,  331u,  330u,  329u,
     328u,  327u,  325u,  324u,  323u,  322u,  321u,  320u,  318u,  317u,  316u,  315u,  314u,  313u,  312u,  310u,
     309u,  308u,  307u,  306u,  305u,  303u,  302u,  301u,  300u,  299u,  298u,  297u,  295u,  294u,  293u,  292u,
     291u,  290u,  288u,  287u,  286u,  285u,  284u,  283u,  282u,  280u,  279u,  278u,  277u,  276u,  275u,  274u,
     272u,  271u,  270u,  269u,  268u,  267u,  266u,  265u,  263u,  262u,  261u,  260u,  259u,  258u,  257u,  256u,
     254u,  253u,  252u,  251u,  250u,  249u,  248u,  246u,  245u,  244u,  243u,  242u,  241u,  240u,  239u,  238u,
     236u,  235u,  234u,  233u,  232u,  231u,  230u,  229u,  227u,  226u,  225u,  224u,  223u,  222u,  221u,  220u,
     219u,  217u,  216u,  215u,  214u,  213u,  212u,  211u,  210u,  209u,  208u,  206u,  205u,  204u,  203u,  202u,
     201u,  200u,  199u,  198u,  196u,  195u,  194u,  193u,  192u,  191u,  190u,  189u,  188u,  187u,  186u,  184u,
     183u,  182u,  181u,  180u,  179u,  178u,  177u,  176u,  175u,  174u,  172u,  171u,  170u,  169u,  168u,  167u,
     166u,  165u,  164u,  163u,  162u,  161u,  159u,  158u,  157u,  156u,  155u,  154u,  153u,  152u,  151u,  150u,
     149u,  148u,  147u,  145u,  144u,  143u,  142u,  141u,  140u,  139u,  138u,  137u,  136u,  135u,  134u,  133u,
     132u,  131u,  129u,  128u,  127u,  126u,  125u,  124u,  123u,  122u,  121u,  120u,  119u,  118u,  117u,  116u,
     115u,  114u,  113u,  111u,  110u,  109u,  108u,  107u,  106u,  105u,  104u,  103u,  102u,  101u,  100u,   99u,
      98u,   97u,   96u,   95u,   94u,   93u,   91u,   90u,   89u,   88u,   87u,   86u,   85u,   84u,   83u,   82u,
      81u,   80u,   79u,   78u,   77u,   76u,   75u,   74u,   73u,   72u,   71u,   70u,   69u,   68u,   67u,   66u,
      64u,   63u,   62u,   61u,   60u,   59u,   58u,   57u,   56u,   55u,   54u,   53u,   52u,   51u,   50u,   49u,
      48u,   47u,   46u,   45u,   44u,   43u,   42u,   41u,   40u,   39u,   38u,   37u,   36u,   35u,   34u,   33u,
      32u,   31u,   30u,   29u,   28u,   27u,   26u,   25u,   24u,   23u,   22u,   21u,   20u,   19u,   18u,   17u,
      16u,   15u,   14u,   13u,   12u,   11u,   10u,    9u,    8u,    7u,    6u,    5u,    4u,    3u,    2u,    1u,
};

static const uint16_t recomp_rsqrtss_lut[2048] = {
    1695u, 1692u, 1690u, 1687u, 1684u, 1681u, 1678u, 1676u, 1673u, 1670u, 1667u, 1664u, 1662u, 1659u, 1656u, 1653u,
    1651u, 1648u, 1645u, 1642u, 1639u, 1637u, 1634u, 1631u, 1629u, 1626u, 1623u, 1620u, 1618u, 1615u, 1612u, 1610u,
    1607u, 1604u, 1601u, 1599u, 1596u, 1593u, 1591u, 1588u, 1585u, 1583u, 1580u, 1577u, 1575u, 1572u, 1569u, 1567u,
    1564u, 1561u, 1559u, 1556u, 1554u, 1551u, 1548u, 1546u, 1543u, 1541u, 1538u, 1535u, 1533u, 1530u, 1528u, 1525u,
    1522u, 1520u, 1517u, 1515u, 1512u, 1510u, 1507u, 1504u, 1502u, 1499u, 1497u, 1494u, 1492u, 1489u, 1487u, 1484u,
    1482u, 1479u, 1476u, 1474u, 1471u, 1469u, 1466u, 1464u, 1461u, 1459u, 1456u, 1454u, 1451u, 1449u, 1447u, 1444u,
    1442u, 1439u, 1437u, 1434u, 1432u, 1429u, 1427u, 1424u, 1422u, 1419u, 1417u, 1415u, 1412u, 1410u, 1407u, 1405u,
    1402u, 1400u, 1398u, 1395u, 1393u, 1390u, 1388u, 1386u, 1383u, 1381u, 1378u, 1376u, 1374u, 1371u, 1369u, 1367u,
    1364u, 1362u, 1359u, 1357u, 1355u, 1352u, 1350u, 1348u, 1345u, 1343u, 1341u, 1338u, 1336u, 1334u, 1331u, 1329u,
    1327u, 1324u, 1322u, 1320u, 1317u, 1315u, 1313u, 1310u, 1308u, 1306u, 1304u, 1301u, 1299u, 1297u, 1294u, 1292u,
    1290u, 1288u, 1285u, 1283u, 1281u, 1279u, 1276u, 1274u, 1272u, 1270u, 1267u, 1265u, 1263u, 1261u, 1258u, 1256u,
    1254u, 1252u, 1249u, 1247u, 1245u, 1243u, 1241u, 1238u, 1236u, 1234u, 1232u, 1230u, 1227u, 1225u, 1223u, 1221u,
    1219u, 1216u, 1214u, 1212u, 1210u, 1208u, 1206u, 1203u, 1201u, 1199u, 1197u, 1195u, 1193u, 1190u, 1188u, 1186u,
    1184u, 1182u, 1180u, 1178u, 1175u, 1173u, 1171u, 1169u, 1167u, 1165u, 1163u, 1161u, 1158u, 1156u, 1154u, 1152u,
    1150u, 1148u, 1146u, 1144u, 1142u, 1140u, 1137u, 1135u, 1133u, 1131u, 1129u, 1127u, 1125u, 1123u, 1121u, 1119u,
    1117u, 1115u, 1113u, 1111u, 1109u, 1106u, 1104u, 1102u, 1100u, 1098u, 1096u, 1094u, 1092u, 1090u, 1088u, 1086u,
    1084u, 1082u, 1080u, 1078u, 1076u, 1074u, 1072u, 1070u, 1068u, 1066u, 1064u, 1062u, 1060u, 1058u, 1056u, 1054u,
    1052u, 1050u, 1048u, 1046u, 1044u, 1042u, 1040u, 1038u, 1036u, 1034u, 1032u, 1030u, 1028u, 1026u, 1024u, 1022u,
    1021u, 1019u, 1017u, 1015u, 1013u, 1011u, 1009u, 1007u, 1005u, 1003u, 1001u,  999u,  997u,  995u,  993u,  992u,
     990u,  988u,  986u,  984u,  982u,  980u,  978u,  976u,  974u,  972u,  971u,  969u,  967u,  965u,  963u,  961u,
     959u,  957u,  956u,  954u,  952u,  950u,  948u,  946u,  944u,  942u,  941u,  939u,  937u,  935u,  933u,  931u,
     929u,  928u,  926u,  924u,  922u,  920u,  918u,  917u,  915u,  913u,  911u,  909u,  907u,  906u,  904u,  902u,
     900u,  898u,  897u,  895u,  893u,  891u,  889u,  888u,  886u,  884u,  882u,  880u,  879u,  877u,  875u,  873u,
     871u,  870u,  868u,  866u,  864u,  862u,  861u,  859u,  857u,  855u,  854u,  852u,  850u,  848u,  847u,  845u,
     843u,  841u,  840u,  838u,  836u,  834u,  833u,  831u,  829u,  827u,  826u,  824u,  822u,  820u,  819u,  817u,
     815u,  814u,  812u,  810u,  808u,  807u,  805u,  803u,  802u,  800u,  798u,  796u,  795u,  793u,  791u,  790u,
     788u,  786u,  785u,  783u,  781u,  779u,  778u,  776u,  774u,  773u,  771u,  769u,  768u,  766u,  764u,  763u,
     761u,  759u,  758u,  756u,  754u,  753u,  751u,  749u,  748u,  746u,  744u,  743u,  741u,  739u,  738u,  736u,
     735u,  733u,  731u,  730u,  728u,  726u,  725u,  723u,  721u,  720u,  718u,  717u,  715u,  713u,  712u,  710u,
     709u,  707u,  705u,  704u,  702u,  700u,  699u,  697u,  696u,  694u,  692u,  691u,  689u,  688u,  686u,  684u,
     683u,  681u,  680u,  678u,  677u,  675u,  673u,  672u,  670u,  669u,  667u,  666u,  664u,  662u,  661u,  659u,
     658u,  656u,  655u,  653u,  651u,  650u,  648u,  647u,  645u,  644u,  642u,  641u,  639u,  638u,  636u,  634u,
     633u,  631u,  630u,  628u,  627u,  625u,  624u,  622u,  621u,  619u,  618u,  616u,  615u,  613u,  611u,  610u,
     608u,  607u,  605u,  604u,  602u,  601u,  599u,  598u,  596u,  595u,  593u,  592u,  590u,  589u,  587u,  586u,
     584u,  583u,  581u,  580u,  578u,  577u,  575u,  574u,  573u,  571u,  570u,  568u,  567u,  565u,  564u,  562u,
     561u,  559u,  558u,  556u,  555u,  553u,  552u,  550u,  549u,  548u,  546u,  545u,  543u,  542u,  540u,  539u,
     537u,  536u,  534u,  533u,  532u,  530u,  529u,  527u,  526u,  524u,  523u,  522u,  520u,  519u,  517u,  516u,
     514u,  513u,  512u,  510u,  509u,  507u,  506u,  504u,  503u,  502u,  500u,  499u,  497u,  496u,  495u,  493u,
     492u,  490u,  489u,  488u,  486u,  485u,  483u,  482u,  481u,  479u,  478u,  476u,  475u,  474u,  472u,  471u,
     469u,  468u,  467u,  465u,  464u,  463u,  461u,  460u,  458u,  457u,  456u,  454u,  453u,  452u,  450u,  449u,
     447u,  446u,  445u,  443u,  442u,  441u,  439u,  438u,  437u,  435u,  434u,  432u,  431u,  430u,  428u,  427u,
     426u,  424u,  423u,  422u,  420u,  419u,  418u,  416u,  415u,  414u,  412u,  411u,  410u,  408u,  407u,  406u,
     404u,  403u,  402u,  400u,  399u,  398u,  396u,  395u,  394u,  392u,  391u,  390u,  389u,  387u,  386u,  385u,
     383u,  382u,  381u,  379u,  378u,  377u,  375u,  374u,  373u,  372u,  370u,  369u,  368u,  366u,  365u,  364u,
     363u,  361u,  360u,  359u,  357u,  356u,  355u,  354u,  352u,  351u,  350u,  348u,  347u,  346u,  345u,  343u,
     342u,  341u,  339u,  338u,  337u,  336u,  334u,  333u,  332u,  331u,  329u,  328u,  327u,  326u,  324u,  323u,
     322u,  321u,  319u,  318u,  317u,  316u,  314u,  313u,  312u,  311u,  309u,  308u,  307u,  306u,  304u,  303u,
     302u,  301u,  299u,  298u,  297u,  296u,  294u,  293u,  292u,  291u,  290u,  288u,  287u,  286u,  285u,  283u,
     282u,  281u,  280u,  279u,  277u,  276u,  275u,  274u,  272u,  271u,  270u,  269u,  268u,  266u,  265u,  264u,
     263u,  262u,  260u,  259u,  258u,  257u,  256u,  254u,  253u,  252u,  251u,  250u,  248u,  247u,  246u,  245u,
     244u,  242u,  241u,  240u,  239u,  238u,  237u,  235u,  234u,  233u,  232u,  231u,  229u,  228u,  227u,  226u,
     225u,  224u,  222u,  221u,  220u,  219u,  218u,  217u,  215u,  214u,  213u,  212u,  211u,  210u,  208u,  207u,
     206u,  205u,  204u,  203u,  201u,  200u,  199u,  198u,  197u,  196u,  195u,  193u,  192u,  191u,  190u,  189u,
     188u,  187u,  185u,  184u,  183u,  182u,  181u,  180u,  179u,  177u,  176u,  175u,  174u,  173u,  172u,  171u,
     169u,  168u,  167u,  166u,  165u,  164u,  163u,  162u,  160u,  159u,  158u,  157u,  156u,  155u,  154u,  153u,
     152u,  150u,  149u,  148u,  147u,  146u,  145u,  144u,  143u,  142u,  140u,  139u,  138u,  137u,  136u,  135u,
     134u,  133u,  132u,  130u,  129u,  128u,  127u,  126u,  125u,  124u,  123u,  122u,  121u,  120u,  118u,  117u,
     116u,  115u,  114u,  113u,  112u,  111u,  110u,  109u,  108u,  107u,  105u,  104u,  103u,  102u,  101u,  100u,
      99u,   98u,   97u,   96u,   95u,   94u,   93u,   91u,   90u,   89u,   88u,   87u,   86u,   85u,   84u,   83u,
      82u,   81u,   80u,   79u,   78u,   77u,   76u,   74u,   73u,   72u,   71u,   70u,   69u,   68u,   67u,   66u,
      65u,   64u,   63u,   62u,   61u,   60u,   59u,   58u,   57u,   56u,   55u,   54u,   52u,   51u,   50u,   49u,
      48u,   47u,   46u,   45u,   44u,   43u,   42u,   41u,   40u,   39u,   38u,   37u,   36u,   35u,   34u,   33u,
      32u,   31u,   30u,   29u,   28u,   27u,   26u,   25u,   24u,   23u,   22u,   21u,   20u,   19u,   18u,   17u,
      16u,   15u,   14u,   13u,   12u,   11u,   10u,    9u,    8u,    7u,    6u,    5u,    4u,    3u,    2u,    1u,
    4094u, 4090u, 4086u, 4082u, 4078u, 4074u, 4070u, 4066u, 4062u, 4058u, 4054u, 4050u, 4046u, 4043u, 4039u, 4035u,
    4031u, 4027u, 4023u, 4019u, 4015u, 4011u, 4007u, 4004u, 4000u, 3996u, 3992u, 3988u, 3984u, 3980u, 3977u, 3973u,
    3969u, 3965u, 3961u, 3958u, 3954u, 3950u, 3946u, 3942u, 3939u, 3935u, 3931u, 3927u, 3924u, 3920u, 3916u, 3912u,
    3909u, 3905u, 3901u, 3897u, 3894u, 3890u, 3886u, 3883u, 3879u, 3875u, 3872u, 3868u, 3864u, 3861u, 3857u, 3853u,
    3850u, 3846u, 3842u, 3839u, 3835u, 3831u, 3828u, 3824u, 3821u, 3817u, 3813u, 3810u, 3806u, 3803u, 3799u, 3795u,
    3792u, 3788u, 3785u, 3781u, 3778u, 3774u, 3770u, 3767u, 3763u, 3760u, 3756u, 3753u, 3749u, 3746u, 3742u, 3739u,
    3735u, 3732u, 3728u, 3725u, 3721u, 3718u, 3714u, 3711u, 3707u, 3704u, 3701u, 3697u, 3694u, 3690u, 3687u, 3683u,
    3680u, 3677u, 3673u, 3670u, 3666u, 3663u, 3660u, 3656u, 3653u, 3649u, 3646u, 3643u, 3639u, 3636u, 3633u, 3629u,
    3626u, 3622u, 3619u, 3616u, 3612u, 3609u, 3606u, 3602u, 3599u, 3596u, 3593u, 3589u, 3586u, 3583u, 3579u, 3576u,
    3573u, 3569u, 3566u, 3563u, 3560u, 3556u, 3553u, 3550u, 3547u, 3543u, 3540u, 3537u, 3534u, 3530u, 3527u, 3524u,
    3521u, 3518u, 3514u, 3511u, 3508u, 3505u, 3502u, 3498u, 3495u, 3492u, 3489u, 3486u, 3483u, 3479u, 3476u, 3473u,
    3470u, 3467u, 3464u, 3460u, 3457u, 3454u, 3451u, 3448u, 3445u, 3442u, 3439u, 3435u, 3432u, 3429u, 3426u, 3423u,
    3420u, 3417u, 3414u, 3411u, 3408u, 3405u, 3401u, 3398u, 3395u, 3392u, 3389u, 3386u, 3383u, 3380u, 3377u, 3374u,
    3371u, 3368u, 3365u, 3362u, 3359u, 3356u, 3353u, 3350u, 3347u, 3344u, 3341u, 3338u, 3335u, 3332u, 3329u, 3326u,
    3323u, 3320u, 3317u, 3314u, 3311u, 3308u, 3305u, 3302u, 3299u, 3296u, 3293u, 3291u, 3288u, 3285u, 3282u, 3279u,
    3276u, 3273u, 3270u, 3267u, 3264u, 3261u, 3258u, 3256u, 3253u, 3250u, 3247u, 3244u, 3241u, 3238u, 3235u, 3233u,
    3230u, 3227u, 3224u, 3221u, 3218u, 3215u, 3213u, 3210u, 3207u, 3204u, 3201u, 3198u, 3196u, 3193u, 3190u, 3187u,
    3184u, 3182u, 3179u, 3176u, 3173u, 3170u, 3168u, 3165u, 3162u, 3159u, 3156u, 3154u, 3151u, 3148u, 3145u, 3143u,
    3140u, 3137u, 3134u, 3132u, 3129u, 3126u, 3123u, 3121u, 3118u, 3115u, 3112u, 3110u, 3107u, 3104u, 3102u, 3099u,
    3096u, 3093u, 3091u, 3088u, 3085u, 3083u, 3080u, 3077u, 3075u, 3072u, 3069u, 3067u, 3064u, 3061u, 3059u, 3056u,
    3053u, 3051u, 3048u, 3045u, 3043u, 3040u, 3037u, 3035u, 3032u, 3029u, 3027u, 3024u, 3022u, 3019u, 3016u, 3014u,
    3011u, 3008u, 3006u, 3003u, 3001u, 2998u, 2995u, 2993u, 2990u, 2988u, 2985u, 2983u, 2980u, 2977u, 2975u, 2972u,
    2970u, 2967u, 2965u, 2962u, 2959u, 2957u, 2954u, 2952u, 2949u, 2947u, 2944u, 2942u, 2939u, 2937u, 2934u, 2931u,
    2929u, 2926u, 2924u, 2921u, 2919u, 2916u, 2914u, 2911u, 2909u, 2906u, 2904u, 2901u, 2899u, 2896u, 2894u, 2891u,
    2889u, 2886u, 2884u, 2881u, 2879u, 2877u, 2874u, 2872u, 2869u, 2867u, 2864u, 2862u, 2859u, 2857u, 2854u, 2852u,
    2850u, 2847u, 2845u, 2842u, 2840u, 2837u, 2835u, 2833u, 2830u, 2828u, 2825u, 2823u, 2821u, 2818u, 2816u, 2813u,
    2811u, 2809u, 2806u, 2804u, 2801u, 2799u, 2797u, 2794u, 2792u, 2789u, 2787u, 2785u, 2782u, 2780u, 2778u, 2775u,
    2773u, 2771u, 2768u, 2766u, 2763u, 2761u, 2759u, 2756u, 2754u, 2752u, 2749u, 2747u, 2745u, 2742u, 2740u, 2738u,
    2735u, 2733u, 2731u, 2728u, 2726u, 2724u, 2722u, 2719u, 2717u, 2715u, 2712u, 2710u, 2708u, 2705u, 2703u, 2701u,
    2699u, 2696u, 2694u, 2692u, 2690u, 2687u, 2685u, 2683u, 2680u, 2678u, 2676u, 2674u, 2671u, 2669u, 2667u, 2665u,
    2662u, 2660u, 2658u, 2656u, 2653u, 2651u, 2649u, 2647u, 2645u, 2642u, 2640u, 2638u, 2636u, 2633u, 2631u, 2629u,
    2627u, 2625u, 2622u, 2620u, 2618u, 2616u, 2614u, 2611u, 2609u, 2607u, 2605u, 2603u, 2600u, 2598u, 2596u, 2594u,
    2592u, 2589u, 2587u, 2585u, 2583u, 2581u, 2579u, 2576u, 2574u, 2572u, 2570u, 2568u, 2566u, 2564u, 2561u, 2559u,
    2557u, 2555u, 2553u, 2551u, 2549u, 2546u, 2544u, 2542u, 2540u, 2538u, 2536u, 2534u, 2532u, 2529u, 2527u, 2525u,
    2523u, 2521u, 2519u, 2517u, 2515u, 2513u, 2510u, 2508u, 2506u, 2504u, 2502u, 2500u, 2498u, 2496u, 2494u, 2492u,
    2490u, 2487u, 2485u, 2483u, 2481u, 2479u, 2477u, 2475u, 2473u, 2471u, 2469u, 2467u, 2465u, 2463u, 2461u, 2459u,
    2457u, 2455u, 2452u, 2450u, 2448u, 2446u, 2444u, 2442u, 2440u, 2438u, 2436u, 2434u, 2432u, 2430u, 2428u, 2426u,
    2424u, 2422u, 2420u, 2418u, 2416u, 2414u, 2412u, 2410u, 2408u, 2406u, 2404u, 2402u, 2400u, 2398u, 2396u, 2394u,
    2392u, 2390u, 2388u, 2386u, 2384u, 2382u, 2380u, 2378u, 2376u, 2374u, 2372u, 2370u, 2368u, 2366u, 2364u, 2362u,
    2360u, 2359u, 2357u, 2355u, 2353u, 2351u, 2349u, 2347u, 2345u, 2343u, 2341u, 2339u, 2337u, 2335u, 2333u, 2331u,
    2329u, 2327u, 2326u, 2324u, 2322u, 2320u, 2318u, 2316u, 2314u, 2312u, 2310u, 2308u, 2306u, 2304u, 2303u, 2301u,
    2299u, 2297u, 2295u, 2293u, 2291u, 2289u, 2287u, 2285u, 2284u, 2282u, 2280u, 2278u, 2276u, 2274u, 2272u, 2270u,
    2268u, 2267u, 2265u, 2263u, 2261u, 2259u, 2257u, 2255u, 2254u, 2252u, 2250u, 2248u, 2246u, 2244u, 2242u, 2241u,
    2239u, 2237u, 2235u, 2233u, 2231u, 2229u, 2228u, 2226u, 2224u, 2222u, 2220u, 2218u, 2217u, 2215u, 2213u, 2211u,
    2209u, 2207u, 2206u, 2204u, 2202u, 2200u, 2198u, 2197u, 2195u, 2193u, 2191u, 2189u, 2188u, 2186u, 2184u, 2182u,
    2180u, 2179u, 2177u, 2175u, 2173u, 2171u, 2170u, 2168u, 2166u, 2164u, 2162u, 2161u, 2159u, 2157u, 2155u, 2154u,
    2152u, 2150u, 2148u, 2146u, 2145u, 2143u, 2141u, 2139u, 2138u, 2136u, 2134u, 2132u, 2131u, 2129u, 2127u, 2125u,
    2124u, 2122u, 2120u, 2118u, 2117u, 2115u, 2113u, 2111u, 2110u, 2108u, 2106u, 2104u, 2103u, 2101u, 2099u, 2097u,
    2096u, 2094u, 2092u, 2091u, 2089u, 2087u, 2085u, 2084u, 2082u, 2080u, 2079u, 2077u, 2075u, 2073u, 2072u, 2070u,
    2068u, 2067u, 2065u, 2063u, 2061u, 2060u, 2058u, 2056u, 2055u, 2053u, 2051u, 2050u, 2048u, 2046u, 2045u, 2043u,
    2041u, 2039u, 2038u, 2036u, 2034u, 2033u, 2031u, 2029u, 2028u, 2026u, 2024u, 2023u, 2021u, 2019u, 2018u, 2016u,
    2014u, 2013u, 2011u, 2009u, 2008u, 2006u, 2004u, 2003u, 2001u, 2000u, 1998u, 1996u, 1995u, 1993u, 1991u, 1990u,
    1988u, 1986u, 1985u, 1983u, 1982u, 1980u, 1978u, 1977u, 1975u, 1973u, 1972u, 1970u, 1968u, 1967u, 1965u, 1964u,
    1962u, 1960u, 1959u, 1957u, 1956u, 1954u, 1952u, 1951u, 1949u, 1947u, 1946u, 1944u, 1943u, 1941u, 1939u, 1938u,
    1936u, 1935u, 1933u, 1931u, 1930u, 1928u, 1927u, 1925u, 1924u, 1922u, 1920u, 1919u, 1917u, 1916u, 1914u, 1912u,
    1911u, 1909u, 1908u, 1906u, 1905u, 1903u, 1901u, 1900u, 1898u, 1897u, 1895u, 1894u, 1892u, 1890u, 1889u, 1887u,
    1886u, 1884u, 1883u, 1881u, 1880u, 1878u, 1876u, 1875u, 1873u, 1872u, 1870u, 1869u, 1867u, 1866u, 1864u, 1863u,
    1861u, 1860u, 1858u, 1856u, 1855u, 1853u, 1852u, 1850u, 1849u, 1847u, 1846u, 1844u, 1843u, 1841u, 1840u, 1838u,
    1837u, 1835u, 1834u, 1832u, 1831u, 1829u, 1827u, 1826u, 1824u, 1823u, 1821u, 1820u, 1818u, 1817u, 1815u, 1814u,
    1812u, 1811u, 1809u, 1808u, 1806u, 1805u, 1803u, 1802u, 1800u, 1799u, 1797u, 1796u, 1795u, 1793u, 1792u, 1790u,
    1789u, 1787u, 1786u, 1784u, 1783u, 1781u, 1780u, 1778u, 1777u, 1775u, 1774u, 1772u, 1771u, 1769u, 1768u, 1766u,
    1765u, 1764u, 1762u, 1761u, 1759u, 1758u, 1756u, 1755u, 1753u, 1752u, 1750u, 1749u, 1747u, 1746u, 1745u, 1743u,
    1742u, 1740u, 1739u, 1737u, 1736u, 1734u, 1733u, 1732u, 1730u, 1729u, 1727u, 1726u, 1724u, 1723u, 1722u, 1720u,
    1719u, 1717u, 1716u, 1714u, 1713u, 1712u, 1710u, 1709u, 1707u, 1706u, 1704u, 1703u, 1702u, 1700u, 1699u, 1697u,
};

static inline float recomp_rcpss(float x)
{
    union { float f; uint32_t u; } value = { x };
    const uint32_t sign = value.u & 0x80000000u;
    const uint32_t exponent = (value.u >> 23) & 0xffu;

    if (exponent == 0xffu && (value.u & 0x7fffffu) != 0u) return x + x;
    if (exponent == 0u) {
        value.u = sign | 0x7f800000u;
    } else if (exponent >= 253u) {
        value.u = sign;
    } else {
        value.u = sign | ((253u - exponent) << 23) |
            ((uint32_t)recomp_rcpss_lut[(value.u >> 12) & 0x7ffu] << 11);
    }
    return value.f;
}

static inline float recomp_rsqrtss(float x)
{
    union { float f; uint32_t u; } value = { x };
    const uint32_t exponent = (value.u >> 23) & 0xffu;

    if (exponent == 0xffu && (value.u & 0x7fffffu) != 0u) return x + x;
    if (exponent == 0u) {
        value.u = (value.u & 0x80000000u) | 0x7f800000u;
    } else if ((value.u & 0x80000000u) != 0u) {
        value.u = 0xffc00000u;
    } else if (exponent == 0xffu) {
        value.u = 0u;
    } else {
        value.u = ((190u - ((exponent + 1u) >> 1)) << 23) |
            ((uint32_t)recomp_rsqrtss_lut[(value.u >> 13) & 0x7ffu] << 11);
    }
    return value.f;
}

/* ── MMX ────────────────────────────────────────────────────────────────
   The register file lives in runtime.h. Use SSE2's low 64 bits so packed
   operations stay packed without putting the host FPU into MMX mode. */
#define mm0 recomp_runtime.mmx[0]
#define mm1 recomp_runtime.mmx[1]
#define mm2 recomp_runtime.mmx[2]
#define mm3 recomp_runtime.mmx[3]
#define mm4 recomp_runtime.mmx[4]
#define mm5 recomp_runtime.mmx[5]
#define mm6 recomp_runtime.mmx[6]
#define mm7 recomp_runtime.mmx[7]

static RECOMP_ACCESSOR_INLINE RecompMmx MMX_MEM(uint32_t address)
{
    RecompMmx value;

    value.q = *recomp_memory_u64(address);
    return value;
}

#define MMX_STORE(address, reg) \
    (*recomp_memory_u64((uint32_t)(address)) = (reg).q)

#if RECOMP_HOST_X86
static RECOMP_ALWAYS_INLINE __m128i recomp_mmx_vector(RecompMmx value)
{
    return _mm_cvtsi64_si128((int64_t)value.q);
}

static RECOMP_ALWAYS_INLINE RecompMmx recomp_mmx_low(__m128i value)
{
    RecompMmx result;
    result.q = (uint64_t)_mm_cvtsi128_si64(value);
    return result;
}

#define RECOMP_MMX_BINOP(name, intrinsic) \
    static RECOMP_ALWAYS_INLINE RecompMmx name(RecompMmx a, RecompMmx b) \
    { \
        return recomp_mmx_low(intrinsic(recomp_mmx_vector(a), recomp_mmx_vector(b))); \
    }

RECOMP_MMX_BINOP(MMX_PADDW, _mm_add_epi16)
RECOMP_MMX_BINOP(MMX_PSUBW, _mm_sub_epi16)
RECOMP_MMX_BINOP(MMX_PMULLW, _mm_mullo_epi16)
RECOMP_MMX_BINOP(MMX_PMULHW, _mm_mulhi_epi16)
RECOMP_MMX_BINOP(MMX_PAVGB, _mm_avg_epu8)
RECOMP_MMX_BINOP(MMX_PUNPCKLWD, _mm_unpacklo_epi16)
RECOMP_MMX_BINOP(MMX_PADDD, _mm_add_epi32)
RECOMP_MMX_BINOP(MMX_PSUBD, _mm_sub_epi32)
RECOMP_MMX_BINOP(MMX_PADDUSW, _mm_adds_epu16)
RECOMP_MMX_BINOP(MMX_PADDUSB, _mm_adds_epu8)
RECOMP_MMX_BINOP(MMX_PSUBSW, _mm_subs_epi16)
RECOMP_MMX_BINOP(MMX_PAVGW, _mm_avg_epu16)
RECOMP_MMX_BINOP(MMX_PMINSW, _mm_min_epi16)
RECOMP_MMX_BINOP(MMX_PMAXSW, _mm_max_epi16)
RECOMP_MMX_BINOP(MMX_PCMPEQW, _mm_cmpeq_epi16)
RECOMP_MMX_BINOP(MMX_PCMPEQD, _mm_cmpeq_epi32)
RECOMP_MMX_BINOP(MMX_PMADDWD, _mm_madd_epi16)
RECOMP_MMX_BINOP(MMX_PAND, _mm_and_si128)
RECOMP_MMX_BINOP(MMX_POR, _mm_or_si128)
RECOMP_MMX_BINOP(MMX_PXOR, _mm_xor_si128)
RECOMP_MMX_BINOP(MMX_PUNPCKLBW, _mm_unpacklo_epi8)
RECOMP_MMX_BINOP(MMX_PUNPCKLDQ, _mm_unpacklo_epi32)

/* SSE2 variable shifts take the full unsigned count from the low 64 bits. */
#define RECOMP_MMX_SHIFT(name, intrinsic) \
    static RECOMP_ALWAYS_INLINE RecompMmx name(RecompMmx a, uint64_t count) \
    { \
        return recomp_mmx_low(intrinsic(recomp_mmx_vector(a), \
            _mm_cvtsi64_si128((int64_t)count))); \
    }

RECOMP_MMX_SHIFT(MMX_PSLLW, _mm_sll_epi16)
RECOMP_MMX_SHIFT(MMX_PSRAW, _mm_sra_epi16)
RECOMP_MMX_SHIFT(MMX_PSRAD, _mm_sra_epi32)
RECOMP_MMX_SHIFT(MMX_PSLLD, _mm_sll_epi32)
RECOMP_MMX_SHIFT(MMX_PSRLD, _mm_srl_epi32)
RECOMP_MMX_SHIFT(MMX_PSLLQ, _mm_sll_epi64)
RECOMP_MMX_SHIFT(MMX_PSRLQ, _mm_srl_epi64)
RECOMP_MMX_SHIFT(MMX_PSRLW, _mm_srl_epi16)

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PUNPCKHWD(RecompMmx a, RecompMmx b)
{
    return recomp_mmx_low(_mm_srli_si128(
        _mm_unpacklo_epi16(recomp_mmx_vector(a), recomp_mmx_vector(b)), 8));
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PUNPCKHBW(RecompMmx a, RecompMmx b)
{
    return recomp_mmx_low(_mm_srli_si128(
        _mm_unpacklo_epi8(recomp_mmx_vector(a), recomp_mmx_vector(b)), 8));
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PUNPCKHDQ(RecompMmx a, RecompMmx b)
{
    return recomp_mmx_low(_mm_srli_si128(
        _mm_unpacklo_epi32(recomp_mmx_vector(a), recomp_mmx_vector(b)), 8));
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PACKSSWB(RecompMmx a, RecompMmx b)
{
    return recomp_mmx_low(_mm_packs_epi16(
        _mm_unpacklo_epi64(recomp_mmx_vector(a), recomp_mmx_vector(b)),
        _mm_setzero_si128()));
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PACKUSWB(RecompMmx a, RecompMmx b)
{
    return recomp_mmx_low(_mm_packus_epi16(
        _mm_unpacklo_epi64(recomp_mmx_vector(a), recomp_mmx_vector(b)),
        _mm_setzero_si128()));
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PACKSSDW(RecompMmx a, RecompMmx b)
{
    return recomp_mmx_low(_mm_packs_epi32(
        _mm_unpacklo_epi64(recomp_mmx_vector(a), recomp_mmx_vector(b)),
        _mm_setzero_si128()));
}

#else
static inline int8_t recomp_saturate_i8(int32_t v)
{
    return (int8_t)(v < -128 ? -128 : v > 127 ? 127 : v);
}

static inline int16_t recomp_saturate_i16(int32_t v)
{
    return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

static inline uint8_t recomp_saturate_u8(int32_t v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

#define RECOMP_MMX_LANES(name, field, count, expr) \
    static RECOMP_ALWAYS_INLINE RecompMmx name(RecompMmx a, RecompMmx b) \
    { \
        RecompMmx r; \
        for (int i = 0; i < (count); ++i) r.field[i] = (expr); \
        return r; \
    }

RECOMP_MMX_LANES(MMX_PADDW, uw, 4, (uint16_t)(a.uw[i] + b.uw[i]))
RECOMP_MMX_LANES(MMX_PSUBW, uw, 4, (uint16_t)(a.uw[i] - b.uw[i]))
RECOMP_MMX_LANES(MMX_PMULLW, uw, 4, (uint16_t)((int32_t)a.w[i] * b.w[i]))
RECOMP_MMX_LANES(MMX_PMULHW, w, 4, (int16_t)(((int32_t)a.w[i] * b.w[i]) >> 16))
RECOMP_MMX_LANES(MMX_PAVGB, ub, 8, (uint8_t)(((unsigned)a.ub[i] + b.ub[i] + 1u) >> 1))
RECOMP_MMX_LANES(MMX_PADDD, ud, 2, a.ud[i] + b.ud[i])
RECOMP_MMX_LANES(MMX_PSUBD, ud, 2, a.ud[i] - b.ud[i])
RECOMP_MMX_LANES(MMX_PADDUSW, uw, 4,
    (uint16_t)((uint32_t)a.uw[i] + b.uw[i] > 0xffffu ? 0xffffu : a.uw[i] + b.uw[i]))
RECOMP_MMX_LANES(MMX_PADDUSB, ub, 8,
    (uint8_t)((unsigned)a.ub[i] + b.ub[i] > 0xffu ? 0xffu : a.ub[i] + b.ub[i]))
RECOMP_MMX_LANES(MMX_PSUBSW, w, 4,
    (int16_t)((int32_t)a.w[i] - b.w[i] > 32767 ? 32767
        : ((int32_t)a.w[i] - b.w[i] < -32768 ? -32768 : (int32_t)a.w[i] - b.w[i])))
RECOMP_MMX_LANES(MMX_PAVGW, uw, 4, (uint16_t)(((uint32_t)a.uw[i] + b.uw[i] + 1u) >> 1))
RECOMP_MMX_LANES(MMX_PMINSW, w, 4, a.w[i] < b.w[i] ? a.w[i] : b.w[i])
RECOMP_MMX_LANES(MMX_PMAXSW, w, 4, a.w[i] > b.w[i] ? a.w[i] : b.w[i])
RECOMP_MMX_LANES(MMX_PCMPEQW, uw, 4, a.uw[i] == b.uw[i] ? 0xffffu : 0u)
RECOMP_MMX_LANES(MMX_PCMPEQD, ud, 2, a.ud[i] == b.ud[i] ? 0xffffffffu : 0u)
/* 0x8000 * 0x8000 twice wraps to 0x80000000, as on hardware. */
RECOMP_MMX_LANES(MMX_PMADDWD, ud, 2,
    (uint32_t)((int32_t)a.w[2 * i] * b.w[2 * i]) + (uint32_t)((int32_t)a.w[2 * i + 1] * b.w[2 * i + 1]))

static inline RecompMmx MMX_PAND(RecompMmx a, RecompMmx b)
{
    a.q &= b.q;
    return a;
}

static inline RecompMmx MMX_POR(RecompMmx a, RecompMmx b)
{
    a.q |= b.q;
    return a;
}

static inline RecompMmx MMX_PXOR(RecompMmx a, RecompMmx b)
{
    a.q ^= b.q;
    return a;
}

/* Interleave the low (half = 0) or high (half = 1) lanes of a and b. */
#define RECOMP_MMX_UNPACK(name, field, count, half) \
    static RECOMP_ALWAYS_INLINE RecompMmx name(RecompMmx a, RecompMmx b) \
    { \
        RecompMmx r; \
        for (int i = 0; i < (count) / 2; ++i) { \
            r.field[2 * i] = a.field[i + (half) * (count) / 2]; \
            r.field[2 * i + 1] = b.field[i + (half) * (count) / 2]; \
        } \
        return r; \
    }

RECOMP_MMX_UNPACK(MMX_PUNPCKLBW, ub, 8, 0)
RECOMP_MMX_UNPACK(MMX_PUNPCKLWD, uw, 4, 0)
RECOMP_MMX_UNPACK(MMX_PUNPCKLDQ, ud, 2, 0)
RECOMP_MMX_UNPACK(MMX_PUNPCKHBW, ub, 8, 1)
RECOMP_MMX_UNPACK(MMX_PUNPCKHWD, uw, 4, 1)
RECOMP_MMX_UNPACK(MMX_PUNPCKHDQ, ud, 2, 1)

/* Counts above the lane width clear logical shifts and fill arithmetic ones
   with the sign. */
#define RECOMP_MMX_SHIFT(name, field, count, bits, expr) \
    static RECOMP_ALWAYS_INLINE RecompMmx name(RecompMmx a, uint64_t n) \
    { \
        RecompMmx r; \
        for (int i = 0; i < (count); ++i) r.field[i] = n > (bits) - 1u ? 0u : (expr); \
        return r; \
    }

RECOMP_MMX_SHIFT(MMX_PSLLW, uw, 4, 16u, (uint16_t)(a.uw[i] << n))
RECOMP_MMX_SHIFT(MMX_PSRLW, uw, 4, 16u, (uint16_t)(a.uw[i] >> n))
RECOMP_MMX_SHIFT(MMX_PSLLD, ud, 2, 32u, a.ud[i] << n)
RECOMP_MMX_SHIFT(MMX_PSRLD, ud, 2, 32u, a.ud[i] >> n)

static inline RecompMmx MMX_PSLLQ(RecompMmx a, uint64_t n)
{
    a.q = n > 63u ? 0u : a.q << n;
    return a;
}

static inline RecompMmx MMX_PSRLQ(RecompMmx a, uint64_t n)
{
    a.q = n > 63u ? 0u : a.q >> n;
    return a;
}

static inline RecompMmx MMX_PSRAW(RecompMmx a, uint64_t count)
{
    RecompMmx r;
    unsigned shift = count > 15u ? 15u : (unsigned)count;

    for (int i = 0; i < 4; ++i) r.w[i] = (int16_t)(a.w[i] < 0 ? ~(~a.w[i] >> shift) : a.w[i] >> shift);
    return r;
}

static inline RecompMmx MMX_PSRAD(RecompMmx a, uint64_t count)
{
    RecompMmx r;
    unsigned shift = count > 31u ? 31u : (unsigned)count;

    for (int i = 0; i < 2; ++i) r.d[i] = a.d[i] < 0 ? ~(~a.d[i] >> shift) : a.d[i] >> shift;
    return r;
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PACKSSWB(RecompMmx a, RecompMmx b)
{
    RecompMmx r;

    for (int i = 0; i < 4; ++i) {
        r.b[i] = recomp_saturate_i8(a.w[i]);
        r.b[i + 4] = recomp_saturate_i8(b.w[i]);
    }
    return r;
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PACKUSWB(RecompMmx a, RecompMmx b)
{
    RecompMmx r;

    for (int i = 0; i < 4; ++i) {
        r.ub[i] = recomp_saturate_u8(a.w[i]);
        r.ub[i + 4] = recomp_saturate_u8(b.w[i]);
    }
    return r;
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PACKSSDW(RecompMmx a, RecompMmx b)
{
    RecompMmx r;

    r.w[0] = recomp_saturate_i16(a.d[0]);
    r.w[1] = recomp_saturate_i16(a.d[1]);
    r.w[2] = recomp_saturate_i16(b.d[0]);
    r.w[3] = recomp_saturate_i16(b.d[1]);
    return r;
}
#endif

static RECOMP_ALWAYS_INLINE RecompMmx MMX_FROM32(uint32_t value)
{
    RecompMmx result;
    result.q = value;
    return result;
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_FROM_PS(float low, float high, int truncate)
{
    RecompMmx result;
    result.d[0] = MMX_CVT_F2I(low, truncate);
    result.d[1] = MMX_CVT_F2I(high, truncate);
    return result;
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PSHUFW(RecompMmx value, uint32_t imm)
{
    RecompMmx result;
    for (unsigned lane = 0u; lane < 4u; ++lane) {
        result.uw[lane] = value.uw[(imm >> (lane * 2u)) & 3u];
    }
    return result;
}

static RECOMP_ALWAYS_INLINE RecompMmx MMX_PINSRW(RecompMmx value, uint32_t word, uint32_t imm)
{
    value.uw[imm & 3u] = (uint16_t)word;
    return value;
}

static RECOMP_ALWAYS_INLINE uint32_t MMX_PMOVMSKB(RecompMmx value)
{
#if RECOMP_HOST_X86
    return (uint32_t)_mm_movemask_epi8(recomp_mmx_vector(value));
#else
    uint32_t mask = 0u;
    for (unsigned i = 0u; i < 8u; ++i) mask |= (uint32_t)(value.ub[i] >> 7) << i;
    return mask;
#endif
}

static RECOMP_ALWAYS_INLINE uint32_t MMX_PEXTRW(RecompMmx a, uint32_t imm)
{
    return a.uw[imm & 3u];
}

#endif
