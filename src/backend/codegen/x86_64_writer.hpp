#pragma once
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>
#include "writer.hpp"
#include "x86_64_defs.hpp"

// Instruction encodings follow https://ref.x86asm.net/coder64.html

namespace occult::x86_64 {
    enum class mem_mode : std::uint8_t { none, disp, reg, scaled_index, abs };

    struct mem {
        grp reg;
        std::size_t scale;
        grp index;
        std::int32_t disp;
        mem_mode mode = mem_mode::none;
        mem_mode second_mode = mem_mode::none;

        mem() = delete;

        explicit mem(const grp& reg) : reg(reg), scale(0), index(), disp(0) { mode = mem_mode::reg; }

        explicit mem(const grp& reg, const std::int32_t& disp) : reg(reg), scale(0), index(), disp(disp) { mode = mem_mode::disp; }

        explicit mem(const grp& reg, const grp& index) : reg(reg), scale(0), index(index), disp(0) { mode = mem_mode::scaled_index; }

        explicit mem(const grp& reg, const grp& index, const std::size_t& scale) : reg(reg), scale(scale), index(index), disp(0) { mode = mem_mode::scaled_index; }

        explicit mem(const grp& reg, const grp& index, const std::size_t& scale, const std::int32_t& disp) : reg(reg), scale(scale), index(index), disp(disp) {
            mode = mem_mode::scaled_index;
            second_mode = mem_mode::disp;
        }
    };

    // The r/m operand of a ModRM-encoded instruction: a register or a memory
    // operand, by register number.
    struct rm_arg {
        bool is_reg = false;
        int reg = 0;                // register number 0-15, when is_reg
        int base = -1, index = -1;  // memory: register numbers, -1 when absent
        int scale = 1;              // 1, 2, 4 or 8
        std::int64_t disp = 0;
        bool rip = false;           // [rip + disp]
        int disp_size = -1;         // -1 picks the shortest form; 0, 1 or 4 forces that width
        std::uint8_t seg = 0;       // segment-override prefix byte, 0 for none

        static rm_arg r(int n) {
            rm_arg a;
            a.is_reg = true;
            a.reg = n;
            return a;
        }
    };

    // Encodes one x86-64 instruction. Used by the writer's emitters and by
    // the text assembler.
    struct encoder {
        std::vector<std::uint8_t>& out;

