#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

#include "analysis.h"

// Which registers cross each call, over the whole program. The generated functions keep the guest registers in locals;
// a value passes through X86Context only where the other side reads it. Direct calls are followed exactly. Calls through
// pointers go by the compiler's convention: ecx and edx in, eax and edx out, ebx, esi, edi and ebp kept.
using Regs = uint32_t;
enum : Regs {
    kEax = 1u << 0, kEcx = 1u << 1, kEdx = 1u << 2, kEbx = 1u << 3, kEsp = 1u << 4, kEbp = 1u << 5, kEsi = 1u << 6, kEdi = 1u << 7,
    kXmm0 = 1u << 8,  // to bit 15
    kXmm = 0xFF00u,
    kFlags = 1u << 16,
    kKept = kEbx | kEbp | kEsi | kEdi,
    kScratch = kEax | kEcx | kEdx | kXmm,
};

struct FuncRegs {
    Regs uses = 0;                                // read from the caller
    Regs mods = 0;                                // may come back changed
    Regs sets = 0;                                // of these, with a value of some use: not just lost to a call
    Regs exits = 0;                               // of these, handed back in ctx (esp always is)
    int pops = -1;                                // what a call adds to esp, return address included; -1 unknown
    std::set<uint32_t> dropped;                   // pushes and pops (leave) that only keep a register for the caller
    std::unordered_map<uint32_t, Regs> reload;    // by call: what is read back from ctx after it
    std::unordered_map<uint32_t, int> depth;      // by call through a pointer: esp after it, from the entry's (checked builds)
    std::set<uint32_t> frame_calls;               // calls through a pointer that hand over ebp (the CRT's EH funclets)
};

class RegFlow {
public:
    explicit RegFlow(Analysis& an) : an_(an) {}
    void Run();
    const FuncRegs& At(uint32_t f) const { return funcs_[index_.at(f)].r; }

private:
    enum class Esp : uint8_t { Add, FromEbp, Align, Odd };
    struct Ins {
        uint32_t va = 0, next = 0;
        Flow flow = Flow::Normal;
        Regs use = 0, def = 0, mod = 0;  // def: written whole, nothing of the old value left
        Esp esp = Esp::Add;
        int32_t esp_add = 0;
        int push = -1, pop = -1;         // register pushed or popped whole
        bool stack_push = false, stack_pop = false, leave = false;
        bool ebp_from_esp = false;       // mov ebp, esp / lea ebp, [esp + n]
        bool ebp_moved = false;          // add ebp, n
        int32_t ebp_add = 0;
        int mem_base = -1;               // 4 or 5: a memory operand at [esp + n] or [ebp + n] with no index
        int32_t mem_disp = 0;
        uint8_t mem_size = 0;
        bool mem_read = false, mem_write = false;
        int load = -1;                   // mov r32, [mem]
        int callee = -1;                 // Call
        int32_t probe = 0;               // a call of _chkstk: the bytes it takes
        std::vector<int> succ;           // indices in the function
        std::vector<int> tails;          // functions jumped to
    };
    struct Func {
        uint32_t va = 0;
        std::vector<Ins> ins;
        int entry = 0;
        FuncRegs r;
        Regs need = 0;                   // read by a direct caller after the call
        bool external = false;           // reached through a pointer or by the host
        const char* why = "";            // for REGFLOW_DEBUG
        uint32_t why_at = 0;
        bool odd = false;                // does not leave the stack as a compiled function does
        std::set<int> callers;
        std::vector<int> esp, ebp;       // offsets from the entry's esp, kNone unknown
    };
    static constexpr int kNone = INT32_MIN, kAligned = -(1 << 28);

    void Decode(Func& f);
    bool SolveStack(Func& f, bool backward);
    int Added(const Ins& in) const;
    void Shape();       // pops and odd
    bool Absorb();
    void MarkExternal();
    void Dump(const char* path) const;
    bool Analyze(int fi, std::vector<int>& again);

    Analysis& an_;
    std::set<uint32_t> probes_;
    std::vector<Func> funcs_;
    std::unordered_map<uint32_t, int> index_;
};
