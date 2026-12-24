#include "regflow.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>

namespace {

// Liveness in two halves. The low one is a value some instruction reads; the high one a value the function only hands
// back. Going back over a way that never sets it, the second is no reason to ask the caller for one: a compiler counts
// a register as lost to a call that may change it, so nobody reads what such a return leaves there.
using Live = uint64_t;
constexpr Live Handed(Regs r) { return Live(r) << 32; }
constexpr Live Both(Regs r) { return Live(r) | Handed(r); }
constexpr Regs Any(Live v) { return Regs(v) | Regs(v >> 32); }

int Gpr(ZydisRegister r) {
    ZydisRegister w = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LEGACY_32, r);
    return w >= ZYDIS_REGISTER_EAX && w <= ZYDIS_REGISTER_EDI ? int(w - ZYDIS_REGISTER_EAX) : -1;
}

Regs RegBit(ZydisRegister r) {
    int g = Gpr(r);
    if (g >= 0) return 1u << g;
    if (r >= ZYDIS_REGISTER_XMM0 && r <= ZYDIS_REGISTER_XMM7) return kXmm0 << (r - ZYDIS_REGISTER_XMM0);
    return 0;
}

constexpr int kEspI = 4, kEbpI = 5;

bool IsReg32(const ZydisDecodedOperand& o) {
    return o.type == ZYDIS_OPERAND_TYPE_REGISTER && o.reg.value >= ZYDIS_REGISTER_EAX && o.reg.value <= ZYDIS_REGISTER_EDI;
}

}  // namespace

