#pragma once
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "../parser/cst.hpp"

/*
    todo:
    unused variables
    tracking return type + missing returns
    unreachable code
    dead assignments
    array bounds
    maybe some pointer stuff as well
*/

namespace occult {
    struct lint_error {
        enum class severity : std::uint8_t { warning, error } level;
        std::string message;
        std::string function; // enclosing function, empty at top level
        const std::string* file = nullptr; // position, from the CST node it was found in (line 0 = unknown)
        std::uint32_t line = 0;
        std::uint32_t column = 0;
        lint_error(std::string msg, severity s = severity::error) : level(s), message(std::move(msg)) {}
    };

    // a name the linter resolved, for editors: a declaration (decl == node) or a use pointing at one
    struct index_entry {
        const cst* node;
        const cst* decl;
        std::string kind; // declarations: local, param, global, function, struct, field
        std::string type;
    };

    class linter {
        cst_root* root;
        bool debug;

        std::vector<std::unordered_map<std::string, std::string>> scope_stack;
        std::unordered_set<std::string> known_functions;
        std::unordered_map<std::string, std::string> fnptr_vars; // variable -> fn-pointer signature
        std::unordered_map<std::string, std::string> function_return_types;
        std::unordered_map<std::string, int> function_param_counts;     // -1 = variadic minimum count stored separately
        std::unordered_map<std::string, std::vector<std::string>> function_param_types;
        std::string current_return_type;
        std::unordered_map<std::string, int> function_min_param_counts; // minimum required args for variadic functions
        std::vector<lint_error> errors;
        std::unordered_set<std::string> known_enum_types;
        std::unordered_set<std::string> const_variables;

        std::vector<index_entry> index;
        std::vector<std::unordered_map<std::string, const cst*>> decl_stack; // parallels scope_stack
        std::unordered_map<std::string, const cst*> function_decls;          // name -> its identifier node
        std::unordered_map<std::string, cst*> struct_decls;                  // name -> struct definition node

        void push_scope();
        void pop_scope();

        bool declare_var(const std::string& name, const std::string& type, const cst* at = nullptr, const char* kind = "local");
        void index_declarations();
        void note_use(const cst* id);
        void note_members(cst* access);
        void note_method(cst* call);
        const cst* find_field(const std::string& type, const std::string& name, std::string& field_type);
        std::pair<cst*, std::string> method_of(cst* call);
        std::string type_of(cst* n);

        // Returns true if name is visible in any active scope frame
        bool is_declared(const std::string& name) const;

        // returns the declared type of name, or "" if not found
        std::string lookup_type(const std::string& name) const;

        void collect_functions();
        void lint_expr(cst* node);
        void lint_expr_inner(cst* node);
        void place_errors(std::size_t from, const cst* node);
        void lint_block(cst_block* block_node);
        void lint_function(cst_function* func_node);

        std::string infer_type_rpn(const std::vector<cst*>& nodes);

        bool types_compatible(const std::string& a, const std::string& b) const;
        bool assignable(const std::string& to, const std::string& from) const;

        static std::string type_name_of(cst* node);
        static std::string keyword_to_type_name(const std::string& kw);
        static bool is_type_node(cst_type t);

        void check_assignment_type(const std::string& var, const std::string& decl_type, const std::string& rhs_type);

    public:
        explicit linter(cst_root* root, bool debug = false) : root(root), debug(debug) {}

        bool analyze();

        const std::vector<lint_error>& get_errors() const { return errors; }
        const std::vector<index_entry>& get_index() const { return index; }
    };

} // namespace occult
