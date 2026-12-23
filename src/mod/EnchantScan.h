#pragma once

// Version-independent discovery of the enchanting table's "update options" function.
//
// Idea: that function is the one that builds a PlayerEnchantOptionsPacket (so it loads the
// packet's vtable address with ADRP+ADD) and that reads the player's enchantment seed:
//
//     ldr  x0, [x19, #<modelPlayerOffset>]     ; model->mPlayer
//     bl   <getter>                            ; getter = { ldr w0, [x0, #<seedOffset>]; ret }
//     mov  w1, w0                              ; seed -> Random(seed)
//
// Instead of a fixed byte signature we search the code for that structure, so it keeps working
// when the game is rebuilt (addresses, register choices and frame sizes may change, the shape
// stays the same). Pure C++, no game dependencies, so it can be unit-tested on a host.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace enchantscan {

struct Range {
    uintptr_t begin = 0;
    uintptr_t end = 0; // exclusive
};

struct Result {
    uintptr_t function = 0;          // start of the "update options" function
    uint32_t modelPlayerOffset = 0;  // offset of Player* inside the model
    uint32_t seedOffset = 0;         // offset of the int enchantment seed inside Player
    uintptr_t vtableAddress = 0;     // PlayerEnchantOptionsPacket vtable (address point)
    uint32_t packetSites = 0;        // how many code sites reference that vtable
};

inline uint32_t rd32(uintptr_t a) { return *reinterpret_cast<const uint32_t *>(a); }
inline uint64_t rd64(uintptr_t a) { return *reinterpret_cast<const uint64_t *>(a); }

inline bool inAny(const std::vector<Range> &rs, uintptr_t a, size_t n) {
    for (const auto &r : rs)
        if (a >= r.begin && a + n <= r.end) return true;
    return false;
}

// Finds the address of slot 0 of a vtable given the first two slot values.
inline uintptr_t findVtableSlot0(const std::vector<Range> &data, uint64_t slot0, uint64_t slot1) {
    for (const auto &r : data) {
        for (uintptr_t p = (r.begin + 7) & ~uintptr_t(7); p + 16 <= r.end; p += 8) {
            if (rd64(p) == slot0 && rd64(p + 8) == slot1) return p;
        }
    }
    return 0;
}

// Collects every code address that materialises `target` with ADRP + ADD.
inline std::vector<uintptr_t> findAdrpAddRefs(const std::vector<Range> &text, uintptr_t target) {
    std::vector<uintptr_t> out;
    for (const auto &r : text) {
        uintptr_t begin = (r.begin + 3) & ~uintptr_t(3);
        for (uintptr_t pc = begin; pc + 8 <= r.end; pc += 4) {
            const uint32_t w = rd32(pc);
            if ((w & 0x9F000000u) != 0x90000000u) continue; // ADRP
            const uint32_t n = rd32(pc + 4);
            if ((n & 0xFFC00000u) != 0x91000000u) continue; // ADD (immediate, 64-bit, no shift)
            if (((n >> 5) & 31u) != (w & 31u)) continue;     // same register
            int64_t imm = static_cast<int64_t>(((w >> 5) & 0x7FFFFu) << 2 | ((w >> 29) & 3u));
            if (imm & (1 << 20)) imm -= (1 << 21);
            const uintptr_t page = (pc & ~uintptr_t(0xFFF)) + static_cast<uintptr_t>(imm << 12);
            if (page + ((n >> 10) & 0xFFFu) == target) out.push_back(pc);
        }
    }
    return out;
}

inline bool isPrologue(uint32_t w) {
    if ((w & 0xFF8003FFu) == 0xD10003FFu) return true;                        // sub sp, sp, #imm
    if ((w & 0xFFC07FFFu) == 0xA9807BFDu) return true;                        // stp x29, x30, [sp, #-n]!
    // str dN, [sp, #-n]!   (STR D pre-index, Rn = sp)
    if ((w & 0xFFE00C00u) == 0xFC000C00u && ((w >> 5) & 31u) == 31u) return true;
    // stp dA, dB, [sp, #-n]!  (STP D pre-index)
    if ((w & 0xFFC00000u) == 0x6D800000u && ((w >> 5) & 31u) == 31u) return true;
    // stp xA, xB, [sp, #-n]!  (STP X pre-index)
    if ((w & 0xFFC00000u) == 0xA9800000u && ((w >> 5) & 31u) == 31u) return true;
    return false;
}

// Frame setup instructions: if one of these appears shortly BEFORE a candidate "prologue" instruction,
// the candidate is in the middle of a prologue / body, not at the start of a function.
inline bool isFrameSetup(uint32_t w) {
    if ((w & 0x7FFFu) == 0x7BFDu && (w & 0xFE000000u) == 0xA8000000u) return true; // stp x29, x30, [sp...]
    if (w == 0x910003FDu) return true;                                              // mov x29, sp
    if ((w & 0xFFC003FFu) == 0x910003FDu) return true;                              // add x29, sp, #imm
    return false;
}