void RegFlow::Decode(Func& f) {
    std::vector<uint32_t> body = an_.Body(f.va);
    std::unordered_map<uint32_t, int> at;
    for (size_t i = 0; i < body.size(); i++) at[body[i]] = int(i);
    f.ins.assign(body.size(), {});
    f.entry = body.empty() ? 0 : at.at(f.va);
    int32_t eax_is = 0;  // a frame over a page: mov eax, size; call _chkstk
    for (size_t i = 0; i < body.size(); i++) {
        Ins& n = f.ins[i];
        n.va = body[i];
        const Insn* info = an_.InsnAt(n.va);
        ZydisDecodedInstruction in;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!info || info->flow == Flow::Invalid || !an_.Decode(n.va, in, ops)) {
            n.flow = Flow::Stop;
            continue;
        }
        n.flow = info->flow;
        auto go = [&](uint32_t t) {
            auto it = at.find(t);
            if (it != at.end()) n.succ.push_back(it->second);
            else if (auto fn = index_.find(t); fn != index_.end()) n.tails.push_back(fn->second);
        };
        uint32_t next = n.next = n.va + info->len;
        if (n.flow == Flow::Normal || n.flow == Flow::Call || n.flow == Flow::CallIndirect || n.flow == Flow::Jcc) go(next);
        if (n.flow == Flow::Jcc || n.flow == Flow::Jmp) go(info->target);
        if (n.flow == Flow::JmpIndirect) {
            auto jt = an_.jump_tables.find(n.va);
            if (jt != an_.jump_tables.end()) {
                std::set<uint32_t> targets(jt->second.targets.begin(), jt->second.targets.end());
                for (uint32_t t : targets) go(t);
                n.flow = Flow::Jmp;  // its default never runs
            }
        }

        auto m = in.mnemonic;
        for (int k = 0; k < in.operand_count; k++) {
            const auto& o = ops[k];
            if (o.type == ZYDIS_OPERAND_TYPE_MEMORY) {
                n.use |= RegBit(o.mem.base) | RegBit(o.mem.index);
                if (k < in.operand_count_visible && o.mem.index == ZYDIS_REGISTER_NONE && m != ZYDIS_MNEMONIC_LEA &&
                    (Gpr(o.mem.base) == kEspI || Gpr(o.mem.base) == kEbpI)) {
                    n.mem_base = Gpr(o.mem.base);
                    n.mem_disp = int32_t(o.mem.disp.value);
                    n.mem_size = uint8_t(std::min(o.size / 8, 255));
                    n.mem_read = o.actions & ZYDIS_OPERAND_ACTION_MASK_READ;
                    n.mem_write = o.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE;
                }
            } else if (o.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                Regs b = RegBit(o.reg.value);
                if (!b) continue;
                if (o.actions & ZYDIS_OPERAND_ACTION_MASK_READ) n.use |= b;
                if (o.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) {
                    // A write of part of a register keeps the rest, which matters only where someone put it there: from
                    // the caller, or left by a call, it is whatever the compiler last had in it
                    if (o.actions & ZYDIS_OPERAND_ACTION_WRITE) n.def |= b;
                    n.mod |= b;
                }
            }
        }
        if (m == ZYDIS_MNEMONIC_MOVHPS || m == ZYDIS_MNEMONIC_MOVLHPS || m == ZYDIS_MNEMONIC_MOVHLPS) {
            n.use |= n.mod & kXmm;  // the other half
            n.def &= ~kXmm;
        }
        if (m == ZYDIS_MNEMONIC_BSF || m == ZYDIS_MNEMONIC_BSR) {  // of 0 they leave the register
            n.use |= RegBit(ops[0].reg.value);
            n.def &= ~RegBit(ops[0].reg.value);
        }
        // independent of the old value
        if (in.operand_count_visible >= 2 && ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            bool same = ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[0].reg.value == ops[1].reg.value;
            bool imm = ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE;
            Regs b = RegBit(ops[0].reg.value);
            if ((same && (m == ZYDIS_MNEMONIC_XOR || m == ZYDIS_MNEMONIC_SUB || m == ZYDIS_MNEMONIC_SBB || m == ZYDIS_MNEMONIC_XORPS)) ||
                (imm && m == ZYDIS_MNEMONIC_AND && ops[1].imm.value.u == 0) ||
                (imm && m == ZYDIS_MNEMONIC_OR && ops[1].imm.value.s == -1))
                n.use &= ~b;
        }
        if (in.cpu_flags) {
            constexpr uint32_t kFive = ZYDIS_CPUFLAG_CF | ZYDIS_CPUFLAG_PF | ZYDIS_CPUFLAG_ZF | ZYDIS_CPUFLAG_SF | ZYDIS_CPUFLAG_OF;
            uint32_t w = in.cpu_flags->modified | in.cpu_flags->set_0 | in.cpu_flags->set_1 | in.cpu_flags->undefined;
            if (in.cpu_flags->tested & kFive) n.use |= kFlags;
            if (w & kFive) n.mod |= kFlags;
            bool by_cl = false;  // a count of 0 leaves them
            for (int k = 0; k < in.operand_count_visible; k++)
                by_cl |= ops[k].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[k].reg.value == ZYDIS_REGISTER_CL;
            if ((w & kFive) == kFive && !by_cl && !(in.attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE)))
                n.def |= kFlags;
        }

        // padding the assembler writes as an instruction: lea ebx, [ebx], mov edi, edi
        if (in.operand_count_visible == 2 && IsReg32(ops[0]) &&
            ((m == ZYDIS_MNEMONIC_LEA && ops[1].mem.base == ops[0].reg.value && ops[1].mem.index == ZYDIS_REGISTER_NONE && !ops[1].mem.disp.value) ||
             (m == ZYDIS_MNEMONIC_MOV && ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[1].reg.value == ops[0].reg.value))) {
            n.use = n.def = n.mod = 0;
            continue;
        }

        // esp
        auto imm = [&](int k) { return int32_t(ops[k].imm.value.s); };
        bool writes_esp = n.mod & kEsp;
        n.use &= ~kEsp;
        n.def &= ~kEsp;
        n.mod &= ~kEsp;
        if (n.flow == Flow::Call) {
            if (info->target == next) {
                n.flow = Flow::Normal;  // call $+5
                n.esp_add = -4;
                n.stack_push = true;
            } else if (auto fn = index_.find(info->target); fn != index_.end()) {
                n.callee = fn->second;
                if (probes_.count(info->target)) n.probe = eax_is;
            } else {
                n.flow = Flow::CallIndirect;
            }
        } else if (n.flow == Flow::Ret) {
            n.esp_add = 4 + (in.operand_count_visible ? int32_t(ops[0].imm.value.u) : 0);
        } else if (n.flow == Flow::CallIndirect || n.flow == Flow::JmpIndirect) {
        } else if (m == ZYDIS_MNEMONIC_PUSH || m == ZYDIS_MNEMONIC_PUSHFD) {
            n.esp_add = ops[0].size == 16 && ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE ? -2 : -4;
            n.stack_push = true;
            if (m == ZYDIS_MNEMONIC_PUSH && IsReg32(ops[0])) n.push = Gpr(ops[0].reg.value);
        } else if (m == ZYDIS_MNEMONIC_POP || m == ZYDIS_MNEMONIC_POPFD) {
            n.esp_add = m == ZYDIS_MNEMONIC_POP && ops[0].size == 16 ? 2 : 4;
            n.stack_pop = true;
            if (m == ZYDIS_MNEMONIC_POP && IsReg32(ops[0])) n.pop = Gpr(ops[0].reg.value);
            if (n.pop == kEspI) n.esp = Esp::Odd;
        } else if (m == ZYDIS_MNEMONIC_LEAVE) {
            n.leave = true;
            n.esp = Esp::FromEbp;
            n.esp_add = 4;
            n.mod |= kEbp;
        } else if (writes_esp) {
            bool r1 = in.operand_count_visible >= 2 && ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER;
            bool i1 = in.operand_count_visible >= 2 && ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE;
            if (m == ZYDIS_MNEMONIC_ADD && i1) n.esp_add = imm(1);
            else if (m == ZYDIS_MNEMONIC_SUB && i1) n.esp_add = -imm(1);
            else if (m == ZYDIS_MNEMONIC_LEA && ops[1].mem.index == ZYDIS_REGISTER_NONE && Gpr(ops[1].mem.base) == kEspI)
                n.esp_add = int32_t(ops[1].mem.disp.value);
            else if (m == ZYDIS_MNEMONIC_LEA && ops[1].mem.index == ZYDIS_REGISTER_NONE && Gpr(ops[1].mem.base) == kEbpI) {
                n.esp = Esp::FromEbp;
                n.esp_add = int32_t(ops[1].mem.disp.value);
            } else if (m == ZYDIS_MNEMONIC_MOV && r1 && Gpr(ops[1].reg.value) == kEbpI) {
                n.esp = Esp::FromEbp;
            } else if (m == ZYDIS_MNEMONIC_AND && i1) {
                n.esp = Esp::Align;
            } else {
                n.esp = Esp::Odd;
            }
        }
        if (IsReg32(ops[0]) && Gpr(ops[0].reg.value) == kEbpI && in.operand_count_visible >= 2) {
            if (m == ZYDIS_MNEMONIC_MOV && ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && Gpr(ops[1].reg.value) == kEspI)
                n.ebp_from_esp = true;
            if (m == ZYDIS_MNEMONIC_LEA && ops[1].mem.index == ZYDIS_REGISTER_NONE && Gpr(ops[1].mem.base) == kEspI) {
                n.ebp_from_esp = true;
                n.ebp_add = int32_t(ops[1].mem.disp.value);
            }
            // "lea ebp, [esp - 0x70]" frames move it back before the leave
            if ((m == ZYDIS_MNEMONIC_ADD || m == ZYDIS_MNEMONIC_SUB) && ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                n.ebp_moved = true;
                n.ebp_add = m == ZYDIS_MNEMONIC_ADD ? imm(1) : -imm(1);
            }
        }
        if (n.mod & kEax)
            eax_is = m == ZYDIS_MNEMONIC_MOV && ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE ? int32_t(ops[1].imm.value.u) : 0;
        if (m == ZYDIS_MNEMONIC_MOV && in.operand_count_visible == 2 && IsReg32(ops[0]) && ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY)
            n.load = Gpr(ops[0].reg.value);
    }
}

