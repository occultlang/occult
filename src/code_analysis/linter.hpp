#pragma once
#include <optional>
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
        std::string origin; // "path:line" of the enclosing statement, a fallback when line is 0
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
        std::unordered_set<std::string> extern_function_names;
        std::unordered_map<std::string, std::string> fnptr_vars; // variable -> fn-pointer signature
        std::unordered_map<std::string, std::string> function_return_types;
        std::unordered_map<std::string, int> function_param_counts;     // -1 = variadic minimum count stored separately
        std::unordered_map<std::string, std::vector<std::string>> function_param_types;
        std::string current_return_type;
        std::unordered_map<std::string, int> function_min_param_counts; // minimum required args for variadic functions
        std::vector<std::string> duplicate_definitions;   // names seen twice, reported as one summary
        std::vector<lint_error> errors;
        std::unordered_set<std::string> known_enum_types;
        std::unordered_set<std::string> const_variables;

        std::unordered_set<std::string> function_labels;
        static void collect_labels(cst* node, std::unordered_set<std::string>& labels);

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
        std::string method_key(cst* call);
        void check_arg(cst* arg, const std::string& param, std::size_t number, const std::string& callee);
        void check_method_args(cst* call, const std::string& key, const std::string& name);
        std::string type_of(cst* n);

        // Returns true if name is visible in any active scope frame
        bool is_declared(const std::string& name) const;

        // returns the declared type of name, or "" if not found
        std::string lookup_type(const std::string& name) const;

        void collect_functions();

        std::optional<std::string> known_function_name(const std::string& name) const;
        void lint_expr(cst* node);
        void lint_expr_inner(cst* node);
        void place_errors(std::size_t from, const cst* node);
        void lint_block(cst_block* block_node);

        void lint_stmt(cst* c);
        void lint_condition(const std::vector<cst*>& cond);
        void lint_children(cst* n);

        void lint_function(cst_function* func_node);

        // Record a message, with `location` (the enclosing node stamped with
        // an origin) appended when there is one.
        void report(const std::string& msg, lint_error::severity sev = lint_error::severity::error);
        std::string location;

        std::string infer_type_rpn(const std::vector<cst*>& nodes);

        bool types_compatible(const std::string& a, const std::string& b) const;
        bool assignable(const std::string& to, const std::string& from) const;

        static std::string type_name_of(cst* node);
        static std::string keyword_to_type_name(const std::string& kw);
        static bool is_type_node(cst_type t);

        void check_assignment_type(const std::string& var, const std::string& decl_type, const std::string& rhs_type);

        void check_array_initializer_count(cst* array_node);
        static std::string array_name_of(cst* array_node);

        void check_printf_format(const std::string& key, cst* call_node);

    public:
        explicit linter(cst_root* root, bool debug = false) : root(root), debug(debug) {}

        bool analyze();

        const std::vector<lint_error>& get_errors() const { return errors; }
        const std::vector<index_entry>& get_index() const { return index; }
    };

} // namespace occult