        void byte(std::uint8_t v) { out.push_back(v); }
        void imm(std::uint64_t v, int n) {
            for (int i = 0; i < n; ++i) byte(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
        }

        // [seg] [66] [mandatory] [REX] opcode ModRM [SIB] [disp]. regfield is a
        // register number or an opcode-extension digit.
        void modrm(std::uint8_t mandatory, bool p66, bool rexw, std::initializer_list<std::uint8_t> opcode, int regfield, const rm_arg& rm, bool force_rex = false) {
            if (!rm.is_reg && rm.seg) byte(rm.seg);
            if (p66) byte(0x66);
            if (mandatory) byte(mandatory);

            const int rexr = (regfield >> 3) & 1;
            int rexx = 0, rexb = 0;
            if (rm.is_reg) {
                rexb = (rm.reg >> 3) & 1;
            }
            else {
                if (rm.base >= 0) rexb = (rm.base >> 3) & 1;
                if (rm.index >= 0) rexx = (rm.index >> 3) & 1;
            }
            const std::uint8_t rex = static_cast<std::uint8_t>(0x40 | (rexw ? 8 : 0) | (rexr << 2) | (rexx << 1) | rexb);
            if (rex != 0x40 || force_rex) byte(rex);
            for (auto o : opcode) byte(o);

            const int reg3 = regfield & 7;
            if (rm.is_reg) {
                byte(static_cast<std::uint8_t>(0xC0 | (reg3 << 3) | (rm.reg & 7)));
                return;
            }
            if (rm.rip) {
                byte(static_cast<std::uint8_t>((reg3 << 3) | 5));
                imm(static_cast<std::uint64_t>(rm.disp), 4);
                return;
            }
            if (rm.index == 4) throw std::runtime_error("rsp cannot be an index register");
            const int ss = rm.scale == 8 ? 3 : rm.scale == 4 ? 2 : rm.scale == 2 ? 1 : 0;
            const int idx = rm.index >= 0 ? (rm.index & 7) : 4;
            if (rm.base < 0) { // [index*scale + disp32] or [disp32]
                byte(static_cast<std::uint8_t>((reg3 << 3) | 4));
                byte(static_cast<std::uint8_t>((ss << 6) | (idx << 3) | 5));
                imm(static_cast<std::uint64_t>(rm.disp), 4);
                return;
            }
            if (rm.disp < INT32_MIN || rm.disp > INT32_MAX) throw std::runtime_error("displacement does not fit in 32 bits");
            const int base3 = rm.base & 7;
            const bool need_sib = rm.index >= 0 || base3 == 4;
            int mod;
            if (rm.disp_size >= 0) mod = rm.disp_size == 0 ? 0 : rm.disp_size == 1 ? 1 : 2;
            else if (rm.disp == 0 && base3 != 5) mod = 0;
            else if (rm.disp >= -128 && rm.disp <= 127) mod = 1;
            else mod = 2;
            byte(static_cast<std::uint8_t>((mod << 6) | (reg3 << 3) | (need_sib ? 4 : base3)));
            if (need_sib) byte(static_cast<std::uint8_t>((ss << 6) | (idx << 3) | base3));
            if (mod == 1) imm(static_cast<std::uint64_t>(rm.disp), 1);
            else if (mod == 2) imm(static_cast<std::uint64_t>(rm.disp), 4);
        }

        // An opcode that carries the register in its low three bits
        // (push/pop, mov r, imm, bswap, xchg).
        void plus_reg(bool p66, bool rexw, std::initializer_list<std::uint8_t> opcode, int reg, bool force_rex = false) {
            if (p66) byte(0x66);
            const std::uint8_t rex = static_cast<std::uint8_t>(0x40 | (rexw ? 8 : 0) | ((reg >> 3) & 1));
            if (rex != 0x40 || force_rex) byte(rex);
            std::size_t n = 0;
            for (auto o : opcode) byte(++n == opcode.size() ? static_cast<std::uint8_t>(o + (reg & 7)) : o);
        }
    };

    template <typename T>
    concept IsGrp = std::is_enum_v<T> || std::is_base_of_v<grp, T>;

    template <typename T>
    concept IsMem = std::is_base_of_v<mem, T>;

    template <typename T>
    concept IsSignedImm = std::is_integral_v<T> && std::is_signed_v<T>;

    template <typename T>
    concept IsUnsignedImm = std::is_integral_v<T> && std::is_unsigned_v<T>;

    template <typename T>
    concept IsSimd128 = std::is_enum_v<T> || std::is_base_of_v<simd128, T>;

#define REG_TO_REG_ARG const IsGrp auto &dest, const IsGrp auto &base
#define REG_TO_MEM_ARG const IsMem auto &dest, const IsGrp auto &base
#define MEM_TO_REG_ARG const IsGrp auto &dest, const IsMem auto &base
#define IMM_TO_REG_ARG const IsGrp auto &dest, const std::integral auto &imm
#define IMM_TO_MEM_ARG const IsMem auto &dest, const std::integral auto &imm
#define REG_ARG const IsGrp auto& _reg
#define SIGNED_IMM_ARG const IsSignedImm auto& imm
#define UNSIGNED_IMM_ARG const IsUnsignedImm auto& imm
#define REL8_ARG const std::uint8_t& target_address
#define MEM_ARG const IsMem auto& m
#define REL32_ARG const std::uint32_t& target_address
#define REG_TO_SIMD128_ARG const IsSimd128 auto &dest, const IsGrp auto &base
#define SIMD128_TO_SIMD128_ARG const IsSimd128 auto &dest, const IsGrp auto &base
#define SIMD128_TO_MEM_ARG const IsMem auto &dest, const IsSimd128 auto &base
#define MEM_TO_SIMD128_ARG const IsSimd128 auto &dest, const IsMem auto &base

    class x86_64_writer : public writer {
        enum class imm_mode : std::uint8_t { do_8, do_16, no_64, normal };

        encoder enc{code};

