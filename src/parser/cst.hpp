#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "../lexer/lexer.hpp"
#include "../util/color_defs.hpp"

namespace occult {
    enum class cst_type {
        root,
        block,
        identifier,
        function,
        ifstmt,
        elsestmt,
        elseifstmt,
        loopstmt,
        whilestmt,
        forstmt,
        continuestmt,
        breakstmt,
        gotostmt,
        labelstmt,
        returnstmt,
        functionarguments,
        functioncall,
        assignment,
        bool_datatype,
        int8_datatype, // char
        int16_datatype,
        int32_datatype,
        int64_datatype,
        uint8_datatype,
        uint16_datatype,
        uint32_datatype,
        uint64_datatype,
        float32_datatype,
        float64_datatype,
        string_datatype,
        number_literal,
        float_literal,
        add_operator,
        subtract_operator,
        unary_plus_operator,
        unary_minus_operator,
        multiply_operator,
        division_operator,
        modulo_operator,
        bitwise_and,
        unary_bitwise_not,
        bitwise_or,
        xor_operator,
        bitwise_lshift,
        bitwise_rshift,
        and_operator,
        or_operator,
        unary_not_operator,
        equals_operator,
        not_equals_operator,
        greater_than_operator,
        less_than_operator,
        greater_than_or_equal,
        less_than_or_equal,
        greater_than_or_equal_operator,
        less_than_or_equal_operator,
        callarg,
        comma,
        include,
        stringliteral,
        forcondition, // only used in for loops, special condition
        foriterexpr,  // only used in for loops, special for only iteration of integers
        charliteral,
        functionargument,
        label,
        array,
        pointer,
        dimensions_count,
        dimension,
        arraybody,
        arrayelem,
        arrayaccess,
        dereference,
        reference,
        expr_start,
        expr_end,
        structure,
        customtype,
        memberaccess,
        generic_expression,
        func_uses_shellcode,
        shellcode,
        cast_to_datatype,
        sizeof_expr,
        variadic,
        generic_type,
        enumeration,
        enum_access,
        switchstmt,
        casestmt,
        defaultstmt,
        moduledecl,
        importdecl,
        func_uses_asm,
        func_is_external,
        struct_is_opaque,
        struct_is_error,
        union_group,
        asm_code,
        trystmt,
        catchclause,
        finallyblock,
        errorstmt,
        deferstmt,
        type_alias,
        func_is_exported,
        global_is_exported
    };

    struct cst_position {
        const std::string* file = nullptr;
        std::uint32_t line = 0;
        std::uint32_t column = 0;
    };

    class cst {
        std::vector<std::unique_ptr<cst>> children;

    public:
        virtual ~cst() = default;

        cst() = default;

        std::string content; // base class
        std::size_t num_pointers = 0;
        bool do_not = false;
        bool is_reference = false;
        bool is_const = false;
        bool is_char = false; // i8-backed node declared with the distinct `char` type
        std::string fnptr_sig; // non-empty => this i64 slot is a function pointer, e.g. "fn(int64,int64)int64"
        std::string origin;    // file:line of a call to error(), for the report it makes
        std::string library;   // an extern fn's, from the `link "..."` on its module
        std::string handler;   // a call's: the label an error it raises goes to
        std::int64_t type_id = -1; // an error type's or a catch's: -1 means no type attached

        // where this node came from: the token the parser was on when it made it (line 0 = unknown)
        const std::string* file = nullptr;
        std::uint32_t line = 0;
        std::uint32_t column = 0;

        static inline cst_position here; // set by the parser as it walks tokens; read by new_node

        // pointers into this set stay valid, so nodes can share one copy of each file name
        static const std::string* intern_file(const std::string& path) {
            static std::unordered_set<std::string> files;
            return &*files.insert(path).first;
        }

        template <typename BaseCst = cst>
        static std::unique_ptr<BaseCst> new_node() {
            auto node = std::make_unique<BaseCst>();
            node->file = here.file;
            node->line = here.line;
            node->column = here.column;
            return node;
        }

        template <typename BaseCst = cst>
        static std::unique_ptr<BaseCst> new_node(std::string content) {
            auto node = new_node<BaseCst>();
            node->content = content;

            return node;
        }

        template <typename BaseCst = cst>
        static std::unique_ptr<BaseCst> cast(cst* node) {
            if (auto casted_node = dynamic_cast<BaseCst*>(node)) {
                return std::unique_ptr<BaseCst>(casted_node);
            }

            return nullptr;
        }