// what an instruction adds to esp, kNone unknown
int RegFlow::Added(const Ins& in) const {
    if (in.flow == Flow::Call) {
        if (in.probe) return -in.probe;
        int pops = funcs_[in.callee].r.pops;
        return pops < 0 ? kNone : pops - 4;
    }
    if (in.flow == Flow::CallIndirect || in.flow == Flow::JmpIndirect) return kNone;
    return in.flow != Flow::Ret && in.esp == Esp::Add ? in.esp_add : kNone;
}

// The offset of esp from its value at the entry, before every instruction: forward from the entry, through ebp where
// the function keeps a frame, and with backward also from the returns, which find it at 0 (what a call through a
// pointer takes off the stack is not known). False if two ways to an instruction disagree or a return is not at 0.
bool RegFlow::SolveStack(Func& f, bool backward) {
    size_t n = f.ins.size();
    f.esp.assign(n, kNone);
    std::vector<int> ebp(n, kNone);  // the same for ebp's value, kNone: something else
    std::vector<std::vector<int>> preds(n);
    for (size_t i = 0; i < n; i++)
        for (int s : f.ins[i].succ) preds[s].push_back(int(i));
    bool ok = true;
    std::vector<int> work;
    auto set = [&](int i, int v) {
        if (f.esp[i] == kNone) {
            f.esp[i] = v;
            work.push_back(i);
        } else if (f.esp[i] != v) {
            ok = false;
            f.why_at = f.ins[i].va;
        }
    };
    auto add = [&](const Ins& in) { return Added(in); };
    if (!n) return false;
    set(f.entry, 0);
    // esp once the prologue is through: a call through a pointer from there has no arguments to take off the stack
    // (above it registers may have been popped early and arguments pushed since)
    int level = 0;
    if (backward) {
        int esp = 0;
        Regs first = kKept;
        for (int i = f.entry;;) {
            const Ins& in = f.ins[i];
            int d = Added(in);
            if (d == kNone || in.flow != Flow::Normal || in.succ.size() != 1) break;
            esp += d;
            if (in.push >= 0 && (first >> in.push & 1)) {
                first &= ~(1u << in.push);
                level = esp;
            } else if (d < 0 && !in.stack_push && !(~first & kKept & ~kEbp)) {
                level = esp;  // the locals; later ones make room for a structure passed by value
            } else if (d < 0 && (~first & kKept & ~kEbp)) {
                break;
            }
            i = in.succ[0];
        }
        for (size_t i = 0; i < n; i++) {
            const Ins& in = f.ins[i];
            if (in.flow == Flow::Ret) set(int(i), 0);
            if (in.flow == Flow::Jmp && in.succ.empty() && in.tails.size() == 1 && !funcs_[in.tails[0]].odd) set(int(i), 0);
        }
    }
    auto leads_out = [&](int i) {
        for (int k = 0; k < 12; k++) {
            const Ins& in = f.ins[i];
            if (in.flow == Flow::Ret || in.leave || (in.flow == Flow::Jmp && in.succ.empty())) return true;
            if (in.flow != Flow::Normal || in.stack_push || in.succ.size() != 1) return false;
            i = in.succ[0];
        }
        return false;
    };
    for (bool changed = true; changed;) {
        changed = false;
        while (!work.empty()) {
            int i = work.back();
            work.pop_back();
            const Ins& in = f.ins[i];
            if (int d = add(in); d != kNone)
                for (int s : in.succ) set(s, f.esp[i] + d);
            else if (in.esp == Esp::Align)  // offsets of their own from here, until ebp brings the frame's back
                for (int s : in.succ) set(s, kAligned);
            else if (backward && in.flow == Flow::CallIndirect && f.esp[i] == level)
                for (int s : in.succ) set(s, f.esp[i]);
            for (int p : preds[i])
                if (int d = add(f.ins[p]); d != kNone && backward) set(p, f.esp[i] - d);
        }
        // ebp as a frame pointer: forward with all ways agreeing
        std::vector<uint8_t> seen(n, 0);
        std::fill(ebp.begin(), ebp.end(), kNone);
        std::vector<int> w{f.entry};
        seen[f.entry] = 1;
        while (!w.empty()) {
            int i = w.back();
            w.pop_back();
            const Ins& in = f.ins[i];
            int out = ebp[i];
            if (in.ebp_from_esp) out = f.esp[i] == kNone ? kNone : f.esp[i] + in.ebp_add;
            else if (in.ebp_moved) out = out == kNone ? kNone : out + in.ebp_add;
            else if (in.mod & kEbp) out = kNone;
            else if (in.flow == Flow::Call && (funcs_[in.callee].r.mods & kEbp)) out = kNone;
            for (int s : in.succ) {
                if (!seen[s]) {
                    seen[s] = 1;
                    ebp[s] = out;
                    w.push_back(s);
                } else if (ebp[s] != out && ebp[s] != kNone) {
                    ebp[s] = kNone;
                    w.push_back(s);
                }
            }
        }
        for (size_t i = 0; i < n; i++) {
            const Ins& in = f.ins[i];
            if (in.esp != Esp::FromEbp || ebp[i] == kNone) continue;
            for (int s : in.succ)
                if (f.esp[s] == kNone) {
                    set(s, ebp[i] + in.esp_add);
                    changed = true;
                } else if (f.esp[s] != ebp[i] + in.esp_add) {
                    ok = false;
                    f.why_at = in.va;
                }
        }
        // "pop edi; pop esi; pop ebx; leave" after a call through a pointer: leave says nothing of esp before it, but the
        // pops take what the prologue's pushes put there. What follows from one is checked against all others.
        if (backward && !changed)
            for (size_t i = 1; i < n && !changed; i++) {
                const Ins& in = f.ins[i];
                if (in.pop < 0 || !(kKept >> in.pop & 1) || f.esp[i] != kNone || f.ins[i - 1].stack_push) continue;
                if (!leads_out(int(i))) continue;  // "push 4; ..; pop ebx" loads a constant
                for (const Ins& p : f.ins)
                    if (p.push == in.pop && f.esp[&p - f.ins.data()] != kNone) {
                        set(int(i), f.esp[&p - f.ins.data()] - 4);
                        changed = true;
                        break;
                    }
            }
    }
    f.ebp = std::move(ebp);
    for (size_t i = 0; i < n; i++) {
        const Ins& in = f.ins[i];
        if (f.esp[i] == kNone) continue;
        bool at_end = in.flow == Flow::Ret ? f.esp[i] == 0 : in.tails.empty() || add(in) == kNone || f.esp[i] + add(in) == 0;
        if (at_end && !(f.esp[i] >= 0 && in.stack_pop)) continue;  // no pop takes the return address
        ok = false;
        f.why_at = in.va;
    }
    return ok;
}