// Instructions the inline hook may have trouble relocating (PC-relative).
inline bool isPcRelative(uint32_t w) {
    if ((w & 0x7C000000u) == 0x14000000u) return true;  // b / bl
    if ((w & 0x1F000000u) == 0x10000000u) return true;  // adr / adrp
    if ((w & 0x3B000000u) == 0x18000000u) return true;  // ldr literal
    if ((w & 0x7E000000u) == 0x34000000u) return true;  // cbz / cbnz
    if ((w & 0x7E000000u) == 0x36000000u) return true;  // tbz / tbnz
    if ((w & 0xFF000010u) == 0x54000000u) return true;  // b.cond
    return false;
}

// Walks backwards from `pc` to the real start of the enclosing function: the nearest
// prologue-looking instruction that is not itself preceded by frame setup. (Some functions
// build their frame in two steps, e.g. "stp x29,x30,[sp,#-0x60]!; ...; mov x29,sp; sub sp,sp,#0xb50":
// the "sub sp" is NOT the start.)
inline uintptr_t functionStart(const std::vector<Range> &text, uintptr_t pc, size_t maxBytes = 0x8000) {
    for (size_t back = 0; back <= maxBytes; back += 4) {
        const uintptr_t a = pc - back;
        if (!inAny(text, a - 64, 68)) return 0;
        if (!isPrologue(rd32(a))) continue;
        bool framed = false;
        for (int k = 1; k <= 12 && !framed; ++k) framed = isFrameSetup(rd32(a - 4 * k));
        if (framed) continue;
        return a;
    }
    return 0;
}

// The inline hook copies the first instructions of the target; refuse starts that begin with
// PC-relative code (it must be relocated correctly, and we cannot verify that here).
inline bool hookableStart(const std::vector<Range> &text, uintptr_t fn) {
    if (!inAny(text, fn, 16)) return false;
    for (int i = 0; i < 4; ++i)
        if (isPcRelative(rd32(fn + 4 * i))) return false;
    return true;
}

// Does `fn` look like "int getter(Player*) { return *(int*)(p + off); }"? Returns the offset or 0.
inline uint32_t seedGetterOffset(const std::vector<Range> &text, uintptr_t fn) {
    if (!inAny(text, fn, 8)) return 0;
    const uint32_t a = rd32(fn);
    const uint32_t b = rd32(fn + 4);
    if ((a & 0xFFC003FFu) != 0xB9400000u) return 0; // ldr w0, [x0, #imm]
    if (b != 0xD65F03C0u) return 0;                  // ret
    return ((a >> 10) & 0xFFFu) * 4u;
}

inline bool analyse(const std::vector<Range> &text, uintptr_t start, uintptr_t end, Result &out) {
    for (uintptr_t pc = start + 4; pc + 4 <= end + 0x400 && inAny(text, pc, 8); pc += 4) {
        const uint32_t w = rd32(pc);
        if ((w & 0xFC000000u) != 0x94000000u) continue; // BL
        if (rd32(pc + 4) != 0x2A0003E1u) continue;       // mov w1, w0
        const uint32_t prev = rd32(pc - 4);
        if ((prev & 0xFFC0001Fu) != 0xF9400000u) continue; // ldr x0, [xN, #off]
        int64_t imm = static_cast<int64_t>(w & 0x3FFFFFFu);
        if (imm & (1 << 25)) imm -= (1 << 26);
        const uintptr_t target = pc + static_cast<uintptr_t>(imm * 4);
        const uint32_t seedOff = seedGetterOffset(text, target);
        if (seedOff == 0) continue;
        out.modelPlayerOffset = ((prev >> 10) & 0xFFFu) * 8u;
        out.seedOffset = seedOff;
        return true;
    }
    return false;
}

inline bool find(const std::vector<Range> &text, const std::vector<Range> &data, uint64_t packetSlot0,
                 uint64_t packetSlot1, Result &out) {
    out = Result{};
    const uintptr_t vt = findVtableSlot0(data, packetSlot0, packetSlot1);
    if (!vt) return false;
    out.vtableAddress = vt;
    const auto refs = findAdrpAddRefs(text, vt);
    out.packetSites = static_cast<uint32_t>(refs.size());
    for (uintptr_t ref : refs) {
        const uintptr_t fn = functionStart(text, ref);
        if (!fn) continue;
        Result r = out;
        if (!hookableStart(text, fn)) continue;
        if (ref - fn > 0x8000) continue;
        if (analyse(text, fn, ref, r) && r.modelPlayerOffset >= 8 && r.modelPlayerOffset <= 0x400 &&
            r.seedOffset >= 0x100 && r.seedOffset <= 0x8000) {
            r.function = fn;
            out = r;
            return true;
        }
    }
    return false;
}

} // namespace enchantscan