        template <typename BaseCst = cst>
        static BaseCst* cast_raw(cst* node) {
            if (auto casted_node = dynamic_cast<BaseCst*>(node)) {
                return casted_node;
            }

            return nullptr;
        }

        void add_child(std::unique_ptr<cst> child) { children.push_back(std::move(child)); }

        std::vector<std::unique_ptr<cst>>& get_children() { return children; }

        const std::vector<std::unique_ptr<cst>>& get_children_const() const { return children; }

        virtual cst_type get_type() = 0;

        virtual std::string to_string() = 0;

        virtual std::unique_ptr<cst> clone() const = 0;

        void visualize(const int depth = 0) {
            const std::string indent(depth * 2, ' ');
            std::string output = indent + to_string();

            if (std::string content_copy = content; !content_copy.empty()) {
                size_t pos = 0;

                while ((pos = content_copy.find('\n', pos)) != std::string::npos) {
                    content_copy.replace(pos, 1, "\\n");
                    pos += 2;
                }

                output += ": " + content_copy;
            }

            if (do_not) {
                output += GREEN " (do_not = true)" RESET;
            }

            if (num_pointers > 0) {
                output += YELLOW " (num_pointers = " + std::to_string(num_pointers) + ")" + RESET;
            }

            std::cout << output << "\n";

            for (const auto& child : children) {
                child->visualize(depth + 1);
            }
        }
    };

    // the integer type an enum declared `enum Kind : u8` is stored as, by its node
    inline std::unordered_map<const cst*, std::string> enum_storage_type;

#define NODE(tt, nn)                                                                                                                                                                                                                           \
    class nn final : public cst {                                                                                                                                                                                                              \
    public:                                                                                                                                                                                                                                    \
        cst_type get_type() override { return cst_type::tt; }                                                                                                                                                                                  \
        std::string to_string() override { return #nn; }                                                                                                                                                                                       \
        std::unique_ptr<cst> clone() const override {                                                                                                                                                                                          \
            auto copy = std::make_unique<nn>();                                                                                                                                                                                                \
            copy->content = content;                                                                                                                                                                                                           \
            copy->num_pointers = num_pointers;                                                                                                                                                                                                 \
            copy->do_not = do_not;                                                                                                                                                                                                             \
            copy->is_reference = is_reference;                                                                                                                                                                                                 \
            copy->is_const = is_const;                                                                                                                                                                                                         \
            copy->is_char = is_char;                                                                                                                                                                                                         \
            copy->fnptr_sig = fnptr_sig;                                                                                                                                                                                                       \
            copy->origin = origin;                                                                                                                                                                                                             \
            copy->library = library;                                                                                                                                                                                                           \
            copy->handler = handler;                                                                                                                                                                                                           \
            copy->type_id = type_id;                                                                                                                                                                                                           \
            copy->file = file;                                                                                                                                                                                                                 \
            copy->line = line;                                                                                                                                                                                                                 \
            copy->column = column;                                                                                                                                                                                                             \
            for (const auto& child : get_children_const()) {                                                                                                                                                                                   \
                copy->add_child(child->clone());                                                                                                                                                                                               \
            }                                                                                                                                                                                                                                  \
            return copy;                                                                                                                                                                                                                       \
        }                                                                                                                                                                                                                                      \
    };

    NODE(root, cst_root)

    NODE(block, cst_block)

    NODE(identifier, cst_identifier)

    NODE(function, cst_function)

    NODE(forcondition, cst_forcondition)

    NODE(foriterexpr, cst_foriterexpr)

    NODE(functionarguments, cst_functionargs)

    NODE(functionargument, cst_functionarg)

    NODE(callarg, cst_callarg)

    NODE(functioncall, cst_functioncall)

    NODE(ifstmt, cst_ifstmt)

    NODE(elsestmt, cst_elsestmt)

    NODE(elseifstmt, cst_elseifstmt)

    NODE(loopstmt, cst_loopstmt)

    NODE(whilestmt, cst_whilestmt)

    NODE(forstmt, cst_forstmt)

    NODE(continuestmt, cst_continuestmt)

    NODE(breakstmt, cst_breakstmt)

    NODE(gotostmt, cst_gotostmt)

    NODE(labelstmt, cst_labelstmt)

