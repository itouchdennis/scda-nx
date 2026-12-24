#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

#include "x86_context.h"

typedef uint16_t __attribute__((aligned(1), may_alias)) x86_u16u;
typedef uint32_t __attribute__((aligned(1), may_alias)) x86_u32u;
typedef uint64_t __attribute__((aligned(1), may_alias)) x86_u64u;
typedef float __attribute__((aligned(1), may_alias)) x86_f32u;
typedef double __attribute__((aligned(1), may_alias)) x86_f64u;

#define X86_MEM8(a) (*(uint8_t*)(base + (uint32_t)(a)))
#if defined(__GNUC__) && !defined(__clang__)
// GCC (devkitA64) keeps the aligned(1) of the typedefs above on a value read through them, and an internal compiler
// error follows when one is passed as an argument (aarch64_function_arg_alignment): there the field of a packed struct
// gives the same unaligned access as a plain lvalue
template <typename T>
struct __attribute__((packed, may_alias)) X86Unaligned {
    T v;
};
#define X86_MEM16(a) (((X86Unaligned<uint16_t>*)(base + (uint32_t)(a)))->v)
#define X86_MEM32(a) (((X86Unaligned<uint32_t>*)(base + (uint32_t)(a)))->v)
#define X86_MEM64(a) (((X86Unaligned<uint64_t>*)(base + (uint32_t)(a)))->v)
#define X86_MEMF32(a) (((X86Unaligned<float>*)(base + (uint32_t)(a)))->v)
#define X86_MEMF64(a) (((X86Unaligned<double>*)(base + (uint32_t)(a)))->v)
#else
#define X86_MEM16(a) (*(x86_u16u*)(base + (uint32_t)(a)))
#define X86_MEM32(a) (*(x86_u32u*)(base + (uint32_t)(a)))
#define X86_MEM64(a) (*(x86_u64u*)(base + (uint32_t)(a)))
#define X86_MEMF32(a) (*(x86_f32u*)(base + (uint32_t)(a)))
#define X86_MEMF64(a) (*(x86_f64u*)(base + (uint32_t)(a)))
#endif
#define X86_PTR(T, a) ((T*)(base + (uint32_t)(a)))