// how each function leaves the stack
void RegFlow::Shape() {
    auto pops_of = [&](Func& f) {
        int v = kNone;
        for (const Ins& in : f.ins) {
            int p = kNone;
            if (in.flow == Flow::Ret) p = in.esp_add;
            for (int t : in.tails) {
                int q = funcs_[t].r.pops;
                if (q < 0) return -1;
                if (p != kNone && p != q) return -1;
                p = q;
            }
            if (in.flow == Flow::JmpIndirect) return -1;
            if (p == kNone) continue;
            if (v != kNone && v != p) return -1;
            v = p;
        }
        return v == kNone ? -1 : v;
    };
    for (Func& f : funcs_) {
        int v = -1;
        for (const Ins& in : f.ins)
            if (in.flow == Flow::Ret) v = in.esp_add;
        f.r.pops = v;
        f.odd = false;
    }
    for (int round = 0; round < 12; round++) {
        bool changed = false;
        for (Func& f : funcs_) {
            if (f.odd) continue;
            // an unusual write of esp is fine in a function whose frame pointer brings it back before the return
            f.why = "";
            bool ok = SolveStack(f, false);
            if (!ok) f.why = "forward";
            bool odd_write = false;
            for (const Ins& in : f.ins) odd_write |= in.esp == Esp::Odd;
            for (size_t i = 0; i < f.ins.size() && ok; i++) {
                const Ins& in = f.ins[i];
                if ((in.flow == Flow::Ret || !in.tails.empty()) && odd_write && f.esp[i] == kNone) ok = false, f.why = "write";
                if (in.esp == Esp::FromEbp && f.ebp[i] == kNone) ok = false, f.why = "ebp";
            }
            if (ok && !(ok = SolveStack(f, true))) f.why = "backward";
            if (!ok) f.odd = true;
            int pops = f.odd ? -1 : pops_of(f);
            if (pops != f.r.pops || f.odd) changed = true;
            f.r.pops = pops;
        }
        if (!changed) break;
    }
}

