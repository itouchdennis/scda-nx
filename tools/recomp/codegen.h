#pragma once
#include <filesystem>
#include <map>
#include <set>
#include <string>

#include "analysis.h"
#include "regflow.h"

class CodeGen {
public:
    CodeGen(const Analysis& an, const RegFlow& flow, std::filesystem::path out) : an_(an), flow_(flow), out_(std::move(out)) {}
    bool Run();

private:
    struct Op {
        const ZydisDecodedOperand* o = nullptr;
        std::string ea;  // name of the address temp when memory
    };

    std::string EmitFunction(uint32_t entry);
    void EmitBody(uint32_t entry, const std::vector<uint32_t>& body, const std::set<uint32_t>& targets);
    void EmitInsn(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops, uint32_t next_body);

    // operand helpers
    std::string RegRead(ZydisRegister r) const;
    std::string RegWrite(ZydisRegister r, const std::string& v) const;
    std::string AddrExpr(const ZydisDecodedOperand& o, bool with_segment = true) const;
    std::string Read(const ZydisDecodedOperand& o, const std::string& ea) const;
    std::string Write(const ZydisDecodedOperand& o, const std::string& ea, const std::string& v) const;
    std::string Mem(unsigned bits, const std::string& ea) const;
    std::string CType(unsigned bits, bool is_signed = false) const;

    // x87 stack in locals
    std::string St(int i) const;     // st(i)'s local
    std::string X87To(int want);     // statements leaving want values in locals, the rest in ctx
    void X87Set(int want);
    void X87Need(int n);             // st(0)..st(n-1) in locals
    void X87Room();                  // for one more
    void X87Flush() { X87Set(0); }
    int X87At(uint32_t label) const {
        auto it = x87_in_.find(label);
        return it == x87_in_.end() ? 0 : it->second;
    }
    void X87Join(uint32_t label) {  // a way to label from here; the entry is one from outside, with none
        if (label != entry_ && x87_ > X87At(label)) {
            x87_in_[label] = x87_;
            x87_grew_ = true;
        }
    }

    std::string Cond(ZydisMnemonic m);
    std::string Target(uint32_t t);  // goto or tail call
    std::string Hex(uint32_t v) const;
    std::string FuncName(uint32_t va) const;
    void Line(const std::string& s) { body_ += s; body_ += '\n'; }
    void Unimpl(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops);
    std::string Text(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops) const;

    // instruction groups
    bool EmitInteger(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops);
    bool EmitString(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops);
    bool EmitX87(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops);
    bool EmitSse(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops);
    bool EmitMmx(uint32_t va, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops);

    // a jump out through a pointer: whatever it is finds every register
    static constexpr Regs kIndirectTail = kEax | kEcx | kEdx | kEbx | kEsp | kEbp | kEsi | kEdi;
    std::string ToCtx(Regs regs) const;    // statements storing the locals
    std::string FromCtx(Regs regs) const;  // and loading them

    const Analysis& an_;
    const RegFlow& flow_;
    const FuncRegs* regs_ = nullptr;       // of the function being emitted
    std::filesystem::path out_;
    std::string body_;
    uint32_t entry_ = 0;
    std::set<uint32_t> body_set_;
    std::set<uint32_t> labels_;
    // cmp/test peephole
    struct Pending {
        bool valid = false;
        bool is_test = false;
        unsigned bits = 32;
    } pending_;
    int x87_ = 0;                    // values in locals at the instruction being emitted
    bool x87_used_ = false;
    std::map<uint32_t, int> x87_in_;  // the same at each label: the most any way there brings
    bool x87_grew_ = false;
    std::map<std::string, size_t> unimpl_;
    size_t insn_count_ = 0;
};