// The recompiled code is built on the player's PC into a DLL beside the executable (app/game_code.cpp). The executable
// exports the runtime and its overrides, which the DLL imports; a function with no override links to its body.
// Elsewhere (Linux, Switch) the code links into the executable: a function's name is a weak alias of its body, which a
// host function of the same name outranks.
#ifndef _WIN32
#define X86_HOST_API
#define X86_HOST_EXPORT
#define X86_WEAK_FUNC(name, impl) \
    extern "C" void name(X86Context& __restrict, uint8_t*) __attribute__((weak, alias(#impl)));
#elif defined(X86_GAME_CODE)
#define X86_HOST_API __declspec(dllimport)
#define X86_HOST_EXPORT
#define X86_WEAK_FUNC(name, impl) __pragma(comment(linker, "/alternatename:" #name "=" #impl))
// the DLL links without a C runtime: the two symbols clang expects from one
extern "C" __attribute__((used)) inline int _fltused = 0;
#pragma comment(linker, "/alternatename:??_7type_info@@6B@=_fltused")  // catch clauses only compare type names
#else
#define X86_HOST_API __declspec(dllexport)
#define X86_HOST_EXPORT __declspec(dllexport)
#endif

#define X86_FUNC(name) extern "C" X86_HOST_EXPORT void name(X86Context& __restrict ctx, uint8_t* base)
#define X86_EXTERN_FUNC(name) extern "C" void name(X86Context& __restrict ctx, uint8_t* base)

// The generated functions keep the guest's registers in locals named after them (tools/recomp/regflow.h)
#define X86_PUSH(v)          \
    do {                     \
        uint32_t _v = (v);   \
        esp -= 4;            \
        X86_MEM32(esp) = _v; \
    } while (0)

// What the recompiler worked out about calls. X86_CHECK_CALLS builds (tests) compare it with what happens: esp after a
// direct call and after one through a pointer (from the function's entry), and that no function called through a
// pointer reads ebx, esi or edi from its caller.
#ifdef X86_CHECK_CALLS
#include <cstdio>
#define X86_NOTE(bad, kind, va, by)                                                                                   \
    if (static bool told = false; (bad) && !told) {                                                                   \
        told = true;                                                                                                  \
        std::fprintf(stderr, "X86_CHECK_CALLS %s: %s %X, esp off by %d\n", __func__, kind, unsigned(va), by);         \
    }
#define X86_ENTRY() const uint32_t entry_esp = esp
#define X86_AFTER_CALL(n) \
    esp += (n);           \
    X86_NOTE(ctx.esp != esp, "direct", 0, int(ctx.esp - esp))
#define X86_BY_POINTER() (ctx.ebx = 0xDEAD0003u, ctx.esi = 0xDEAD0006u, ctx.edi = 0xDEAD0007u)
#define X86_DEPTH(n, va) \
    X86_NOTE(esp - entry_esp != uint32_t(n), "pointer", va, int(esp - entry_esp) - (n))
#else
#define X86_ENTRY()
#define X86_AFTER_CALL(n) esp += (n)
#define X86_BY_POINTER()
#define X86_DEPTH(n, va)
#endif

#define X86_SAVE_FLAGS() (ctx.cf = cf, ctx.zf = zf, ctx.sf = sf, ctx.of = of, ctx.pf = pf)
#define X86_LOAD_FLAGS() uint32_t cf = ctx.cf, zf = ctx.zf, sf = ctx.sf, of = ctx.of, pf = ctx.pf
#define X86_BARRIER() __asm__ volatile("" ::: "memory")
#define X86_PARITY(r) ((uint32_t)(__builtin_parity((uint32_t)(r)&0xFF) ^ 1))

// lock prefixed instructions. x86 takes them at any address; AArch64's exclusive loads and stores fault on one that
// is not aligned to its size, so there such an access goes through a spinlock picked by its address instead. Every
// locked access to one address takes the same path, so they stay atomic among themselves.
#if defined(__aarch64__)
inline int x86_atomic_locks[64];
template <typename T>
inline bool x86_atomic_unaligned(const T* p) {
    return (reinterpret_cast<uintptr_t>(p) & (sizeof(T) - 1)) != 0;
}
struct X86AtomicGuard {
    int* l;
    explicit X86AtomicGuard(const void* p) : l(&x86_atomic_locks[(reinterpret_cast<uintptr_t>(p) >> 4) & 63]) {
        while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
    }
    ~X86AtomicGuard() { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }
};
#define X86_ATOMIC_SLOW(p, body)               \
    if (x86_atomic_unaligned(p)) {             \
        X86AtomicGuard g(p);                   \
        T v;                                   \
        std::memcpy(&v, p, sizeof(T));         \
        body                                   \
    }
#else
#define X86_ATOMIC_SLOW(p, body)
#endif

template <typename T>
inline T x86_atomic_load_n(T* p, int) {
    X86_ATOMIC_SLOW(p, return v;)
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
template <typename T>
inline bool x86_atomic_compare_exchange_n(T* p, T* expected, T desired, bool, int, int) {
    X86_ATOMIC_SLOW(p, if (v == *expected) {
        std::memcpy(p, &desired, sizeof(T));
        return true;
    } *expected = v;
                    return false;)
    return __atomic_compare_exchange_n(p, expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T x86_atomic_exchange_n(T* p, T value, int) {
    X86_ATOMIC_SLOW(p, std::memcpy(p, &value, sizeof(T)); return v;)
    return __atomic_exchange_n(p, value, __ATOMIC_SEQ_CST);
}
#define X86_ATOMIC_FETCH(name, op)                                       \
    template <typename T, typename U>                                    \
    inline T x86_atomic_fetch_##name(T* p, U value, int) {               \
        X86_ATOMIC_SLOW(p, T r = T(v op T(value));                       \
                        std::memcpy(p, &r, sizeof(T)); return v;)        \
        return __atomic_fetch_##name(p, T(value), __ATOMIC_SEQ_CST);     \
    }
X86_ATOMIC_FETCH(add, +)
X86_ATOMIC_FETCH(or, |)
X86_ATOMIC_FETCH(and, &)
X86_ATOMIC_FETCH(xor, ^)
#undef X86_ATOMIC_FETCH

#define X87_ST(i) ctx.st[(ctx.top + (i)) & 7]

// runtime services, implemented in src/cpu/dispatch.cpp
X86_HOST_API void x86_icall(X86Context& ctx, uint8_t* base, uint32_t target);
// a jump to a C++ catch continuation unwinds the host stack to the frame that resumes there (esp as the CRT set it)
struct X86Resume {
    uint32_t target, esp;
};
X86_HOST_API void x86_resume(X86Context& ctx, uint8_t* base, const X86Resume& r);
X86_HOST_API void x86_kernel(X86Context& ctx, uint8_t* base, uint32_t ordinal);
[[noreturn]] X86_HOST_API void x86_trap(X86Context& ctx, uint32_t va, const char* what);
X86_HOST_API void x86_priv(X86Context& ctx, uint32_t va, const char* what);
X86_HOST_API uint64_t x86_rdtsc();
X86_HOST_API void x86_cpuid(X86Context& ctx);

inline void x87_push(X86Context& ctx, double v) {
    ctx.top = (ctx.top - 1) & 7;
    ctx.st[ctx.top] = v;
}
inline double x87_take(X86Context& ctx) {
    double v = ctx.st[ctx.top & 7];
    ctx.top = (ctx.top + 1) & 7;
    return v;
}

// C0 bit 8, C2 bit 10, C3 bit 14
inline void x87_compare(X86Context& ctx, double a, double b) {
    uint16_t c;
    if (std::isnan(a) || std::isnan(b)) c = 0x4500;
    else if (a > b) c = 0;
    else if (a < b) c = 0x0100;
    else c = 0x4000;
    ctx.fsw = uint16_t((ctx.fsw & ~0x4500) | c);
}

// TOP lives in status word bits 11 to 13; the recompiled function holds the top values itself (codegen_fp.cpp)
inline uint16_t x87_status(X86Context& ctx, uint32_t held) {
    return uint16_t((ctx.fsw & ~0x3800) | (((ctx.top - held) & 7) << 11));
}

inline double x87_round(X86Context& ctx, double v) {
    switch ((ctx.fcw >> 10) & 3) {  // control word RC field
        case 0: return std::nearbyint(v);
        case 1: return std::floor(v);
        case 2: return std::ceil(v);
        default: return std::trunc(v);
    }
}

// out of range gives the integer indefinite value, as the FPU does
inline int32_t x87_to_i32(X86Context& ctx, double v) {
    double r = x87_round(ctx, v);
    if (!(r >= -2147483648.0 && r <= 2147483647.0)) return INT32_MIN;
    return int32_t(r);
}
inline int16_t x87_to_i16(X86Context& ctx, double v) {
    double r = x87_round(ctx, v);
    if (!(r >= -32768.0 && r <= 32767.0)) return INT16_MIN;
    return int16_t(r);
}
inline int64_t x87_to_i64(X86Context& ctx, double v) {
    double r = x87_round(ctx, v);
    if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) return INT64_MIN;
    return int64_t(r);
}

inline double x87_load80(const uint8_t* p) {
    uint64_t mant;
    uint16_t se;
    std::memcpy(&mant, p, 8);
    std::memcpy(&se, p + 8, 2);
    int sign = se >> 15;
    int exp = se & 0x7FFF;
    double v;
    if (exp == 0 && mant == 0) v = 0.0;
    else if (exp == 0x7FFF) v = (mant << 1) ? NAN : INFINITY;
    else v = std::ldexp(double(mant), exp - 16383 - 63);
    return sign ? -v : v;
}

inline void x87_store80(uint8_t* p, double v) {
    uint64_t mant = 0;
    uint16_t se = std::signbit(v) ? 0x8000 : 0;
    double a = std::fabs(v);
    if (std::isnan(v)) {
        se |= 0x7FFF;
        mant = 0xC000000000000000ull;
    } else if (std::isinf(v)) {
        se |= 0x7FFF;
        mant = 0x8000000000000000ull;
    } else if (a != 0.0) {
        int e;
        double m = std::frexp(a, &e);  // a = m * 2^e, m in [0.5,1)
        mant = uint64_t(std::ldexp(m, 64));
        se |= uint16_t(e - 1 + 16383);
    }
    std::memcpy(p, &mant, 8);
    std::memcpy(p + 8, &se, 2);
}

inline void x87_examine(X86Context& ctx, double v) {
    // FXAM class into C3 C2 C0, C1 = sign
    uint16_t c;
    if (std::isnan(v)) c = 0x0100;
    else if (std::isinf(v)) c = 0x0500;
    else if (v == 0.0) c = 0x4000;
    else if (std::fpclassify(v) == FP_SUBNORMAL) c = 0x4400;
    else c = 0x0400;
    if (std::signbit(v)) c |= 0x0200;
    ctx.fsw = uint16_t((ctx.fsw & ~0x4700) | c);
}

inline float sse_min(float a, float b) { return a < b ? a : b; }
inline float sse_max(float a, float b) { return a > b ? a : b; }

// The lane by lane 128 bit operations as one vector operation. As a loop over the lanes GCC took many of them apart
// again on ARM64, into four scalar operations. (The compiler's vector types rather than NEON's: the same code for the PC
// and the Switch, so a profile taken on the one fits the other.)
typedef float x86_v4f __attribute__((vector_size(16)));
typedef uint32_t x86_v4u __attribute__((vector_size(16)));
#define SSE_LANES(name, type, expr)                          \
    inline X86Xmm name(const X86Xmm& x, const X86Xmm& y) {   \
        type a, b;                                           \
        std::memcpy(&a, &x, 16);                             \
        std::memcpy(&b, &y, 16);                             \
        a = expr;                                            \
        X86Xmm r;                                            \
        std::memcpy(&r, &a, 16);                             \
        return r;                                            \
    }
SSE_LANES(sse_vadd, x86_v4f, a + b)
SSE_LANES(sse_vsub, x86_v4f, a - b)
SSE_LANES(sse_vmul, x86_v4f, a * b)
SSE_LANES(sse_vdiv, x86_v4f, a / b)
SSE_LANES(sse_vand, x86_v4u, a & b)
SSE_LANES(sse_vandn, x86_v4u, ~a & b)
SSE_LANES(sse_vor, x86_v4u, a | b)
SSE_LANES(sse_vxor, x86_v4u, a ^ b)
#undef SSE_LANES

inline uint32_t sse_cmp(float a, float b, int pred) {
    bool r;
    switch (pred & 7) {
        case 0: r = a == b; break;
        case 1: r = a < b; break;
        case 2: r = a <= b; break;
        case 3: r = std::isnan(a) || std::isnan(b); break;
        case 4: r = !(a == b); break;
        case 5: r = !(a < b); break;
        case 6: r = !(a <= b); break;
        default: r = !(std::isnan(a) || std::isnan(b)); break;
    }
    return r ? 0xFFFFFFFFu : 0u;
}

inline int32_t sse_cvt(float v) {
    float r = std::nearbyint(v);
    if (!(r >= -2147483648.0f && r < 2147483648.0f)) return INT32_MIN;
    return int32_t(r);
}
inline int32_t sse_cvtt(float v) {
    if (!(v >= -2147483648.0f && v < 2147483648.0f)) return INT32_MIN;
    return int32_t(v);
}

template <typename T>
constexpr T sat(int64_t v) {
    constexpr int64_t lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
    return T(v < lo ? lo : v > hi ? hi : v);
}
static_assert(sat<int16_t>(-300) == -300 && sat<int16_t>(40000) == 32767 && sat<int8_t>(-5) == -5);

// lane wise helpers on 64 bit MMX values
template <typename T, typename F>
inline uint64_t mmx_map2(uint64_t a, uint64_t b, F f) {
    constexpr int n = 8 / sizeof(T);
    T x[n], y[n], r[n];
    std::memcpy(x, &a, 8);
    std::memcpy(y, &b, 8);
    for (int i = 0; i < n; i++) r[i] = T(f(x[i], y[i]));
    uint64_t out;
    std::memcpy(&out, r, 8);
    return out;
}

// rep movs: element by element semantics, fast path when the ranges cannot interfere
inline void x86_rep_movs(const X86Context& ctx, uint8_t* base, uint32_t& ecx, uint32_t& esi, uint32_t& edi, uint32_t w) {
    uint32_t n = ecx;
    if (!n) return;
    uint32_t bytes = n * w;
    ecx = 0;
    if (!ctx.df && (edi - esi >= bytes || edi <= esi)) {
        std::memmove(base + edi, base + esi, bytes);
        esi += bytes;
        edi += bytes;
        return;
    }
    int32_t d = ctx.df ? -int32_t(w) : int32_t(w);
    for (; n; n--) {
        std::memcpy(base + edi, base + esi, w);
        esi += d;
        edi += d;
    }
}

inline void x86_rep_stos(const X86Context& ctx, uint8_t* base, uint32_t eax, uint32_t& ecx, uint32_t& edi, uint32_t w) {
    uint32_t n = ecx;
    if (!n) return;
    ecx = 0;
    if (!ctx.df && w == 1) {
        std::memset(base + edi, uint8_t(eax), n);
        edi += n;
        return;
    }
    int32_t d = ctx.df ? -int32_t(w) : int32_t(w);
    for (; n; n--) {
        std::memcpy(base + edi, &eax, w);
        edi += d;
    }
}