        // grp lays its registers out in bands of eight: rax.., eax.., ax.., al..,
        // then the same four widths again for r8-r15.
        static int reg_num(grp g) {
            const auto v = static_cast<std::uint8_t>(g);
            return (v & 7) | (v >= static_cast<std::uint8_t>(r8) && v <= static_cast<std::uint8_t>(r15b) ? 8 : 0);
        }
        static int reg_bits(grp g) {
            static constexpr int bits[4] = {64, 32, 16, 8};
            return bits[(static_cast<std::uint8_t>(g) >> 3) & 3];
        }
        // spl, bpl, sil and dil are only reachable with a REX prefix
        static bool rex8(grp g) { return g >= spl && g <= dil; }

        // The low `size` bytes of the value, extended by its own signedness.
        void emit_imm(std::integral auto imm, const int size) { enc.imm(static_cast<std::uint64_t>(imm), size); }

        // Fixed displacement widths: [reg + disp] is disp32; a bare [reg] gets disp8 0 unless an immediate follows
        static rm_arg rm_of(const mem& m, const bool before_imm = false) {
            rm_arg a;
            if (m.reg == rip) {
                a.rip = true;
                a.disp = m.disp;
                return a;
            }
            a.base = reg_num(m.reg);
            const int base3 = a.base & 7;
            if (m.mode == mem_mode::scaled_index) {
                a.index = reg_num(m.index);
                a.scale = 1 << (m.scale & 3); // mem::scale holds the raw SIB.ss bits
                a.disp = m.disp;
                a.disp_size = (m.second_mode == mem_mode::disp || base3 == 5) ? 4 : 0;
            }
            else if (m.mode == mem_mode::disp) {
                a.disp = m.disp;
                a.disp_size = 4;
            }
            else {
                a.disp_size = base3 == 5 ? 1 : (base3 == 4 || before_imm) ? 0 : 1;
            }
            return a;
        }

        // One ModRM instruction of the given operand size: op8 for bytes, op otherwise.
        void emit_op(const int bits, const std::uint8_t op8, const std::uint8_t op, const bool two_byte, const int regfield, const rm_arg& rm, const bool force_rex = false) {
            const std::uint8_t o = bits == 8 ? op8 : op;
            if (two_byte) enc.modrm(0, bits == 16, bits == 64, {k2ByteOpcodePrefix, o}, regfield, rm, force_rex);
            else enc.modrm(0, bits == 16, bits == 64, {o}, regfield, rm, force_rex);
        }

        // dest is ModRM.rm and base is ModRM.reg. The operand size is the
        // narrower of the two, so an opcode-extension digit can stand in for base.
        void emit_reg_to_reg(const std::uint8_t op8, const std::uint8_t op, const grp& dest, const grp& base, const bool two_byte = false) {
            const int bits = std::min(reg_bits(dest), reg_bits(base));
            emit_op(bits, op8, op, two_byte, reg_num(base), rm_arg::r(reg_num(dest)), bits == 8 && (rex8(dest) || rex8(base)));
        }

        void emit_reg_to_mem(const std::uint8_t op8, const std::uint8_t op, const mem& dest, const grp& base, const bool two_byte = false) {
            const int bits = std::min(reg_bits(dest.reg), reg_bits(base));
            emit_op(bits, op8, op, two_byte, reg_num(base), rm_of(dest), bits == 8 && (rex8(dest.reg) || rex8(base)));
        }

        // An instruction picked by an opcode-extension digit in ModRM.reg
        void emit_group(const std::uint8_t op8, const std::uint8_t op, const int digit, const grp& r, const bool two_byte = false) { emit_reg_to_reg(op8, op, r, static_cast<grp>(digit), two_byte); }
        void emit_group(const std::uint8_t op8, const std::uint8_t op, const int digit, const mem& m, const bool two_byte = false) { emit_reg_to_mem(op8, op, m, static_cast<grp>(digit), two_byte); }