// Code found as a function of its own that belongs to the ones before it becomes part of each: a tail several functions
// jump to in the middle of their frame ("pop esi; leave; ret"), and a false start (a constant that looked like a
// pointer to it), which the function runs into. By itself such a piece can look whole: "push esi; call [eax]; pop esi"
// passes an argument and then takes back what the function before it saved.
bool RegFlow::Absorb() {
    size_t n = 0, insns = 0, runs = 0;
    std::set<uint32_t> hosts;  // the host's own version has to be called (tools/check_host_reads.py looks for others)
    for (auto& [name, va] : an_.cfg.symbols) hosts.insert(va);
    auto add = [&](int t) {
        if (hosts.count(funcs_[t].va)) return false;
        if (!an_.fragments.insert(funcs_[t].va).second) return false;
        n++;
        insns += funcs_[t].ins.size();
        return true;
    };
    for (Func& f : funcs_) {
        SolveStack(f, false);
        for (size_t i = 0; i < f.ins.size(); i++) {
            const Ins& in = f.ins[i];
            for (int t : in.tails) {
                bool falls = in.flow != Flow::Jmp && funcs_[t].va == in.next;
                int d = in.flow == Flow::Call || in.flow == Flow::Normal || in.flow == Flow::CallIndirect ? Added(in) : 0;
                bool known = f.esp[i] != kNone && d != kNone;
                if (known && f.esp[i] + d == 0) continue;  // a call in the place of the return
                if (funcs_[t].odd) add(t);
                else if (known || falls) runs += add(t);
            }
        }
    }
    std::fprintf(stderr, "registers: %zu shared tails (%zu whole by themselves), %zu instructions\n", n, runs, insns);
    return n != 0;
}

void RegFlow::MarkExternal() {
    const xbe::Image& img = an_.img;
    for (auto& s : img.sections)
        for (uint32_t o = s.raw; o + 4 <= s.raw + s.rsize; o++)
            if (auto it = index_.find(img.U32(o)); it != index_.end()) funcs_[it->second].external = true;
    auto mark = [&](uint32_t va) {
        if (auto it = index_.find(va); it != index_.end()) funcs_[it->second].external = true;
    };
    mark(img.entry);
    for (auto& [va, name] : an_.cfg.functions) mark(va);
    for (uint32_t c : an_.continuations) mark(c);
}

