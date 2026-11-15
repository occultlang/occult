#pragma once
#include <source_location>
#include <stack>
#include <unordered_map>
#include <unordered_set>
#include "../lexer/lexer.hpp"
#include "cst.hpp"
#include "error.hpp"

namespace occult {
    struct generic_template {
        std::vector<std::string> type_params;
        std::vector<token_t> tokens;
        std::string name;
        bool is_specialization = false;

        std::vector<std::string> spec_entries;

        std::string file; // where the template was written, so its instances point back there
    };

    class parser {
    public:
        enum class state : std::uint8_t { neutral, failed, success };

    private:
        std::unique_ptr<cst_root> root;
        std::vector<token_t> stream;
        std::size_t pos = 0;
        state parser_state = state::neutral;
        std::unordered_map<std::string, cst*> custom_type_map; // used for structures
        std::unordered_map<std::string, std::vector<token_t>> type_aliases;
        std::size_t type_alias_depth = 0;
        std::string source_file_path;
        std::unordered_map<std::string, std::unique_ptr<cst_generic_type>> cst_generic_type_cache;

        std::unordered_map<std::string, generic_template> generic_struct_templates;
        std::unordered_map<std::string, generic_template> generic_func_templates;
        std::unordered_set<std::string> instantiated_generics;

        int template_registration_depth = 0;
        std::vector<token_t> stray_type_is;

        bool spec_registration = false;

        // Struct body depth, kept so a stray `is_type` outside a generic
        // reports at its own position rather than at the enclosing scope.
        int struct_body_depth = 0;
        int generic_template_capture = 0;

        std::unordered_map<std::string, std::unordered_map<std::string, std::int64_t>> enum_definitions;

        struct pending_method_set {
            std::string struct_template_name;
            std::string new_struct_name;
            std::vector<std::vector<token_t>> concrete_type_args;
        };

        std::vector<pending_method_set> pending_methods;

        std::vector<std::string> module_prefix_stack; // current nesting of module names
        std::vector<std::string> imported_modules;    // imported module paths (e.g. "std::math")

        std::string current_module_prefix() const;

        std::vector<std::string> source_lines;
        std::size_t error_count = 0;
        std::size_t recursion_depth = 0;
        static constexpr std::size_t max_recursion_depth = 256;

        token_t peek(std::uintptr_t _pos = 0);

        token_t previous();

        void consume(std::uintptr_t amt = 1);
        void mark(const token_t& t) const; // the position new CST nodes get
        mutable const std::string* interned_path = nullptr;
        void stamp_type(cst* node, const token_t& t) const; // put a struct-typed node at its type name

        static bool match(const token_t& t, token_type tt);

        void parse_function_call_expr(std::vector<std::unique_ptr<cst>>& expr_cst_ref, const std::vector<token_t>& expr_ref, const token_t& curr_tok_ref, std::size_t& i_ref);

        void parse_access_chain_expr(std::vector<std::unique_ptr<cst>>& expr_cst_ref, const std::vector<token_t>& expr_ref, const token_t& curr_tok_ref, std::size_t& i_ref);

        std::unique_ptr<cst> extend_access_chain_expr(std::unique_ptr<cst> base, const std::vector<token_t>& expr_ref, std::size_t& i_ref);


        void shunting_yard(std::stack<token_t>& stack_ref, std::vector<std::unique_ptr<cst>>& expr_cst_ref, const token_t& curr_tok_ref) const;

        void shunting_yard_stack_cleanup(std::stack<token_t>& stack_ref, std::vector<std::unique_ptr<cst>>& expr_cst_ref) const;

        bool is_castable(token_t t) const;

        // `expr[i]` begins a cast: a type keyword, or a type parameter of the
        // generic whose body is being registered.  See parser.cpp.
        bool is_cast_target(const std::vector<token_t>& expr, std::size_t i) const;

        std::vector<std::unique_ptr<cst>> parse_expression(const std::vector<token_t>& expr);

        std::unique_ptr<cst_function> parse_function(bool is_external = false);
        std::string parse_asm_arch();                                       // ( arch ) after asm / shellcode
        std::unique_ptr<cst> parse_asm_statement();                         // asm(arch) { ... } / shellcode(arch) { ... }
        std::unique_ptr<cst_shellcode> parse_shellcode_bytes(const std::string& arch); // { 0x90 0xC3 ... }

        std::unique_ptr<cst_block> parse_block();

        std::unique_ptr<cst_assignment> parse_assignment();

        std::unique_ptr<cst> parse_datatype();
        void parse_type_tail(cst* node);
        std::string generic_struct_name(const std::string& template_name);
        std::unique_ptr<cst> struct_type(const token_t& at, const std::string& name);

        std::unique_ptr<cst_identifier> parse_identifier();

        template <typename ParentNode>
        void parse_expression_until(ParentNode* parent, token_type t);

        template <typename IntegerCstType = cst>
        std::unique_ptr<IntegerCstType> parse_integer_type();

        std::unique_ptr<cst_string> parse_string();

        std::unique_ptr<cst> parse_compound_assignment_identifier(std::unique_ptr<cst_identifier> to_assign);

        std::unique_ptr<cst> parse_keyword(bool nested_function = false);
        std::unique_ptr<cst> parse_access_statement(std::ptrdiff_t semi, bool calls);
        std::unique_ptr<cst> parse_fnptr_type();  // fn(<types>) [ret] [name]
        std::unique_ptr<cst> parse_fnptr_decl();  // fn(<types>) [ret] name [= expr];