        void emit_reg_imm(const std::uint8_t op8, const std::uint8_t op, const grp& dest, const std::integral auto imm, const int digit, const imm_mode im_m = imm_mode::normal) {
            const int bits = reg_bits(dest);
            emit_op(bits, op8, op, false, digit, rm_arg::r(reg_num(dest)), bits == 8 && rex8(dest));
            if (bits == 8 || im_m == imm_mode::do_8) emit_imm(imm, 1);
            else if (bits == 16) emit_imm(imm, 2);
            else if (bits == 32 || im_m == imm_mode::no_64) emit_imm(imm, 4);
            else emit_imm(imm, 8);
        }

        // opcode + register, no ModRM; the immediate is as wide as the register
        void emit_reg_imm_basic(const std::uint8_t op8, const std::uint8_t op, const grp& dest, const std::integral auto imm) {
            const int bits = reg_bits(dest);
            enc.plus_reg(bits == 16, bits == 64, {bits == 8 ? op8 : op}, reg_num(dest), bits == 8 && rex8(dest));
            emit_imm(imm, bits / 8);
        }

        // the operand size is the width of the mem's base register
        void emit_mem_imm(const std::uint8_t op8, const std::uint8_t op, const mem& dest, const std::integral auto imm, const int regfield, const imm_mode im_m = imm_mode::normal) {
            if (dest.reg == rip) {
                throw std::invalid_argument("Can't move immediate to rip-relative address.");
            }
            const int bits = reg_bits(dest.reg);
            emit_op(bits, op8, op, false, regfield, rm_of(dest, true), bits == 8 && rex8(dest.reg));
            emit_imm(imm, im_m == imm_mode::do_8 ? 1 : im_m == imm_mode::do_16 ? 2 : im_m == imm_mode::no_64 ? 4 : 8);
        }

        // push/pop: opcode + register. An extended register gets REX.R and
        // REX.W along with REX.B, which the CPU ignores here.
        void emit_reg(const std::uint8_t op, const grp& r) {
            const int bits = reg_bits(r);
            if (bits == 16) push_byte(other_prefix::operand_size_override);
            if (reg_num(r) >= 8) push_byte(bits == 64 ? rex_wrb : rex_rb);
            push_byte(static_cast<std::uint8_t>(op + (reg_num(r) & 7)));
        }

        // An SSE instruction with an optional mandatory prefix: reg is ModRM.reg
        void emit_simd(const std::uint8_t prefix, const std::uint8_t op, const int reg, const rm_arg& rm, const bool rexw = false) { enc.modrm(prefix, false, rexw, {k2ByteOpcodePrefix, op}, reg, rm); }

        // xmm with memory, in the shortest displacement that fits
        void emit_simd_mem(const std::uint8_t prefix, const std::uint8_t op, const simd128& xmm, const mem& m) {
            rm_arg a = rm_of(m);
            if (!a.rip) {
                if (m.mode != mem_mode::disp && m.second_mode != mem_mode::disp) a.disp = 0;
                a.disp_size = -1;
            }
            emit_simd(prefix, op, static_cast<int>(xmm), a);
        }

        void emit_jump(const std::initializer_list<std::uint8_t> opcode, const std::uint32_t target_address) {
            push_bytes(opcode);
            emit_imm(target_address - (static_cast<std::uint32_t>(get_code().size()) + 4), 4);
        }

        void emit_short_jump(const std::uint8_t opcode, const std::uint8_t target_address) {
            const std::uint8_t current_address = get_code().size();
            push_byte(opcode);
            push_byte(static_cast<std::uint8_t>(target_address - (current_address + 2)));
        }

        template <typename T>
        static bool imm_fits(std::int64_t imm) {
            return imm >= (std::numeric_limits<T>::min)() && imm <= (std::numeric_limits<T>::max)();
        }

        // an immediate has to fit the operand it is encoded for: 8, 16 or 32 bits
        // (signed or unsigned), or for a 64-bit operand 32 bits sign-extended
        static void imm_must_fit(const std::integral auto imm, const int bits) {
            const auto v = static_cast<std::int64_t>(imm);
            const bool fits = bits == 8    ? v >= -128 && v <= 255
                              : bits == 16 ? v >= -32768 && v <= 65535
                              : bits == 32 ? v >= INT32_MIN && v <= static_cast<std::int64_t>(UINT32_MAX)
                                           : v >= INT32_MIN && v <= INT32_MAX;
            if (!fits) {
                throw std::invalid_argument("Immediate value does not fit a " + std::to_string(bits) + "-bit operand");
            }
        }

