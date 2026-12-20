#pragma once
#include <asmjit/x86/x86assembler.h>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace scene_surface {
inline constexpr std::uint32_t capacity = 0x40000;
enum class model_writer { none, dobj, xmodel };

// Model writers build both streams in scratch storage. Only submit blur after
// the corresponding primary group has a slot. At this point EDI is its size
// and ECX is its committed byte offset. The caller's stack is call-aligned.
inline void submit_blur(asmjit::x86::Assembler& a, model_writer writer, std::uintptr_t submit) {
    using namespace asmjit::x86;
    const auto done = a.newLabel();
    if (writer == model_writer::dobj) a.mov(eax, dword_ptr(rbp, -0x50));
    else a.mov(eax, r15d);
    a.test(eax, eax);
    a.jz(done);
    a.sub(rsp, 0x30);
    a.mov(dword_ptr(rsp, 0x28), ecx);
    a.mov(dword_ptr(rsp, 0x20), eax); // fifth argument, bytes of blur records
    if (writer == model_writer::dobj) {
        a.mov(r9, ptr(rbp, -0x58));
        a.mov(r8d, esi);
        a.lea(rcx, ptr(rbp, 0x2120));
    } else {
        a.lea(r9, ptr(rbp, 0x120));
        a.mov(r8d, ebx);
        a.lea(rcx, ptr(rbp, 0x1920));
    }
    a.lea(rdx, ptr(rcx, rdi));
    a.mov(rax, submit);
    a.call(rax);
    a.mov(ecx, dword_ptr(rsp, 0x28));
    a.add(rsp, 0x30);
    a.bind(done);
}

// At each stock site rax is the frame, result holds the requested bytes and
// size_reg holds a second copy. The caller recomputes end = result + size_reg.
// It overwrites eax and flags before using either. All other live registers survive.
inline std::vector<std::uint8_t> reservation_code(asmjit::x86::Gp result, asmjit::x86::Gp size_reg,
    model_writer writer = model_writer::none, std::uintptr_t submit = 0x140DDCCD0ull) {
    using namespace asmjit::x86;
    asmjit::CodeHolder code;
    if (code.init(asmjit::Environment::host())) throw std::runtime_error("scene surfaces: assembler init failed");
    Assembler a(&code);
    const auto retry = a.newLabel(), refused = a.newLabel(), done = a.newLabel();
    a.push(r11);
    a.lea(r11, ptr(rax, 0x18A0));
    a.mov(eax, dword_ptr(r11));
    a.bind(retry);
    a.mov(result, eax);
    a.add(result, size_reg);
    a.jc(refused);
    a.cmp(result, capacity);
    a.ja(refused);
    a.lock().cmpxchg(dword_ptr(r11), result);
    a.jne(retry);  // eax contains the intervening reservation's new cursor
    a.mov(result, eax);
    a.pop(r11); // restore the caller's stack alignment for the original blur routine
    if (writer != model_writer::none)
        submit_blur(a, writer, submit);
    a.jmp(done);
    a.bind(refused);
    a.mov(result, capacity + 1);
    a.sub(result, size_reg);  // the stock lea + cmp takes its own failure path
    a.pop(r11);
    a.bind(done);
    if (a.finalize() || code.hasUnresolvedLinks()) throw std::runtime_error("scene surfaces: unfinished reservation");
    const auto& buf = code.textSection()->buffer();
    return {buf.data(), buf.data() + buf.size()};
}
}