        std::unique_ptr<cst_struct> parse_custom_type();

        std::unique_ptr<cst_ifstmt> parse_if();

        std::unique_ptr<cst_elseifstmt> parse_elseif();

        std::unique_ptr<cst_elsestmt> parse_else();

        std::unique_ptr<cst_loopstmt> parse_loop();

        std::unique_ptr<cst_whilestmt> parse_while();

        std::unique_ptr<cst_forstmt> parse_regular_for(std::unique_ptr<cst_forstmt> existing_for_node);

        std::unique_ptr<cst_forstmt> parse_for();

        std::unique_ptr<cst_continuestmt> parse_continue();

        std::unique_ptr<cst_breakstmt> parse_break();

        std::unique_ptr<cst_gotostmt> parse_goto();

        std::unique_ptr<cst_labelstmt> parse_label();

        std::unique_ptr<cst_returnstmt> parse_return();
        std::unique_ptr<cst> parse_try();
        std::unique_ptr<cst_errorstmt> parse_error_stmt();
        std::unique_ptr<cst_deferstmt> parse_defer();
        std::unique_ptr<cst_struct> parse_error_decl();

        std::unique_ptr<cst_array> parse_array();

        std::unique_ptr<cst_struct> parse_struct(bool is_extern = false);
        std::unique_ptr<cst_struct> parse_union_decl();
        std::unique_ptr<cst> parse_type_alias();

        std::unique_ptr<cst_enum> parse_enum();

        std::unique_ptr<cst_switchstmt> parse_switch();

        std::unique_ptr<cst> parse_module();

        std::unique_ptr<cst> parse_import();

        std::vector<std::vector<token_t>> parse_type_argument_tokens();

        std::vector<std::vector<token_t>> peek_type_argument_tokens() const;

        std::string mangle_type_args_key(const std::vector<std::vector<token_t>>& concrete_type_args) const;

        std::string best_specialization(const std::string& template_name,
                                        const std::vector<std::vector<token_t>>& concrete_type_args,
                                        const std::unordered_map<std::string, generic_template>& templates) const;
        bool type_args_have_generic_params(const std::vector<std::vector<token_t>>& type_args) const;
        std::string mangle_type_token_sequence(const std::vector<token_t>& tokens) const;

        std::string instantiate_generic_struct(const std::string& template_name, const std::vector<std::vector<token_t>>& concrete_type_args);
        std::string mangle_generic_struct_name(const std::string& template_name, const std::vector<std::vector<token_t>>& concrete_type_args) const;

        void parse_instance(std::vector<token_t> substituted, const std::string& file, bool is_struct);
        void instantiate_generic_function(const std::string& template_name, const std::vector<std::vector<token_t>>& concrete_type_args);
        void instantiate_methods_for_struct(const std::string& struct_template_name, const std::string& new_struct_name, const std::vector<std::vector<token_t>>& concrete_type_args);

        std::vector<token_t> preprocess_generic_calls(const std::vector<token_t>& expr);

        bool try_parse_forward_generic_struct_type(std::unique_ptr<cst>& out_node);

        void synchronize(const parsing_error& e);
        void report(const parsing_error& e);
        std::unique_ptr<cst> salvage_declaration(std::uintptr_t start);
        void skip_statement(std::uintptr_t start);
        bool at_top_level_item(); // `fn name`, `generic<`, `extern`, `include`: can't appear inside a block
        int line_indent(std::uintptr_t at) const;
        std::uintptr_t brace_suspect = 0; // `{` whose `}` sits at the wrong indentation: the likely unclosed one
        bool unclosed_reported = false;
        int brace_balance = 0; // `{` minus `}` in the stream; nonzero means some block lost (or gained) one
        void never_closed(std::uintptr_t open_at);
        static int count_braces(const std::vector<token_t>& tokens);
        bool own_line_close(std::uintptr_t open_at) const;
        bool lost_close(std::uintptr_t open_at);
        bool extra_close(std::uintptr_t open_at);

        void import_generic_templates(const std::unordered_map<std::string, generic_template>& struct_templates, const std::unordered_map<std::string, generic_template>& func_templates, const std::unordered_set<std::string>& instantiated,
                                      const std::unordered_map<std::string, cst*>& types, const std::unordered_map<std::string, std::unordered_map<std::string, std::int64_t>>& enums = {});

        const std::unordered_map<std::string, generic_template>& get_generic_struct_templates() const { return generic_struct_templates; }
        const std::unordered_map<std::string, generic_template>& get_generic_func_templates() const { return generic_func_templates; }
        const std::unordered_set<std::string>& get_instantiated_generics() const { return instantiated_generics; }
        const std::unordered_map<std::string, std::unordered_map<std::string, std::int64_t>>& get_enum_definitions() const { return enum_definitions; }
        const std::vector<std::string>& get_imported_modules() const { return imported_modules; }

    public:
        explicit parser(const std::vector<token_t>& stream, const std::string& source_file_path = "", const std::string& source = "");

        std::unique_ptr<cst_root> parse();

        std::unordered_map<std::string, cst*> get_custom_type_map() const;

        state get_state() const { return parser_state; }
        std::size_t get_error_count() const { return error_count; }
    };
} // namespace occult