        // an immediate this wide does not fit any of these instructions
        static void no_imm64(const std::integral auto& imm) {
            if (sizeof(imm) == 8) {
                throw std::invalid_argument("Immediate value can not be of size (8 bytes)");
            }
        }

    public:
        bool debug;

        x86_64_writer(bool debug = false) : writer(), debug(debug) {}

        // ---- add/or/adc/sbb/and/sub/xor/cmp: opcodes n*8 .. n*8+3, immediates 80/81 /n
#define X86_ALU(name, n)                                                                                                    \
    void name(REG_TO_REG_ARG) { emit_reg_to_reg(n * 8 + 2, n * 8 + 3, base, dest); }                                         \
    void name(REG_TO_MEM_ARG) { emit_reg_to_mem(n * 8, n * 8 + 1, dest, base); }                                             \
    void name(MEM_TO_REG_ARG) { emit_reg_to_mem(n * 8 + 2, n * 8 + 3, base, dest); }                                         \
    void name(IMM_TO_REG_ARG) {                                                                                             \
        no_imm64(imm);                                                                                                      \
        emit_reg_imm(0x80, 0x81, dest, imm, n, imm_mode::no_64);                                                            \
    }                                                                                                                       \
    void name(IMM_TO_MEM_ARG) {                                                                                             \
        no_imm64(imm);                                                                                                      \
        emit_mem_imm(0x80, 0x81, dest, imm, n, imm_mode::no_64);                                                            \
    }
        X86_ALU(emit_add, 0)
        X86_ALU(emit_or, 1)
        X86_ALU(emit_adc, 2)
        X86_ALU(emit_sbb, 3)
        X86_ALU(emit_and, 4)
        X86_ALU(emit_sub, 5)
        X86_ALU(emit_xor, 6)
        X86_ALU(emit_cmp, 7)
#undef X86_ALU

        // ---- rotates and shifts by an immediate: C0/C1 /n ib (sal is shl)
#define X86_SHIFT(name, n) \
    void name(IMM_TO_REG_ARG) { emit_reg_imm(0xC0, 0xC1, dest, static_cast<std::uint8_t>(imm), n, imm_mode::do_8); }
        X86_SHIFT(emit_rol, 0)
        X86_SHIFT(emit_ror, 1)
        X86_SHIFT(emit_rcl, 2)
        X86_SHIFT(emit_rcr, 3)
        X86_SHIFT(emit_shl, 4)
        X86_SHIFT(emit_shr, 5)
        X86_SHIFT(emit_sal, 6)
        X86_SHIFT(emit_sar, 7)
#undef X86_SHIFT

        // by cl
        void emit_shl(REG_ARG) { emit_group(0xD2, 0xD3, 4, _reg); }
        void emit_shr(REG_ARG) { emit_group(0xD2, 0xD3, 5, _reg); }
        void emit_sar(REG_ARG) { emit_group(0xD2, 0xD3, 7, _reg); }

        // ---- one operand, picked by a digit: F6/F7, FE/FF, 8F
#define X86_GROUP(name, op8, op, n)                        \
    void name(REG_ARG) { emit_group(op8, op, n, _reg); }   \
    void name(MEM_ARG) { emit_group(op8, op, n, m); }
        X86_GROUP(emit_not, 0xF6, 0xF7, 2)
        X86_GROUP(emit_neg, 0xF6, 0xF7, 3)
        X86_GROUP(emit_mul, 0xF6, 0xF7, 4)
        X86_GROUP(emit_imul, 0xF6, 0xF7, 5)
        X86_GROUP(emit_div, 0xF6, 0xF7, 6)
        X86_GROUP(emit_idiv, 0xF6, 0xF7, 7)
        X86_GROUP(emit_inc, 0xFE, 0xFF, 0)
        X86_GROUP(emit_dec, 0xFE, 0xFF, 1)
        X86_GROUP(emit_call, 0xFF, 0xFF, 2)
        X86_GROUP(emit_jmp, 0xFF, 0xFF, 4)
#undef X86_GROUP
        void emit_push(MEM_ARG) { emit_group(0xFF, 0xFF, 6, m); }
        void emit_pop(MEM_ARG) { emit_group(0x8F, 0x8F, 0, m); }
        void emit_push(REG_ARG) { emit_reg(opcode::PUSH_r64_or_16, _reg); }
        void emit_pop(REG_ARG) { emit_reg(opcode::POP_r64_or_16, _reg); }

