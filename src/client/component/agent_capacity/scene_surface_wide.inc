// Included after the capacity component's transaction and cave definitions.
namespace wide_scene {
using namespace asmjit::x86;
using namespace scene_surface_wide;
constexpr auto frames = scene_motion_blur::frames;
constexpr unsigned stride = static_cast<unsigned>(scene_motion_blur::frame_stride);
std::array<std::uint32_t, 0x10000> offsets{};
std::vector<std::uint16_t> handles;
std::uintptr_t arena{};
scene_surface_wide::layout tables{};
std::atomic_uint bad_groups{};

template<group_type kind>
unsigned allocate(std::uintptr_t frame, unsigned bytes, const std::uint8_t* scratch, unsigned count) noexcept {
    const unsigned refused = limit + 1 - bytes;
    if (frame != frames && frame != frames + stride) return refused;
    unsigned offset{};
    auto& cursor = *reinterpret_cast<std::uint32_t*>(frame + 0x18a0);
    if (tables.reserve(frame == frames ? 0u : 1u, cursor, kind, scratch, bytes, count, offset)) return offset;
    if (std::atomic_ref<std::uint32_t>(cursor).load(std::memory_order_relaxed) < limit / 2 && bad_groups.fetch_add(1) < 3)
        console::error("[wide surfaces] early refusal: writer %u, %u bytes, %u records\n", static_cast<unsigned>(kind), bytes, count);
    return refused;
}

template<class Fn> std::vector<std::uint8_t> assemble(Fn emit) {
    asmjit::CodeHolder code;
    if (code.init(asmjit::Environment::host())) throw std::runtime_error("wide surfaces: assembler init");
    Assembler a(&code);
    emit(a);
    if (a.finalize() || code.hasUnresolvedLinks()) throw std::runtime_error("wide surfaces: unfinished code");
    const auto& buf = code.textSection()->buffer();
    return {buf.data(), buf.data() + buf.size()};
}

void decode(Assembler& a, Gp out, Gp id) {
    a.push(r11);
    a.mov(r11, reinterpret_cast<std::uintptr_t>(offsets.data()));
    a.mov(out.r32(), dword_ptr(r11, id.r64(), 2));
    a.pop(r11);
}

void encode(Assembler& a, Gp out, Gp record) {
    a.push(r11);
    a.mov(r11, arena);
    if (out.id() != record.id()) a.mov(out.r64(), record.r64());
    a.sub(out.r64(), r11);
    a.shr(out.r64(), 2);
    a.mov(r11, reinterpret_cast<std::uintptr_t>(handles.data()));
    a.movzx(out.r32(), word_ptr(r11, out.r64(), 1));
    a.pop(r11);
}

std::vector<std::uint8_t> writer_code(group_type kind) {
    return assemble([&](Assembler& a) {
        // A new call inside a stock block must preserve all volatile registers
        // except the xadd result. The world writer still holds its placement in R8.
        const std::array<Gp, 7> gps{rax, rcx, rdx, r8, r9, r10, r11};
        const std::array<Xmm, 6> simd{xmm0, xmm1, xmm2, xmm3, xmm4, xmm5};
        a.sub(rsp, 0xC0);
        for (unsigned i = 0; i < gps.size(); ++i) a.mov(ptr(rsp, 0x20+i*8), gps[i]);
        for (unsigned i = 0; i < simd.size(); ++i) a.movaps(ptr(rsp, 0x60+i*16), simd[i]);
        a.mov(rcx, rax);
        auto submit = &allocate<group_type::world>;
        if (kind == group_type::world) {
            a.mov(edx, r10d);
            a.xor_(r8d, r8d);
            a.movzx(r9d, word_ptr(rsi, 0x38));
        } else {
            const bool dobj = kind == group_type::dobj;
            a.mov(edx, edi);
            a.lea(r8, ptr(rbp, dobj ? 0x2120 : 0x1920));
            a.mov(r9d, dobj ? esi : ebx);
            submit = dobj ? &allocate<group_type::dobj> : &allocate<group_type::xmodel>;
        }
        a.mov(rax, reinterpret_cast<std::uintptr_t>(submit));
        a.call(rax);
        a.mov(dword_ptr(rsp, kind == group_type::world ? 0x30 : 0x28), eax);
        for (unsigned i = 0; i < simd.size(); ++i) a.movaps(simd[i], ptr(rsp, 0x60+i*16));
        for (unsigned i = 0; i < gps.size(); ++i) a.mov(gps[i], ptr(rsp, 0x20+i*8));
        a.add(rsp, 0xC0);
        if (kind != group_type::world) {
            const auto done = a.newLabel();
            a.lea(eax, ptr(rcx, rdi));
            a.cmp(eax, limit);
            a.ja(done);
            scene_surface::submit_blur(a, kind == group_type::dobj ? scene_surface::model_writer::dobj :
                                      scene_surface::model_writer::xmodel, 0x140DDCCD0ull);
            a.bind(done);
        }
    });
}

struct reader { std::uintptr_t at; unsigned first; Gp reg; std::vector<std::uint8_t> bytes; cave_fixup rip; };

void install(std::vector<cave_spec>& sites) {
    if (!scene_motion_blur::before_first_frame(*reinterpret_cast<const unsigned*>(scene_motion_blur::frame_count),
        *reinterpret_cast<const std::uintptr_t*>(scene_motion_blur::current_frame)))
        throw std::runtime_error("wide surfaces: first frame already published");
    arena = reserve(stride + limit + tail).data;
    handles.resize((stride + limit + tail) / 4);
    const auto disp = static_cast<unsigned>(arena - frames);
    tables = {offsets.data(), handles.data(), disp, stride};
    sites[0].cave_bytes = writer_code(group_type::dobj);
    sites[1].cave_bytes = writer_code(group_type::world);
    sites[2].cave_bytes = writer_code(group_type::xmodel);
    // Three raw pointers use the same displacement on both alternating frames.
    for (auto at : {0x140DDE6EDull, 0x140DE2401ull, 0x140E152B5ull}) add(at, stock_base, disp);
    for (auto at : {0x140DDE6C7ull, 0x140DE23CBull, 0x140E15273ull}) add(at, 0x40000, limit);
    const std::vector<reader> readers{
#include "scene_surface_readers.inc"
    };
    for (const auto& r : readers) {
        auto op = assemble([&](Assembler& a) { decode(a, r.reg, r.reg); });
        auto bytes = r.bytes;
        bytes.insert(bytes.begin() + r.first, op.begin(), op.end());
        std::vector<cave_fixup> fix;
        if (r.rip.target) {
            const auto n = static_cast<unsigned>(op.size());
            fix.push_back({r.rip.offset + n, r.rip.end + n, r.rip.target});
        }
        sites.push_back({r.at, r.bytes, std::move(bytes), std::move(fix), {}});
    }
    auto replace = [&](std::uintptr_t at, std::vector<std::uint8_t> before, auto emit) {
        sites.push_back({at, std::move(before), assemble(emit), {}, {}});
    };
    // The emitters keep a packed ID and a moving byte pointer. Decode only
    // for pointer formation; preserve the ID for the camera and shadow keys.
    replace(0x140E2C4E0, {0x42,0x8D,0x0C,0x95,0,0,0,0}, [&](Assembler& a){decode(a,ecx,r10); a.shl(ecx,2);});
    replace(0x140E2C6C1, {0x8D,0x04,0x85,0,0,0,0}, [&](Assembler& a){decode(a,eax,rax); a.shl(eax,2);});
    replace(0x140E303A2, {0x45,0x8B,0xE8,0x4A,0x8D,0x34,0xBE}, [&](Assembler& a){
        a.mov(r13d,r8d); a.push(r11); a.mov(r11,reinterpret_cast<std::uintptr_t>(offsets.data()));
        a.mov(r11d,dword_ptr(r11,r15,2)); a.lea(rsi,ptr(rsi,r11,2)); a.pop(r11);
    });
    replace(0x140E305B5, {0x4E,0x8D,0x04,0x80,0x0F,0xB6,0x42,0x04}, [&](Assembler& a){
        decode(a,r8d,r8); a.lea(r8,ptr(rax,r8,2)); a.movzx(eax,byte_ptr(rdx,4));
    });
    add1(0x140E2C64A, 6, 1);
    add1(0x140E2C9C2, 6, 1);
    block(0x140E30502, std::array<std::uint8_t,3>{0x4C,0x03,0xF8}, std::array<std::uint8_t,3>{0x49,0xFF,0xC7});
    block(0x140E30AA3, std::array<std::uint8_t,3>{0x48,0x03,0xC8}, std::array<std::uint8_t,3>{0x48,0xFF,0xC1});
    replace(0x140DE2433, {0x2D,0x80,0x55,0x0B,0}, [&](Assembler& a){encode(a,eax,rbx); a.shl(eax,2);});
    replace(0x140E1528C, {0xC1,0xE8,2,0x48,0x8D,0x95,0x20,0x19,0,0}, [&](Assembler& a){
        a.mov(rax,scene_motion_blur::current_frame); a.mov(rax,ptr(rax)); a.lea(rax,ptr(rax,rcx,0,disp));
        encode(a,eax,rax); a.lea(rdx,ptr(rbp,0x1920));
    });
    replace(0x140E2CEF5, {0x48,0x81,0xC2,0x80,0xAA,0,0}, [&](Assembler& a){encode(a,edx,rdi); a.shl(edx,2);});
    replace(0x140E2D4A4, {0x49,0x8B,0xC2,0x48,0x2B,0x05,0xDA,0x5B,0x14,0x08}, [&](Assembler& a){encode(a,eax,r10); a.shl(eax,2);});
    block(0x140E2D4B8, std::array<std::uint8_t,6>{0x48,0x05,0x80,0xAA,0,0}, std::array<std::uint8_t,6>{0x66,0x0F,0x1F,0x44,0,0});
    console::info("[wide surfaces] planned %u bytes per frame, %zu draw readers\n", limit, readers.size());
}
}
