#pragma once
#include <cstdint>
#include <iterator>
#include <string>
#include <variant>
#include <vector>

namespace occult {
    constexpr const char* kStructPtrSuffix = "_ptr";

    // Every IR opcode, once: the enum and the names the IR dump prints both
    // come from this list.
    //
    //   op_jz / op_jnz           je / jne
    //   op_jb, op_jbe, op_ja,    unsigned compares, for floats after COMISS/COMISD
    //   op_jae
    //   op_call_indirect         operand = fn-pointer signature, type = argc; the
    //                            callee is pushed before the args
    //   op_error_jump            operand = label. After a compare of the error flag
    //                            with 0: if an error is in flight, drop the
    //                            expression's temporaries and jump there
    //   op_propagate             leave the function because an error is in flight
    //   op_member_addr           address of a member rather than its value: @s.field
    //   op_declare_local         reserve a zeroed stack slot for `T x;` (so asm
    //                            blocks can name it)
#define OCCULT_IR_OPCODES(X) \
    X(null_op) X(op_push) X(op_push_for_ret) X(op_push_single) X(op_store) X(op_load) X(op_add) X(op_div) \
    X(op_mod) X(op_sub) X(op_mul) X(op_imul) X(op_idiv) X(op_imod) X(op_logical_and) X(op_logical_or) \
    X(op_bitwise_and) X(op_bitwise_or) X(op_bitwise_xor) X(op_bitwise_not) X(op_not) X(op_bitwise_lshift) \
    X(op_bitwise_rshift) X(op_ibitwise_rshift) X(op_negate) X(op_negatef32) X(op_negatef64) X(op_jmp) X(op_jz) \
    X(op_jnz) X(op_jl) X(op_jle) X(op_jg) X(op_jge) X(op_jb) X(op_jbe) X(op_ja) X(op_jae) X(op_setz) X(op_setnz) \
    X(op_setl) X(op_setle) X(op_setg) X(op_setge) X(op_cmp) X(op_cmpf32) X(op_cmpf64) X(op_ret) X(op_call) \
    X(op_call_indirect) X(op_error_jump) X(op_propagate) X(op_syscall) X(op_addf32) X(op_divf32) X(op_subf32) \
    X(op_mulf32) X(op_modf32) X(op_addf64) X(op_divf64) X(op_subf64) X(op_mulf64) X(op_modf64) X(label) \
    X(op_array_decl) X(op_array_access_element) X(op_array_store_element) X(op_declare_where_to_store) \
    X(op_array_dimensions) X(op_array_size) X(op_decl_array_type) X(op_reference) X(op_dereference) \
    X(op_dereference_assign) X(op_store_at_addr) X(op_mark_for_array_access) X(op_struct_decl) \
    X(op_member_access) X(op_member_addr) X(op_member_store) X(op_struct_load) X(op_struct_store) \
    X(op_push_shellcode) X(op_cast) X(op_pointee) X(op_bitcast) X(op_sizeof) X(op_declare_local) X(op_asm_code)

    enum ir_opcode {
#define X(name) name,
        OCCULT_IR_OPCODES(X)
#undef X
    };

    // The enumerator without its op_ prefix, apart from two older spellings.
    inline std::string opcode_to_string(ir_opcode op) {
        static const char* const names[] = {
#define X(name) #name,
            OCCULT_IR_OPCODES(X)
#undef X
        };
        if (op == op_push_for_ret) return "push_ret";
        if (op == op_array_access_element) return "array_access_elem";
        if (op <= null_op || static_cast<std::size_t>(op) >= std::size(names)) return "unknown_opcode";
        const std::string name = names[op];
        return name.starts_with("op_") ? name.substr(3) : name;
    }

    struct ir_argument {
        std::string name;
        std::string type;

        ir_argument(std::string name, std::string type) : name(std::move(name)), type(std::move(type)) {}
    };

    using ir_operand = std::variant<std::monostate, std::int64_t, std::uint64_t, std::int32_t, std::uint32_t, std::int16_t, std::uint16_t, std::int8_t, std::uint8_t, double, float, std::string>;

    struct ir_instr {
        ir_opcode op;
        ir_operand operand;
        std::string type;
        bool result_used = false; // only for calls
        std::string owner;

        ir_instr(const ir_opcode op, ir_operand operand) : op(op), operand(std::move(operand)) {}

        ir_instr(const ir_opcode op, ir_operand operand, std::string type) : op(op), operand(std::move(operand)), type(std::move(type)) {}

        ir_instr(const ir_opcode op, ir_operand operand, std::string type, bool result_used)
        : op(op), operand(std::move(operand)), type(std::move(type)), result_used(result_used) {}

        explicit ir_instr(const ir_opcode op) : op(op), operand(std::monostate()) {}
    };

    using ir_body = std::vector<ir_instr>;

    struct ir_function {
        ir_body code;
        std::vector<ir_argument> args;
        std::string name;
        std::string type;
        std::string return_fnptr_sig; // non-empty when the function returns a fn-pointer
        bool uses_shellcode = false;
        bool is_external = false;
        bool is_variadic = false;
        bool uses_assembly = false;
        std::string library; // an extern fn's, when its module names one

        bool operator==(const ir_function& other) const { return name == other.name; }
    };

    struct ir_function_hasher {
        size_t operator()(const ir_function& ir_func) const { return std::hash<std::string>{}(ir_func.name); }
    };

    struct ir_struct_member {
        std::string datatype; // name of the datatype / or structure for custom datatype
        std::string name;     // name of the member variable
        std::int32_t union_group = 0; // 0 = normal; same non-zero means members share an offset
        std::int32_t element_count = 0;

        ir_struct_member() = default;

        ir_struct_member(std::string datatype, std::string name) : datatype(std::move(datatype)), name(std::move(name)) {}
        ir_struct_member(std::string datatype, std::string name, std::int32_t group)
            : datatype(std::move(datatype)), name(std::move(name)), union_group(group) {}
        ir_struct_member(std::string datatype, std::string name, std::int32_t group, std::int32_t count)
            : datatype(std::move(datatype)), name(std::move(name)), union_group(group), element_count(count) {}
    };

    struct ir_struct {                         // used for custom data types (structures in the IR)
        std::string datatype;                  // name of the structure / custom data type
        std::vector<ir_struct_member> members; // list of members
        bool opaque{};                         // extern struct Name; declared, never laid out

        ir_struct() = default;

        ir_struct(std::string datatype, std::vector<ir_struct_member> members) : datatype(std::move(datatype)), members(std::move(members)) {}
    };

    enum ir_typename : std::uint8_t { int8, int16, int32, int64, uint8, uint16, uint32, uint64, float32, float64, string, boolean };
} // namespace occult