        void emit_push(SIGNED_IMM_ARG) {
            no_imm64(imm);
            if (imm_fits<std::int8_t>(imm)) {
                push_byte(opcode::PUSH_imm8);
                emit_imm(imm, 1);
            }
            else if (imm_fits<std::int16_t>(imm)) {
                push_bytes({other_prefix::operand_size_override, opcode::PUSH_imm16_or_32});
                emit_imm(imm, 2);
            }
            else {
                push_byte(opcode::PUSH_imm16_or_32);
                emit_imm(imm, 4);
            }
        }

        void emit_push(UNSIGNED_IMM_ARG) {
            no_imm64(imm);
            if (imm_fits<std::uint8_t>(imm)) {
                push_byte(opcode::PUSH_imm8);
                emit_imm(imm, 1);
            }
            else if (imm_fits<std::uint16_t>(imm)) {
                push_bytes({other_prefix::operand_size_override, opcode::PUSH_imm16_or_32});
                emit_imm(imm, 2);
            }
            else {
                push_byte(opcode::PUSH_imm16_or_32);
                emit_imm(imm, 4);
            }
        }

        // ---- condition codes: Jcc rel8 70+n, Jcc rel32 0F 80+n, SETcc 0F 90+n
#define X86_CONDITIONS(X) X(o, 0) X(no, 1) X(b, 2) X(nb, 3) X(z, 4) X(nz, 5) X(be, 6) X(nbe, 7) X(s, 8) X(ns, 9) X(p, 10) X(np, 11) X(l, 12) X(nl, 13) X(le, 14) X(nle, 15)
#define X86_CC(cc, n)                                                                                    \
    void emit_j##cc##_short(REL8_ARG) { emit_short_jump(0x70 + n, target_address); }                     \
    void emit_j##cc##_near(REL32_ARG) { emit_jump({k2ByteOpcodePrefix, 0x80 + n}, target_address); }     \
    void emit_set##cc(REG_ARG) { emit_group(0x90 + n, 0x90 + n, 0, _reg, true); }                        \
    void emit_set##cc(MEM_ARG) { emit_group(0x90 + n, 0x90 + n, 0, m, true); }
        X86_CONDITIONS(X86_CC)
#undef X86_CC
#undef X86_CONDITIONS

        void emit_call(REL32_ARG) { emit_jump({opcode::CALL_rel32}, target_address); }
        void emit_jmp_near(REL32_ARG) { emit_jump({opcode::JMP_rel32}, target_address); }
        void emit_jmp_short(REL8_ARG) { emit_short_jump(opcode::JMP_rel8, target_address); }

        // ---- imul r, r/m, imm: 6B /r ib | 69 /r id
        void emit_imul_r64_imm(const grp& dest, const grp& base, const std::int64_t imm) {
            const bool is_8 = imm >= -128 && imm <= 127;
            enc.modrm(0, false, true, {static_cast<std::uint8_t>(is_8 ? 0x6B : 0x69)}, reg_num(dest), rm_arg::r(reg_num(base)));
            emit_imm(imm, is_8 ? 1 : 4);
        }

        void emit_imul(const IsGrp auto& dest, const IsGrp auto& base, const std::integral auto& imm) {
            no_imm64(imm);
            emit_imul_r64_imm(dest, base, static_cast<std::int64_t>(imm));
        }

        void emit_imul(const IsGrp auto& dest, const IsMem auto& base, const std::integral auto& imm) {
            no_imm64(imm);
            emit_mem_imm(0x6B, 0x69, base, imm, reg_num(dest), imm_mode::no_64);
        }