// One function with what is known of its callees; again gets the functions whose own result depends on what changed
bool RegFlow::Analyze(int fi, std::vector<int>& again) {
    Func& f = funcs_[fi];
    size_t n = f.ins.size();
    if (!n) return false;
    const FuncRegs before = f.r;

    // the kept registers: whose value each holds, and where on the stack the entry's was put
    enum : uint8_t { Entry, Back, Other };
    struct State {
        uint8_t v[8];
        int slot[8];
        bool operator==(const State& o) const { return !std::memcmp(this, &o, sizeof *this); }
    };
    static const int kKeptI[4] = {3, 5, 6, 7};
    std::vector<State> st(n);
    std::vector<uint8_t> seen(n, 0);
    State s0;
    std::memset(&s0, 0, sizeof s0);
    for (int& x : s0.slot) x = kNone;
    Regs keep_real = f.odd ? kKept : 0;  // pushes that stay: read by someone else, or not understood
    Regs entry_push = 0;                 // of these, the entry's value is pushed for a reader
    std::map<uint32_t, int> dropped;     // push or pop of a kept register, only for the caller
    Regs lost = 0;                       // kept registers that return changed

    auto step = [&](int i, State s, bool note) {
        const Ins& in = f.ins[i];
        int esp = f.odd ? kNone : f.esp[i];
        auto invalid = [&](int off, int size, bool reads, int into) {
            for (int r : kKeptI) {
                if (s.slot[r] == kNone || s.slot[r] >= off + size || off >= s.slot[r] + 4) continue;
                if (reads && into == r && off == s.slot[r]) {
                    keep_real |= 1u << r;
                    continue;
                }
                keep_real |= 1u << r;
                if (!reads) s.slot[r] = kNone;
            }
        };
        if (in.mem_base >= 0) {
            int b = in.mem_base == kEspI ? esp : (f.odd ? kNone : f.ebp[i]);
            if (b != kNone) {
                if (in.mem_read) invalid(b + in.mem_disp, in.mem_size, true, in.load);
                if (in.mem_write) invalid(b + in.mem_disp, in.mem_size, false, -1);
            }
        }
        Regs mod = in.mod;
        if (in.push >= 0 && (kKept >> in.push & 1) && s.v[in.push] != Other) {
            int r = in.push;
            if (esp != kNone && s.slot[r] == kNone) {
                invalid(esp - 4, 4, false, -1);
                s.slot[r] = esp - 4;
                if (note) dropped[in.va] = r;
            } else {
                keep_real |= 1u << r;
            }
        } else if (in.stack_push) {
            if (esp != kNone) invalid(esp + in.esp_add, -in.esp_add, false, -1);
        } else if (in.pop >= 0 && (kKept >> in.pop & 1)) {
            int r = in.pop;
            mod &= ~(1u << r);
            if (esp != kNone && s.slot[r] == esp) {
                s.v[r] = Back;
                s.slot[r] = kNone;
                if (note) dropped[in.va] = r;
            } else {
                if (esp != kNone) invalid(esp, 4, true, -1);
                s.v[r] = Other;
            }
        } else if (in.stack_pop) {
            if (esp != kNone) invalid(esp, 4, true, -1);
        } else if (in.leave) {
            mod &= ~kEbp;
            int at = f.odd ? kNone : f.ebp[i];
            if (at != kNone && s.slot[kEbpI] == at) {
                s.v[kEbpI] = Back;
                s.slot[kEbpI] = kNone;
                if (note) dropped[in.va] = kEbpI;
            } else {
                s.v[kEbpI] = Other;
            }
        } else if (in.load >= 0 && (kKept >> in.load & 1) && in.mem_base >= 0) {
            int r = in.load, b = in.mem_base == kEspI ? esp : (f.odd ? kNone : f.ebp[i]);
            if (b != kNone && s.slot[r] == b + in.mem_disp) {
                mod &= ~(1u << r);
                s.v[r] = Back;
            }
        }
        if (in.flow == Flow::Call) {
            mod |= funcs_[in.callee].r.mods;
            Regs u = funcs_[in.callee].r.uses;
            for (int r : kKeptI)
                if ((u >> r & 1) && s.v[r] == Back) keep_real |= 1u << r;
        }
        for (int r : kKeptI) {
            if (mod >> r & 1) s.v[r] = Other;
            // uses after the restore need the value back
            if ((in.use >> r & 1) && in.push != r && s.v[r] == Back && !in.leave && in.pop != r) keep_real |= 1u << r;
        }
        // a slot above esp is gone: the entry's value was an argument, or the frame ends without the pop
        int after = kNone;
        if (in.flow == Flow::CallIndirect) after = in.succ.empty() || f.odd ? kNone : f.esp[in.succ[0]];
        else if (int d = Added(in); d != kNone) after = esp == kNone ? kNone : esp + d;
        else if (in.esp == Esp::FromEbp && !f.odd && f.ebp[i] != kNone) after = f.ebp[i] + in.esp_add;
        if (after != kNone)
            for (int r : kKeptI)
                if (s.slot[r] != kNone && s.slot[r] < after) {
                    s.slot[r] = kNone;
                    keep_real |= 1u << r;
                    if (s.v[r] != Back) entry_push |= 1u << r;
                }
        if (in.flow == Flow::Ret || in.flow == Flow::JmpIndirect || !in.tails.empty()) {
            for (int r : kKeptI) {
                if (s.v[r] == Other) lost |= 1u << r;
                if (s.slot[r] != kNone) keep_real |= 1u << r;
                for (int t : in.tails)
                    if ((funcs_[t].r.uses >> r & 1) && s.v[r] == Back) keep_real |= 1u << r;
                if (in.flow == Flow::JmpIndirect && s.v[r] == Back) continue;
            }
            for (int t : in.tails) lost |= funcs_[t].r.mods & kKept;
        }
        return s;
    };

    std::vector<int> work{f.entry};
    st[f.entry] = s0;
    seen[f.entry] = 1;
    while (!work.empty()) {
        int i = work.back();
        work.pop_back();
        State out = step(i, st[i], false);
        for (int s : f.ins[i].succ) {
            if (!seen[s]) {
                seen[s] = 1;
                st[s] = out;
                work.push_back(s);
                continue;
            }
            State m = st[s];
            for (int r : kKeptI) {
                m.v[r] = std::max(m.v[r], out.v[r]);
                if (m.slot[r] != out.slot[r]) {
                    if (m.slot[r] != kNone) keep_real |= 1u << r;
                    m.slot[r] = kNone;
                }
            }
            if (!(m == st[s])) {
                st[s] = m;
                work.push_back(s);
            }
        }
    }
    // the final states, everything noted
    lost = 0;
    for (size_t i = 0; i < n; i++)
        if (seen[i]) step(int(i), st[i], true);
    Regs elide = kKept & ~keep_real & ~lost;
    static const bool keep_all = std::getenv("REGFLOW_KEEP") != nullptr;  // to tell what dropping them changes
    // "lo-hi" in hex: only of functions in that range, to find the one it matters for
    static const std::pair<uint32_t, uint32_t> keep_in = [] {
        unsigned lo = 0, hi = UINT32_MAX;
        if (const char* v = std::getenv("REGFLOW_KEEP")) std::sscanf(v, "%x-%x", &lo, &hi);
        return std::pair<uint32_t, uint32_t>(lo, hi);
    }();
    if (keep_all && f.va >= keep_in.first && f.va < keep_in.second) elide = 0;
    f.r.dropped.clear();
    for (auto& [va, r] : dropped)
        if (elide >> r & 1) f.r.dropped.insert(va);

    // what may come back changed
    Regs mods = lost, sets = lost;
    for (const Ins& in : f.ins) {
        Regs m = in.mod;
        if (in.flow == Flow::Call) m |= funcs_[in.callee].r.mods;
        if (in.flow == Flow::CallIndirect || in.flow == Flow::JmpIndirect) m |= kScratch;
        for (int t : in.tails) m |= funcs_[t].r.mods;
        mods |= m & ~kKept;
        Regs v = in.mod;
        if (in.flow == Flow::Call) v |= funcs_[in.callee].r.sets;
        if (in.flow == Flow::CallIndirect || in.flow == Flow::JmpIndirect) v |= kEax | kEdx;
        for (int t : in.tails) v |= funcs_[t].r.sets;
        sets |= v & ~kKept;
    }
    f.r.mods |= mods;
    f.r.sets |= sets;

    // liveness, backward
    std::vector<Live> live(n, 0);
    std::vector<std::vector<int>> preds(n);
    for (size_t i = 0; i < n; i++)
        for (int s : f.ins[i].succ) preds[s].push_back(int(i));
    Regs hand = f.need | kEax;
    if (f.external) hand |= kEdx;
    hand &= f.r.sets;
    // what a compiled function keeps, and all that hand written code hands on, does pass through
    Live end = f.odd ? Live(hand) : Live(hand & kKept) | Handed(hand & ~kKept);
    auto after = [&](const Ins& in) {
        Live out = 0;
        for (int s : in.succ) out |= live[s];
        for (int t : in.tails) out |= funcs_[t].r.uses | (end & ~Both(funcs_[t].r.mods));
        return out;
    };
    std::vector<uint8_t> queued(n, 1);
    for (size_t i = 0; i < n; i++) work.push_back(int(i));
    while (!work.empty()) {
        int i = work.back();
        work.pop_back();
        queued[i] = 0;
        const Ins& in = f.ins[i];
        Live out = after(in);
        Regs use = in.use, def = in.def;
        if (f.r.dropped.count(in.va)) {
            if (in.push >= 0) use = 0;
            else def |= in.leave ? kEbp : 1u << in.pop;
        } else if (in.leave) {
            def |= kEbp;
        }
        if (in.flow == Flow::Ret) out = end;
        Live v;
        if (in.flow == Flow::Call) v = funcs_[in.callee].r.uses | (out & ~Both(funcs_[in.callee].r.mods));
        else if (in.flow == Flow::CallIndirect) v = use | kEcx | (out & ~Both(kScratch));
        else if (in.flow == Flow::JmpIndirect) v = use | kEax | kEcx | kEdx;
        else v = use | (out & ~Both(def));
        if (v != live[i]) {
            live[i] = v;
            for (int p : preds[i])
                if (!queued[p]) {
                    queued[p] = 1;
                    work.push_back(p);
                }
        }
    }
    f.r.uses |= Regs(live[f.entry]);

    // what the callees must hand back
    f.r.reload.clear();
    f.r.frame_calls.clear();
    f.r.depth.clear();
    auto need = [&](int gi, Regs regs, bool external) {
        Func& g = funcs_[gi];
        if ((regs & ~g.need) || (external && !g.external)) {
            g.need |= regs;
            g.external |= external;
            again.push_back(gi);
        }
    };
    // alloca on one of two ways leaves no one depth where they meet; such functions restore esp from ebp
    bool moving = std::any_of(f.ins.begin(), f.ins.end(), [&](const Ins& in) {
        return in.flow == Flow::Call && !in.probe && probes_.count(funcs_[in.callee].va);
    });
    for (size_t i = 0; i < n; i++) {
        const Ins& in = f.ins[i];
        Regs out = Any(after(in)) & ~kFlags;
        if (in.flow == Flow::Call) {
            Regs back = funcs_[in.callee].r.sets & out;
            need(in.callee, back, false);
            f.r.reload[in.va] = back;
        } else if (in.flow == Flow::CallIndirect) {
            f.r.reload[in.va] = out & (kEax | kEdx);
            if (!f.odd && !moving && !in.succ.empty() && f.esp[in.succ[0]] != kNone && f.esp[in.succ[0]] > kAligned / 2)
                f.r.depth[in.va] = f.esp[in.succ[0]];
            if (seen[i] && st[i].v[kEbpI] == Other && (f.odd || f.ebp[i] == kNone)) f.r.frame_calls.insert(in.va);
        }
        for (int t : in.tails) need(t, funcs_[t].r.sets & hand, f.external);
    }
    f.r.exits = hand & ~kFlags;
    return f.r.uses != before.uses || f.r.mods != before.mods || f.r.sets != before.sets;
}

