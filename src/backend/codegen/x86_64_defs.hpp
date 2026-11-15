#pragma once
#include <bit>
#include <cstdint>
#include <string>

/*
    definitions for x86_64
    based on https://ref.x86asm.net/coder64.html
*/

namespace occult::x86_64 {
    enum rex_bits : std::uint8_t { none = 0, b = 1 << 0, x = 1 << 1, r = 1 << 2, w = 1 << 3 };

    /*
        to clarify:

        w is the 64-bit operand size (extended register size for 64 bit) rAX to rSP
        r is extending the reg field in the ModR/M byte (+8 to register number i.e
       r8-15) e.g add r9, rax (rax is base) x is extending the index field in the
       SIB byte (+8 to index register) b is extending the rm or base field in ModR/M
       or SIB byte (+8 to the base register)
    */
    // the enumerator cannot be called rex as well: an unscoped enum puts both
    // names in this namespace, and MSVC then reads rex::rex as a constructor
    enum rex : std::uint8_t {
        rex_base = 0x40,                    // access to extended registers in 64-bit mode
        rex_b = rex_base | b,               // access to extended base register
        rex_x = rex_base | x,               // access to extended SIB index
        rex_xb = rex_base | x | b,          // access to extended SIB index and extended base register
        rex_r = rex_base | r,               // access to extended modrm reg
        rex_rb = rex_base | r | b,          // access to extended modrm reg and extended base register
        rex_rx = rex_base | r | x,          // access to extended modrm reg and extended SIB index
        rex_rxb = rex_base | r | x | b,     // access to extended modrm reg, extended SIB index
                                       // and extended base register
        rex_w = rex_base | w,               // 64-bit operand size
        rex_wb = rex_base | w | b,          // 64-bit operand size and extended base register
        rex_wx = rex_base | w | x,          // 64-bit operand size and extended SIB index
        rex_wxb = rex_base | w | x | b,     // 64-bit operand size, extended SIB index and extended base register
        rex_wr = rex_base | w | r,          // 64-bit operand size and extended modrm reg
        rex_wrb = rex_base | w | r | b,     // 64-bit operand size, extended modrm reg and extended base register
        rex_wrx = rex_base | w | r | x,     // 64-bit operand size, extended modrm reg and extended SIB index
        rex_wrxb = rex_base | w | r | x | b // 64-bit operand size, extended modrm reg, extended
                                       // SIB index and extended base register
    };

    enum other_prefix : std::uint8_t {
        fs_segment_override = 0x64,
        gs_segment_override = 0x65,
        operand_size_override = 0x66, // 16-bit operand size (also includes precision override)
        address_size_override = 0x67,
    };

    constexpr std::uint8_t k2ByteOpcodePrefix = 0x0F;
    constexpr std::uint8_t kREP_Prefix = 0xF3;
    constexpr std::uint8_t kREPNE_Prefix = 0xF2;

    // rm field encodes the low 3 bits of the register/memory operand
    enum grp : std::uint8_t {
        rax,
        rcx,
        rdx,
        rbx,
        rsp,
        rbp,
        rsi,
        rdi,
        eax,
        ecx,
        edx,
        ebx,
        esp,
        ebp,
        esi,
        edi,
        ax,
        cx,
        dx,
        bx,
        sp,
        bp,
        si,
        di,
        al,
        cl,
        dl,
        bl,
        spl,
        bpl,
        sil,
        dil,
        r8,
        r9,
        r10,
        r11,
        r12,
        r13,
        r14,
        r15,
        r8d,
        r9d,
        r10d,
        r11d,
        r12d,
        r13d,
        r14d,
        r15d,
        r8w,
        r9w,
        r10w,
        r11w,
        r12w,
        r13w,
        r14w,
        r15w,
        r8b,
        r9b,
        r10b,
        r11b,
        r12b,
        r13b,
        r14b,
        r15b,
        rip // ip
    };

    // simd registers (already rebased)
    enum simd128 : std::uint8_t { xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7, xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15 };

    // The same register at another width. grp is laid out in bands of eight:
    // the 64-, 32-, 16- and 8-bit names of rax-rdi, then the same for r8-r15.
    static grp narrowed(const grp& reg, const int band, const char* error) {
        if ((reg >= rax && reg <= rdi) || (reg >= r8 && reg <= r15)) {
            return static_cast<grp>(static_cast<std::uint8_t>(reg) + band * 8);
        }
        throw std::runtime_error(error);
    }
    [[maybe_unused]] static grp as_32(const grp& reg) { return narrowed(reg, 1, "Can only be a 64-bit register when going to 32 bit."); }
    [[maybe_unused]] static grp as_16(const grp& reg) { return narrowed(reg, 2, "Can only convert 64-bit register to 16-bit."); }
    [[maybe_unused]] static grp as_8(const grp& reg) { return narrowed(reg, 3, "Can only convert 64-bit register to 8-bit."); }

    [[maybe_unused]] static std::uint32_t float_to_bits(float f) { return std::bit_cast<std::uint32_t>(f); }

    [[maybe_unused]] static std::uint64_t double_to_bits(double d) { return std::bit_cast<std::uint64_t>(d); }

    // Opcodes the code generator names directly; all others are numbers in x86_64_writer.hpp
    enum opcode : std::uint8_t {
        PUSH_r64_or_16 = 0x50,
        POP_r64_or_16 = 0x58,
        PUSH_imm16_or_32 = 0x68,
        PUSH_imm8 = 0x6A,
        NOP = 0x90,
        CWD = 0x99,
        RETN = 0xC3,
        RETF = 0xCB,
        CALL_rel32 = 0xE8,
        JMP_rel32 = 0xE9,
        JMP_rel8 = 0xEB,
    };

    // these follow the two-byte prefix (0x0F)
    enum opcode_2b : std::uint8_t {
        SYSCALL = 0x05,
        JB_rel32 = 0x82,
        JNB_rel32 = 0x83,
        JZ_rel32 = 0x84,
        JNZ_rel32 = 0x85,
        JBE_rel32 = 0x86,
        JNBE_rel32 = 0x87,
        JL_rel32 = 0x8C,
        JNL_rel32 = 0x8D,
        JLE_rel32 = 0x8E,
        JNLE_rel32 = 0x8F,
    };
} // namespace occult::x86_64