        // ---- test, xchg, mov, lea
        void emit_test(REG_TO_REG_ARG) { emit_reg_to_reg(0x84, 0x85, dest, base); }
        void emit_test(REG_TO_MEM_ARG) { emit_reg_to_mem(0x84, 0x85, dest, base); }
        void emit_test(IMM_TO_REG_ARG) {
            imm_must_fit(imm, reg_bits(dest));
            emit_reg_imm(0xF6, 0xF7, dest, imm, 1, imm_mode::no_64);
        }
        void emit_test(IMM_TO_MEM_ARG) {
            imm_must_fit(imm, reg_bits(dest.reg));
            emit_mem_imm(0xF6, 0xF7, dest, imm, 1, imm_mode::no_64);
        }

        void emit_xchg(REG_TO_REG_ARG) { emit_reg_to_reg(0x86, 0x87, dest, base); }
        void emit_xchg(MEM_TO_REG_ARG) { emit_reg_to_mem(0x86, 0x87, base, dest); }

        void emit_mov(REG_TO_REG_ARG) { emit_reg_to_reg(0x88, 0x89, dest, base); }
        void emit_mov(REG_TO_MEM_ARG) { emit_reg_to_mem(0x88, 0x89, dest, base); }
        void emit_mov(MEM_TO_REG_ARG) { emit_reg_to_mem(0x8A, 0x8B, base, dest); }
        void emit_mov(IMM_TO_REG_ARG) { emit_reg_imm_basic(0xB0, 0xB8, dest, imm); }
        void emit_mov(IMM_TO_MEM_ARG) {
            const int bits = reg_bits(dest.reg);
            imm_must_fit(imm, bits);
            emit_mem_imm(0xC6, 0xC7, dest, imm, 0, bits == 8 ? imm_mode::do_8 : bits == 16 ? imm_mode::do_16 : imm_mode::no_64);
        }

        void emit_lea(MEM_TO_REG_ARG) { emit_reg_to_mem(0x8D, 0x8D, base, dest); }

        // zero- and sign-extension from 8 or 16 bits, and from 32 with movsxd
        void emit_movzx(REG_TO_REG_ARG, bool is_8 = true) { emit_reg_to_reg(is_8 ? 0xB6 : 0xB7, is_8 ? 0xB6 : 0xB7, base, dest, true); }
        void emit_movzx(MEM_TO_REG_ARG, bool is_8 = true) { emit_reg_to_mem(is_8 ? 0xB6 : 0xB7, is_8 ? 0xB6 : 0xB7, base, dest, true); }
        void emit_movsx(REG_TO_REG_ARG, bool is_8 = true) { emit_reg_to_reg(is_8 ? 0xBE : 0xBF, is_8 ? 0xBE : 0xBF, base, dest, true); }
        void emit_movsx(MEM_TO_REG_ARG, bool is_8 = true) { emit_reg_to_mem(is_8 ? 0xBE : 0xBF, is_8 ? 0xBE : 0xBF, base, dest, true); }
        void emit_movsxd(REG_TO_REG_ARG) { emit_reg_to_reg(0x63, 0x63, base, dest); }
        void emit_movsxd(MEM_TO_REG_ARG) { emit_reg_to_mem(0x63, 0x63, base, dest); }

        // ---- no operands
        void emit_nop() { push_byte(opcode::NOP); }
        void emit_retn() { push_byte(opcode::RETN); }
        void emit_ret() { emit_retn(); }
        void emit_retf() { push_byte(opcode::RETF); }
        void emit_cqo() { push_bytes({rex_w, opcode::CWD}); } // sign-extend rax into rdx:rax
        void emit_syscall() { push_bytes({k2ByteOpcodePrefix, opcode_2b::SYSCALL}); }

        void emit_function_prologue() {
            emit_push(rbp);
            emit_mov(rbp, rsp);
        }

        void emit_function_epilogue() {
            emit_mov(rsp, rbp);
            emit_pop(rbp);
        }