    NODE(returnstmt, cst_returnstmt)

    NODE(assignment, cst_assignment)

    NODE(int8_datatype, cst_int8)

    NODE(int16_datatype, cst_int16)

    NODE(int32_datatype, cst_int32)

    NODE(int64_datatype, cst_int64)

    NODE(uint8_datatype, cst_uint8)

    NODE(uint16_datatype, cst_uint16)

    NODE(uint32_datatype, cst_uint32)

    NODE(uint64_datatype, cst_uint64)

    NODE(float32_datatype, cst_float32)

    NODE(float64_datatype, cst_float64)

    NODE(string_datatype, cst_string)

    NODE(number_literal, cst_numberliteral)

    NODE(float_literal, cst_floatliteral)

    NODE(add_operator, cst_add)

    NODE(subtract_operator, cst_subtract)

    NODE(unary_plus_operator, cst_unary_plus)

    NODE(unary_minus_operator, cst_unary_minus)

    NODE(multiply_operator, cst_multiply)

    NODE(division_operator, cst_divide)

    NODE(modulo_operator, cst_modulo)

    NODE(bitwise_and, cst_bitwise_and)

    NODE(unary_bitwise_not, cst_unary_bitwise_not)

    NODE(bitwise_or, cst_bitwise_or)

    NODE(xor_operator, cst_xor)

    NODE(bitwise_lshift, cst_bitwise_lshift)

    NODE(bitwise_rshift, cst_bitwise_rshift)

    NODE(and_operator, cst_and)

    NODE(or_operator, cst_or)

    NODE(unary_not_operator, cst_unary_not)

    NODE(equals_operator, cst_equals)

    NODE(not_equals_operator, cst_not_equals)

    NODE(greater_than_operator, cst_greater_than)

    NODE(less_than_operator, cst_less_than)

    NODE(greater_than_or_equal_operator, cst_greater_than_or_equal)

    NODE(less_than_or_equal_operator, cst_less_than_or_equal)

    NODE(comma, cst_comma)

    NODE(include, cst_includestmt)

    NODE(stringliteral, cst_stringliteral)

    NODE(charliteral, cst_charliteral)

    NODE(label, cst_label)

    NODE(array, cst_array)

    NODE(structure, cst_struct)

    NODE(dimensions_count, cst_dimensions_count)

    NODE(dimension, cst_dimension)

    NODE(arraybody, cst_arraybody)

    NODE(arrayelem, cst_arrayelement)

    NODE(arrayaccess, cst_arrayaccess)

    NODE(dereference, cst_dereference)

    NODE(reference, cst_reference)

    NODE(expr_start, cst_expr_start) // not used
    NODE(expr_end,
         cst_expr_end) // used to mark an end of an expression for comparisons
    NODE(customtype, cst_customtype)

    NODE(memberaccess, cst_memberaccess)

    NODE(generic_expression, cst_generic_expr)

    NODE(bool_datatype, cst_bool)

    NODE(func_uses_shellcode, cst_func_uses_shellcode)
    NODE(func_uses_asm, cst_func_uses_asm)
    NODE(func_is_external, cst_func_is_external)

    NODE(struct_is_opaque, cst_struct_is_opaque)
    NODE(struct_is_error, cst_struct_is_error)
    NODE(union_group, cst_union_group)
    NODE(type_alias, cst_typealias)
    NODE(func_is_exported, cst_func_is_exported)
    NODE(global_is_exported, cst_global_is_exported)
    NODE(shellcode, cst_shellcode)
    NODE(asm_code, cst_asm_code)

    NODE(cast_to_datatype, cst_cast_to_datatype)
    NODE(sizeof_expr, cst_sizeof_expr)
    NODE(variadic, cst_variadic)

    NODE(generic_type, cst_generic_type)

    NODE(enumeration, cst_enum)

    NODE(enum_access, cst_enum_access)

    NODE(switchstmt, cst_switchstmt)

    NODE(casestmt, cst_casestmt)

    NODE(defaultstmt, cst_defaultstmt)

    NODE(moduledecl, cst_moduledecl)

    NODE(importdecl, cst_importdecl)
    NODE(trystmt, cst_trystmt)
    NODE(catchclause, cst_catchclause)
    NODE(finallyblock, cst_finallyblock)
    NODE(errorstmt, cst_errorstmt)
    NODE(deferstmt, cst_deferstmt)
} // namespace occult
