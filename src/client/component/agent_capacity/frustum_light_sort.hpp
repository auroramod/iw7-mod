#pragma once
#include <asmjit/x86/x86assembler.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <xmmintrin.h>

namespace frustum_light_sort {
constexpr unsigned capacity = 256, stock_search = ~0u;
constexpr unsigned linear_limit = 24;
struct point { float x, y, z; };

// The two loops in the view builder share a count, list, immutable light frame and eye.
// Direct-mapped entries can collide. A collision rereads the current frame.
struct view {
    const unsigned* ids{};
    const unsigned* count_address{};
    const std::uint8_t* frame{};
    point eye{};
    struct entry { unsigned generation, id; float key; };
    std::array<entry, 256> entries{};
    unsigned generation{};
    void begin(const unsigned* list, const unsigned* count, const std::uint8_t* data, const point& origin) noexcept {
        ids = list;
        count_address = count;
        frame = data;
        eye = origin;
        if (++generation == 0) { entries = {}; generation = 1; }
    }
    float distance(unsigned id) noexcept {
        auto& e = entries[id % entries.size()];
        if (e.generation == generation && e.id == id) return e.key;
        point p;
        std::memcpy(&p, frame + 0x52AC34 + static_cast<std::size_t>(id) * 0x88, sizeof(p));
        const auto x = _mm_sub_ss(_mm_set_ss(eye.x), _mm_set_ss(p.x));
        const auto y = _mm_sub_ss(_mm_set_ss(eye.y), _mm_set_ss(p.y));
        const auto z = _mm_sub_ss(_mm_set_ss(eye.z), _mm_set_ss(p.z));
        // The stock addss order is (y*y + x*x) + z*z.
        const auto xy = _mm_add_ss(_mm_mul_ss(y, y), _mm_mul_ss(x, x));
        e = {generation, id, _mm_cvtss_f32(_mm_add_ss(xy, _mm_mul_ss(z, z)))};
        return e.key;
    }
};

inline unsigned insertion_rank(const unsigned* list, const unsigned* count, const std::uint8_t* frame,
                               float key, const point* eye) noexcept {
    static thread_local view current;
    const unsigned used = *count;
    if (used == linear_limit + 1) {
        current.begin(list, count, frame, *eye);
        // The small-list path was entirely stock. Any unordered key it admitted
        // requires a stock scan even after this list grows beyond the crossover.
        for (unsigned i = 0; i < used; ++i) {
            if (std::isnan(current.distance(list[i]))) { current.ids = nullptr; break; }
        }
        if (std::isnan(key)) current.ids = nullptr;
        return stock_search;
    }
    if (std::isnan(key)) current.ids = nullptr;
    if (used > capacity || current.ids != list || current.count_address != count || current.frame != frame) return stock_search;
    if (key >= current.distance(list[used - 1])) return used;
    unsigned lo = 1, hi = used - 1; // the first comparison was already made, and the last key is greater
    while (lo < hi) {
        const unsigned mid = lo + (hi - lo) / 2;
        if (key < current.distance(list[mid])) hi = mid;
        else lo = mid + 1;  // retain input order for ties
    }
    return lo;
}

// The stock loop is cheaper for small lists and a new nearest light. Keep both
// on the inline path. Every growing list crosses linear_limit + 1 before using cached keys.
inline void emit_search(asmjit::x86::Assembler& a, asmjit::Label ranked, asmjit::Label stock_loop) {
    using namespace asmjit::x86;
    const auto slow = a.newLabel(), fallback = a.newLabel();
    a.test(edx, edx);
    a.jz(ranked);
    a.cmp(edx, linear_limit);
    a.jbe(stock_loop);
    a.cmp(edx, linear_limit + 1);
    a.je(slow);
    a.ucomiss(xmm3, xmm3);
    a.jp(slow);
    a.mov(ecx, dword_ptr(r14));
    a.imul(rax, rcx, 0x88);
    a.movaps(xmm1, xmm4);
    a.movaps(xmm2, xmm5);
    a.movaps(xmm0, xmm6);
    a.subss(xmm2, dword_ptr(rax, rdi, 0, 0x52AC38));
    a.subss(xmm1, dword_ptr(rax, rdi, 0, 0x52AC34));
    a.subss(xmm0, dword_ptr(rax, rdi, 0, 0x52AC3C));
    a.mulss(xmm2, xmm2);
    a.mulss(xmm1, xmm1);
    a.mulss(xmm0, xmm0);
    a.addss(xmm2, xmm1);
    a.addss(xmm2, xmm0);
    a.comiss(xmm3, xmm2);
    a.jb(ranked);
    a.bind(slow);
    a.sub(rsp, 0x50); // stock rsp is aligned. Space for the fifth argument and scalar spills
    a.movss(dword_ptr(rsp, 0x30), xmm4);
    a.movss(dword_ptr(rsp, 0x34), xmm5);
    a.movss(dword_ptr(rsp, 0x38), xmm6);
    a.movss(dword_ptr(rsp, 0x3c), xmm3);
    a.lea(rax, ptr(rsp, 0x30));
    a.mov(ptr(rsp, 0x20), rax);
    a.mov(rcx, r14);
    a.mov(rdx, r15);
    a.mov(r8, rdi);
    a.mov(rax, reinterpret_cast<std::uintptr_t>(&insertion_rank));
    a.call(rax);
    a.mov(edx, dword_ptr(r15));
    a.cmp(eax, stock_search);
    a.je(fallback);
    a.add(rsp, 0x50);
    a.mov(ebx, eax);
    a.jmp(ranked);
    a.bind(fallback);
    a.movss(xmm3, dword_ptr(rsp, 0x3c));
    a.movss(xmm4, dword_ptr(rsp, 0x30));
    a.movss(xmm5, dword_ptr(rsp, 0x34));
    a.add(rsp, 0x50);
    a.jmp(stock_loop);
}

inline std::vector<std::uint8_t> search_code() {
    using namespace asmjit::x86;
    asmjit::CodeHolder code;
    if (code.init(asmjit::Environment::host())) throw std::runtime_error("frustum lights: assembler init failed");
    Assembler a(&code);
    const auto ranked = a.newLabel(), stock_loop = a.newLabel();
    emit_search(a, ranked, stock_loop);
    a.bind(ranked);
    a.mov(rax, 0x1400C28CEull);
    a.jmp(rax);
    a.bind(stock_loop); // cave() appends the jump back to 0x1400C2880
    if (a.finalize() || code.hasUnresolvedLinks()) throw std::runtime_error("frustum lights: unfinished search");
    const auto& buf = code.textSection()->buffer();
    return {buf.data(), buf.data() + buf.size()};
}
}