        // ---- SSE, xmm with xmm: [prefix] 0F op /r
#define X86_SSE(name, prefix, op) \
    void name(SIMD128_TO_SIMD128_ARG) { emit_simd(prefix, op, static_cast<int>(dest), rm_arg::r(static_cast<int>(base))); }
        X86_SSE(emit_xorps, 0, 0x57)
        X86_SSE(emit_addsd, kREPNE_Prefix, 0x58)
        X86_SSE(emit_addss, kREP_Prefix, 0x58)
        X86_SSE(emit_subsd, kREPNE_Prefix, 0x5C)
        X86_SSE(emit_subss, kREP_Prefix, 0x5C)
        X86_SSE(emit_mulsd, kREPNE_Prefix, 0x59)
        X86_SSE(emit_mulss, kREP_Prefix, 0x59)
        X86_SSE(emit_divsd, kREPNE_Prefix, 0x5E)
        X86_SSE(emit_divss, kREP_Prefix, 0x5E)
        X86_SSE(emit_cvtss2sd, kREP_Prefix, 0x5A)
        X86_SSE(emit_cvtsd2ss, kREPNE_Prefix, 0x5A)
        X86_SSE(emit_movss, kREP_Prefix, 0x10)
        X86_SSE(emit_movsd, kREPNE_Prefix, 0x10)
        X86_SSE(emit_comiss, 0, 0x2F)
        X86_SSE(emit_comisd, operand_size_override, 0x2F)
#undef X86_SSE

        void emit_movss(SIMD128_TO_MEM_ARG) { emit_simd_mem(kREP_Prefix, 0x11, base, dest); }
        void emit_movss(MEM_TO_SIMD128_ARG) { emit_simd_mem(kREP_Prefix, 0x10, dest, base); }
        void emit_movsd(SIMD128_TO_MEM_ARG) { emit_simd_mem(kREPNE_Prefix, 0x11, base, dest); }
        void emit_movsd(MEM_TO_SIMD128_ARG) { emit_simd_mem(kREPNE_Prefix, 0x10, dest, base); }

        // between a general register and an xmm register, bits preserved: 66 [REX.W] 0F 6E/7E /r
        void emit_movq(REG_TO_SIMD128_ARG) { emit_simd(operand_size_override, 0x6E, static_cast<int>(dest), rm_arg::r(reg_num(base)), reg_bits(base) == 64); }
        void emit_movq(const grp& dest, const simd128& base) { emit_simd(operand_size_override, 0x7E, static_cast<int>(base), rm_arg::r(reg_num(dest)), reg_bits(dest) == 64); }
        void emit_movd(REG_TO_SIMD128_ARG) { emit_simd(operand_size_override, 0x6E, static_cast<int>(dest), rm_arg::r(reg_num(base)), reg_bits(base) == 64); }

        // integer <-> float conversions on 64-bit registers
        void emit_cvttsd2si(const grp& dst, const simd128& src) { emit_simd(kREPNE_Prefix, 0x2C, reg_num(dst), rm_arg::r(static_cast<int>(src)), true); }
        void emit_cvttss2si(const grp& dst, const simd128& src) { emit_simd(kREP_Prefix, 0x2C, reg_num(dst), rm_arg::r(static_cast<int>(src)), true); }
        void emit_cvtsi2sd(const simd128& dst, const grp& src) { emit_simd(kREPNE_Prefix, 0x2A, static_cast<int>(dst), rm_arg::r(reg_num(src)), true); }
        void emit_cvtsi2ss(const simd128& dst, const grp& src) { emit_simd(kREP_Prefix, 0x2A, static_cast<int>(dst), rm_arg::r(reg_num(src)), true); }

        void emit_fmod_double(simd128 result, simd128 x, simd128 y, simd128 temp1, simd128 temp2, grp temp_gpr) {
            emit_movsd(temp1, x);
            emit_divsd(temp1, y);
            emit_cvttsd2si(temp_gpr, temp1);
            emit_cvtsi2sd(temp2, temp_gpr);
            emit_mulsd(temp2, y);
            emit_movsd(result, x);
            emit_subsd(result, temp2);
        }

        void emit_fmod_float(simd128 result, simd128 x, simd128 y, simd128 temp1, simd128 temp2, grp temp_gpr) {
            emit_movss(temp1, x);
            emit_divss(temp1, y);
            emit_cvttss2si(temp_gpr, temp1);
            emit_cvtsi2ss(temp2, temp_gpr);
            emit_mulss(temp2, y);
            emit_movss(result, x);
            emit_subss(result, temp2);
        }
    };
} // namespace occult::x86_64