// for tests that run the functions apart from the game (tools/recomp/difftest): each function's registers, and by
// return address what a call through a pointer takes off the stack beyond that address
void RegFlow::Dump(const char* path) const {
    FILE* out = std::fopen(path, "w");
    if (!out) return;
    for (const Func& f : funcs_) {
        std::fprintf(out, "F %08X %05X %05X %05X %d %d %d\n", f.va, f.r.uses, f.r.mods, f.r.exits, f.r.pops, int(f.odd), int(f.external));
        if (f.ins.empty()) continue;
        std::vector<int> at(f.ins.size(), kNone);
        std::vector<int> work{f.entry};
        at[f.entry] = 0;
        while (!work.empty()) {
            int i = work.back();
            work.pop_back();
            const Ins& in = f.ins[i];
            for (int s : in.succ) {
                int to = Added(in) != kNone ? at[i] + Added(in) : at[i];
                if (!f.odd && f.esp[s] != kNone) to = f.esp[s];
                if (in.flow == Flow::CallIndirect) std::fprintf(out, "P %08X %d\n", f.ins[s].va, to - at[i]);
                if (at[s] != kNone) continue;
                at[s] = to;
                work.push_back(s);
            }
        }
    }
    std::fclose(out);
}

void RegFlow::Run() {
    auto build = [&] {
        funcs_.clear();
        index_.clear();
        for (uint32_t va : an_.functions) {
            index_[va] = int(funcs_.size());
            funcs_.emplace_back();
            funcs_.back().va = va;
        }
        for (Func& f : funcs_) Decode(f);
        Shape();
    };
    // _chkstk: takes eax bytes off the stack, the only code that exchanges esp with eax
    for (uint32_t va : an_.functions) {
        ZydisDecodedInstruction in;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        std::vector<uint32_t> body = an_.Body(va);
        if (body.size() > 40) continue;
        for (uint32_t a : body)
            if (an_.Decode(a, in, ops) && in.mnemonic == ZYDIS_MNEMONIC_XCHG && IsReg32(ops[0]) && IsReg32(ops[1]) &&
                (RegBit(ops[0].reg.value) | RegBit(ops[1].reg.value)) == (kEax | kEsp))
                probes_.insert(va);
    }
    std::fprintf(stderr, "registers: %zu stack probes\n", probes_.size());
    build();
    // a round takes one piece of a chain of false starts, so until none is left; the stack depths Absorb looked at know
    // nothing of the returns, so they are made anew after the last round too
    for (bool more = true; more;) {
        more = Absorb();
        build();
    }
    MarkExternal();
    for (size_t i = 0; i < funcs_.size(); i++)
        for (const Ins& in : funcs_[i].ins) {
            if (in.callee >= 0) funcs_[in.callee].callers.insert(int(i));
            for (int t : in.tails) funcs_[t].callers.insert(int(i));
        }
    for (auto& [va, regs] : an_.cfg.host_reads)
        if (auto it = index_.find(va); it != index_.end()) funcs_[it->second].r.uses |= regs;
    std::deque<int> q;
    std::vector<uint8_t> queued(funcs_.size(), 1);
    for (size_t i = 0; i < funcs_.size(); i++) q.push_back(int(i));
    size_t runs = 0;
    while (!q.empty()) {
        int i = q.front();
        q.pop_front();
        queued[i] = 0;
        runs++;
        std::vector<int> again;
        bool changed = Analyze(i, again);
        if (changed) again.insert(again.end(), funcs_[i].callers.begin(), funcs_[i].callers.end());
        for (int g : again)
            if (!queued[g]) {
                queued[g] = 1;
                q.push_back(g);
            }
    }
    size_t odd = 0, kept = 0, dropped = 0, pushes = 0, uses[17] = {}, exits[17] = {};
    for (Func& f : funcs_) {
        odd += f.odd;
        kept += !(f.r.mods & kKept);
        dropped += f.r.dropped.size();
        for (const Ins& in : f.ins) pushes += in.push >= 0;
        for (int b = 0; b < 17; b++) uses[b] += f.r.uses >> b & 1, exits[b] += f.r.exits >> b & 1;
    }
    std::fprintf(stderr, "registers: %zu functions, %zu analyses, %zu odd, %zu keep the caller's, %zu saves dropped of %zu pushes\n",
                 funcs_.size(), runs, odd, kept, dropped, pushes);
    static const char* const kNames[17] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "fl"};
    for (int b = 0; b < 17; b++) std::fprintf(stderr, "  %s in %zu out %zu", kNames[b], uses[b], exits[b]);
    std::fprintf(stderr, "\n");
    if (const char* path = std::getenv("REGFLOW_DUMP")) Dump(path);
    if (const char* dbg = std::getenv("REGFLOW_DEBUG")) {  // where a register read from the caller starts
        Regs want = Regs(std::strtoul(dbg, nullptr, 0));
        for (Func& f : funcs_) {
            Regs from = 0;
            for (const Ins& in : f.ins) {
                if (in.callee >= 0) from |= funcs_[in.callee].r.uses;
                for (int t : in.tails) from |= funcs_[t].r.uses;
            }
            Regs own = f.r.uses & ~from & want;
            if (own) std::fprintf(stderr, "own %08X uses %05X callers %zu odd %d ext %d insns %zu\n", f.va, own, f.callers.size(), f.odd, f.external, f.ins.size());
        }
        for (Func& f : funcs_) {
            Regs from = 0;
            for (const Ins& in : f.ins) {
                if (in.callee >= 0) from |= funcs_[in.callee].r.mods;
                for (int t : in.tails) from |= funcs_[t].r.mods;
            }
            if (Regs own = f.r.mods & ~from & kKept)
                std::fprintf(stderr, "lost %08X %02X callers %zu odd %d ext %d insns %zu\n", f.va, own, f.callers.size(), f.odd, f.external, f.ins.size());
        }
        for (Func& f : funcs_)
            if (f.odd) std::fprintf(stderr, "odd %08X %s insns %zu callers %zu frag %d at %08X\n", f.va, f.why, f.ins.size(), f.callers.size(), int(an_.fragments.count(f.va)), f.why_at);
    }
}
