#include "linter.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <iostream>
#include <optional>
#include "../util/color_defs.hpp"

namespace occult {
    static std::vector<cst*> to_raw(const std::vector<std::unique_ptr<cst>>& v);

    void linter::push_scope() {
        scope_stack.emplace_back();
        decl_stack.emplace_back();
    }

    void linter::pop_scope() {
        if (!scope_stack.empty()) {
            scope_stack.pop_back();
            decl_stack.pop_back();
        }
    }

    void linter::report(const std::string& msg, lint_error::severity sev) {
        errors.emplace_back(msg, sev);
        errors.back().origin = location; // printed only when no position gets attached
    }

    bool linter::declare_var(const std::string& name, const std::string& type, const cst* at, const char* kind) {
        if (scope_stack.empty())
            return false;
        auto& top = scope_stack.back();
        if (top.count(name)) {
            if (name.rfind("__occult_", 0) == 0) {
                top[name] = type;
                return true;
            }
            report("Variable '" + name + "' redeclared in the same scope");
            return false;
        }
        top[name] = type;
        decl_stack.back()[name] = at;
        if (at) {
            index.push_back({at, at, kind, type});
        }
        if (debug) {
            std::cout << CYAN << "[LINTER] Declared '" << name << "' : " << type << RESET << "\n";
        }
        return true;
    }

    // functions, structs and their fields, recorded up front so uses anywhere can point at them
    void linter::index_declarations() {
        for (const auto& c : root->get_children()) {
            if (c->get_children().empty() || c->get_children().front()->get_type() != cst_type::identifier) {
                continue;
            }
            const cst* name = c->get_children().front().get();
            if (c->get_type() == cst_type::function) {
                function_decls.emplace(name->content, name);
                index.push_back({name, name, "function", function_return_types.count(name->content) ? function_return_types[name->content] : ""});
            }
            else if (c->get_type() == cst_type::structure && name->content == c->content) { // a definition, not a variable of struct type
                struct_decls.emplace(c->content, c.get());
                index.push_back({name, name, "struct", c->content});
                std::function<void(cst*)> fields = [&](cst* group) {
                    for (const auto& f : group->get_children()) {
                        if (f.get() == name) {
                            continue;
                        }
                        if (!f->get_children().empty() && f->get_children().front()->get_type() == cst_type::identifier) {
                            index.push_back({f->get_children().front().get(), f->get_children().front().get(), "field", type_name_of(f.get())});
                        }
                        else {
                            fields(f.get()); // a union group: its fields belong to the struct
                        }
                    }
                };
                fields(c.get());
            }
        }
        // every place a struct is named as a type: locals, params, fields, globals, return types.
        // the parser puts those nodes at the type name
        std::function<void(cst*)> type_uses = [&](cst* n) {
            if (n->get_type() == cst_type::structure && n->line != 0) {
                if (const auto s = struct_decls.find(n->content); s != struct_decls.end() && s->second != n) {
                    index.push_back({n, s->second->get_children().front().get(), "", ""});
                }
            }
            for (const auto& k : n->get_children()) {
                type_uses(k.get());
            }
        };
        type_uses(root);
    }

    static std::string struct_name(std::string t) {
        while (!t.empty() && (t.back() == '*' || t.back() == ']' || t.back() == '[')) {
            t.pop_back();
        }
        return t;
    }

    // field `name` of struct `type` (union groups included), or null; its type goes to field_type
    const cst* linter::find_field(const std::string& type, const std::string& name, std::string& field_type) {
        const auto s = struct_decls.find(struct_name(type));
        if (s == struct_decls.end()) {
            return nullptr;
        }
        const cst* field = nullptr;
        std::function<void(cst*)> find = [&](cst* group) {
            for (const auto& f : group->get_children()) {
                if (field || (f.get() == group->get_children().front().get() && group == s->second)) {
                    continue;
                }
                if (!f->get_children().empty() && f->get_children().front()->get_type() == cst_type::identifier) {
                    if (f->get_children().front()->content == name) {
                        field = f->get_children().front().get();
                        field_type = type_name_of(f.get());
                    }
                }
                else {
                    find(f.get());
                }
            }
        };
        find(s->second);
        return field;
    }

    // the method a call invokes: `x.m(...)` (the parser rewrites it to `.m(x, ...)`) or
    // `<expr>.m(...)`. returns the method-name node and `Type::m`
    std::pair<cst*, std::string> linter::method_of(cst* call) {
        const auto& kids = call->get_children();
        if (kids.empty()) {
            return {};
        }
        cst* first = kids.front().get();
        if (first->get_type() == cst_type::identifier && first->content.starts_with('.') && kids.size() > 1 && kids[1]->get_type() == cst_type::functionargument) {
            const auto& self = kids[1]->get_children();
            std::string recv = self.size() == 1 ? type_of(self.front().get()) : "";
            if (recv.empty()) {
                recv = struct_name(infer_type_rpn(to_raw(self))); // "abc".m(), (a + b).m()
            }
            return {first, recv + "::" + first->content.substr(1)};
        }
        if (first->get_type() == cst_type::memberaccess) {
            const auto& m = first->get_children();
            if (m.size() < 2 || m.back()->get_type() != cst_type::identifier) {
                return {};
            }
            std::string type = type_of(m.front().get());
            for (std::size_t i = 1; i + 1 < m.size(); ++i) {
                if (m[i]->get_type() != cst_type::identifier || !find_field(type, m[i]->content, type)) {
                    return {};
                }
            }
            return {m.back().get(), struct_name(type) + "::" + m.back()->content};
        }
        return {};
    }

    // the function a method call runs, as the function tables name it
    // (`Vector_string::push`, `std::string::trim`), or "" when unknown
    std::string linter::method_key(cst* call) {
        const std::string q = method_of(call).second;
        const auto cut = q.rfind("::");
        if (cut == std::string::npos || cut == 0) {
            return "";
        }
        std::string recv = q.substr(0, cut);
        if (recv == "str" || recv == "<str>") {
            recv = "string";
        }
        const std::string want = recv + "::" + q.substr(cut + 2);
        if (function_return_types.contains(want)) {
            return want;
        }
        // declared in a module: `std::string::trim`
        std::string found;
        for (const auto& [name, type] : function_return_types) {
            if (name.size() > want.size() && name.ends_with("::" + want)) {
                if (!found.empty()) {
                    return ""; // more than one: leave it to the code generator
                }
                found = name;
            }
        }
        return found;
    }

    // argument `arg` against parameter type `param` (empty: a reference, anything goes)
    void linter::check_arg(cst* arg, const std::string& param, std::size_t number, const std::string& callee) {
        // `@x` for a `T@` parameter passes x itself; for a `T*` one, its address
        const bool by_ref = std::any_of(arg->get_children().begin(), arg->get_children().end(), [](const auto& n) { return n->get_type() == cst_type::reference; });
        if (by_ref && !param.ends_with('*')) {
            return;
        }
        const auto t = infer_type_rpn(to_raw(arg->get_children()));
        // a struct goes to a by-value parameter by its address, so a pointer to one does too
        if (struct_decls.contains(param) && t == param + "*") {
            return;
        }
        if (!assignable(param, t)) {
            report("Type mismatch: cannot pass '" + t + "' as argument " + std::to_string(number) + " of '" + callee + "' (expects '" + param + "')");
        }
    }

    // a method call's arguments after the receiver, once `key` names the method
    void linter::check_method_args(cst* call, const std::string& key, const std::string& name) {
        const auto count = function_param_counts.find(key);
        const auto types = function_param_types.find(key);
        if (count == function_param_counts.end() || types == function_param_types.end() || count->second < 1) {
            return; // unknown, or variadic
        }
        std::vector<cst*> args;
        for (std::size_t i = 1; i < call->get_children().size(); ++i) {
            if (call->get_children()[i]->get_type() == cst_type::functionargument) {
                args.push_back(call->get_children()[i].get());
            }
        }
        if (args.size() != static_cast<std::size_t>(count->second)) {
            report("Method '" + name + "' expects " + std::to_string(count->second - 1) + " arguments, but " + std::to_string(int(args.size()) - 1) + " were provided");
            return;
        }
        // `for T x in v`: the hidden `__it_N.next(@x)` checks the loop variable
        const auto& self = args.front()->get_children();
        if (name == "next" && self.size() == 1 && self.front()->content.starts_with("__it_") && args.size() == 2 && types->second.size() == 2) {
            const std::string want = types->second[1], got = infer_type_rpn(to_raw(args[1]->get_children()));
            if (want.ends_with('*') && !assignable(want, got)) {
                auto shown = [](std::string t) {
                    if (t.ends_with('*')) t.pop_back();
                    return t == "str" ? std::string("string") : t;
                };
                report("for ... in: the loop variable is '" + shown(got) + "', but the elements are '" + shown(want) + "'");
            }
            return;
        }
        for (std::size_t j = 1; j < args.size() && j < types->second.size(); ++j) {
            check_arg(args[j], types->second[j], j, name);
        }
    }

    // the struct an expression evaluates to, or "": enough to follow `a.b().c` for the index
    std::string linter::type_of(cst* n) {
        switch (n->get_type()) {
        case cst_type::identifier:
            return struct_name(lookup_type(n->content));
        case cst_type::functioncall:
            {
                auto q = method_key(n);
                if (q.empty()) {
                    q = method_of(n).second;
                }
                if (q.empty() && !n->get_children().empty() && n->get_children().front()->get_type() == cst_type::identifier) {
                    q = n->get_children().front()->content;
                }
                const auto r = function_return_types.find(q);
                return r == function_return_types.end() ? "" : struct_name(r->second);
            }
        case cst_type::memberaccess:
            {
                const auto& m = n->get_children();
                if (m.empty()) {
                    return "";
                }
                std::string type = type_of(m.front().get());
                for (std::size_t i = 1; i < m.size() && m[i]->get_type() == cst_type::identifier; ++i) {
                    if (!find_field(type, m[i]->content, type)) {
                        return "";
                    }
                }
                return struct_name(type);
            }
        default:
            return "";
        }
    }

    void linter::note_method(cst* call) {
        const auto [name, qualified] = method_of(call);
        if (!name || name->line == 0) {
            return;
        }
        if (const auto f = function_decls.find(qualified); f != function_decls.end()) {
            index.push_back({name, f->second, "", ""});
        }
    }

    void linter::note_use(const cst* id) {
        if (!id || id->line == 0) {
            return;
        }
        for (auto it = decl_stack.rbegin(); it != decl_stack.rend(); ++it) {
            if (auto f = it->find(id->content); f != it->end()) {
                if (f->second) {
                    index.push_back({id, f->second, "", ""});
                }
                return;
            }
        }
        if (auto f = function_decls.find(id->content); f != function_decls.end()) {
            index.push_back({id, f->second, "", ""});
        }
    }

    // `a.b.c` or `f().b.c`: each name after the base is a field of the previous one's struct
    void linter::note_members(cst* access) {
        const auto& kids = access->get_children();
        if (kids.empty()) {
            return;
        }
        if (kids.front()->get_type() == cst_type::identifier) {
            note_use(kids.front().get());
        }
        std::string type = type_of(kids.front().get());
        for (std::size_t i = 1; i < kids.size() && kids[i]->get_type() == cst_type::identifier; ++i) {
            const cst* field = find_field(type, kids[i]->content, type);
            if (!field) {
                return;
            }
            if (kids[i]->line != 0) {
                index.push_back({kids[i].get(), field, "", ""});
            }
        }
    }

    bool linter::is_declared(const std::string& name) const {
        for (auto it = scope_stack.rbegin(); it != scope_stack.rend(); ++it) {
            if (it->count(name))
                return true;
        }
        return false;
    }

    std::string linter::lookup_type(const std::string& name) const {
        for (auto it = scope_stack.rbegin(); it != scope_stack.rend(); ++it) {
            if (auto f = it->find(name); f != it->end()) {
                return f->second;
            }
        }
        return "";
    }

    std::string linter::type_name_of(cst* node) {
        std::string base;
        switch (node->get_type()) {
        case cst_type::int8_datatype:
            base = "int8";
            break;
        case cst_type::int16_datatype:
            base = "int16";
            break;
        case cst_type::int32_datatype:
            base = "int32";
            break;
        case cst_type::int64_datatype:
            base = "int64";
            break;
        case cst_type::uint8_datatype:
            base = "uint8";
            break;
        case cst_type::uint16_datatype:
            base = "uint16";
            break;
        case cst_type::uint32_datatype:
            base = "uint32";
            break;
        case cst_type::uint64_datatype:
            base = "uint64";
            break;
        case cst_type::float32_datatype:
            base = "float32";
            break;
        case cst_type::float64_datatype:
            base = "float64";
            break;
        case cst_type::string_datatype:
            base = "str";
            break;
        case cst_type::bool_datatype:
            base = "bool";
            break;
        default:
            base = node->content;
            break;
        }
        if (node->is_char) {
            base = "char";
        }
        base.append(node->num_pointers, '*');
        return base;
    }

    std::string linter::keyword_to_type_name(const std::string& kw) {
        static const std::unordered_map<std::string, std::string> map = {
            {"i8", "int8"},    {"char", "char"}, {"i16", "int16"},   {"i32", "int32"},   {"i64", "int64"}, {"u8", "uint8"},   {"u16", "uint16"},
            {"u32", "uint32"}, {"u64", "uint64"}, {"f32", "float32"}, {"f64", "float64"}, {"bool", "bool"}, {"string", "str"},
        };
        auto it = map.find(kw);
        return (it != map.end()) ? it->second : kw;
    }

    bool linter::is_type_node(cst_type t) {
        switch (t) {
        case cst_type::int8_datatype:
        case cst_type::int16_datatype:
        case cst_type::int32_datatype:
        case cst_type::int64_datatype:
        case cst_type::uint8_datatype:
        case cst_type::uint16_datatype:
        case cst_type::uint32_datatype:
        case cst_type::uint64_datatype:
        case cst_type::float32_datatype:
        case cst_type::float64_datatype:
        case cst_type::string_datatype:
        case cst_type::bool_datatype:
            return true;
        default:
            return false;
        }
    }

    bool linter::types_compatible(const std::string& a, const std::string& b) const {
        if (a.empty() || b.empty() || a == b)
            return true;

        static const std::unordered_set<std::string> all_numeric = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float32", "float64", "bool"};
        static const std::unordered_set<std::string> float_types = {"float32", "float64"};
        static const std::unordered_set<std::string> int_types = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64"};
        auto is_ptr = [](const std::string& s) { return !s.empty() && s.back() == '*'; };

        // a lone literal 0 is the null pointer (a string is a pointer too), otherwise
        // it is a plain number
        if (a == "<null>")
            return is_ptr(b) || b == "str" || types_compatible("<number>", b);
        if (b == "<null>")
            return is_ptr(a) || a == "str" || types_compatible(a, "<number>");

        // a string is bytes: it goes where C takes a char*
        static const std::unordered_set<std::string> byte_ptrs = {"uint8*", "int8*", "char*"};
        if ((a == "str" || a == "<str>") && byte_ptrs.count(b))
            return true;
        if ((b == "str" || b == "<str>") && byte_ptrs.count(a))
            return true;

        // Pointers, int64 and uint64 share one 8-byte slot, so they assign to each other
        if (is_ptr(a) || is_ptr(b))
            return a == "uint64" || b == "uint64" || a == "int64" || b == "int64";

        if (a == "char" || b == "char") {
            const std::string& other = (a == "char") ? b : a;
            return other == "char" || int_types.count(other) > 0 || other == "<number>";
        }

        if (a == "<number>" && all_numeric.count(b))
            return true;
        if (b == "<number>" && all_numeric.count(a))
            return true;

        if (a == "<float>" && float_types.count(b))
            return true;
        if (b == "<float>" && float_types.count(a))
            return true;

        // a string literal is a string: it doesn't stand in for a number
        if (a == "<str>" && b == "str")
            return true;
        if (b == "<str>" && a == "str")
            return true;

        if (a == "str" && int_types.count(b))
            return true;
        if (b == "str" && int_types.count(a))
            return true;

        if (known_enum_types.count(a) && (b == "<number>" || int_types.count(b)))
            return true;
        if (known_enum_types.count(b) && (a == "<number>" || int_types.count(a)))
            return true;
        if (known_enum_types.count(a) && known_enum_types.count(b))
            return true;

        // integer types stay mutually compatible (implicit widening/narrowing)
        return int_types.count(a) && int_types.count(b);
    }

    std::string linter::infer_type_rpn(const std::vector<cst*>& nodes) {
        std::vector<std::string> stk;
        std::vector<bool> is_zero; // parallel stack tracking literal-zero values

        for (std::size_t i = 0; i < nodes.size(); ++i) {
            cst* node = nodes[i];
            if (!node)
                continue;

            switch (node->get_type()) {
            case cst_type::number_literal:
                stk.push_back("<number>");
                is_zero.push_back(node->content == "0");
                break;
            case cst_type::float_literal:
                stk.push_back("<float>");
                {
                    // detect zero-valued float literals (0.0, 0., .0, 0e0, etc.)
                    bool fzero = false;
                    try {
                        fzero = std::stod(node->content) == 0.0;
                    }
                    catch (...) {
                    }
                    is_zero.push_back(fzero);
                }
                break;
            case cst_type::stringliteral:
                stk.push_back("<str>");
                is_zero.push_back(false);
                break;
            case cst_type::charliteral:
                stk.push_back("char");
                is_zero.push_back(false);
                break;

            case cst_type::identifier:
                stk.push_back(lookup_type(node->content));
                is_zero.push_back(false);
                break;

            case cst_type::reference:
                {
                    int count = 0;
                    try {
                        count = std::stoi(node->content);
                    }
                    catch (...) {
                    }
                    if (i + 1 < nodes.size()) {
                        ++i;
                        cst* next = nodes[i];
                        if (next && next->get_type() == cst_type::identifier) {
                            std::string t = lookup_type(next->content);
                            if (!t.empty())
                                t.append(count, '*');
                            stk.push_back(t);
                        }
                        else {
                            stk.push_back("");
                        }
                    }
                    else {
                        stk.push_back("");
                    }
                    is_zero.push_back(false);
                    break;
                }

            case cst_type::dereference:
                {
                    int count = 0;
                    try {
                        count = std::stoi(node->content);
                    }
                    catch (...) {
                    }
                    if (!stk.empty()) {
                        std::string t = stk.back();
                        stk.pop_back();
                        is_zero.pop_back();
                        if (t == "str" || t == "<str>") {
                            t = "char"; // $(s + i): a byte of the string
                        }
                        for (int j = 0; j < count && !t.empty() && t.back() == '*'; ++j) {
                            t.pop_back();
                        }
                        stk.push_back(t);
                    }
                    else {
                        stk.push_back("");
                    }
                    is_zero.push_back(false);
                    break;
                }

            case cst_type::sizeof_expr:
                stk.push_back("uint64");
                is_zero.push_back(false);
                break;

            case cst_type::cast_to_datatype:
                {
                    std::string t = keyword_to_type_name(node->content);
                    for (std::size_t p = 0; p < node->num_pointers; p++) {
                        t += "*";
                    }
                    stk.push_back(t);
                    is_zero.push_back(false);
                }
                break;

            case cst_type::functioncall:
                {
                    std::string ret_type;
                    if (!node->get_children().empty()) {
                        const auto& first = node->get_children().front();
                        if (first->get_type() == cst_type::identifier && first->content.starts_with('.')) {
                            // a method: its return type, once the receiver's type is known
                            if (const auto key = method_key(node); !key.empty()) {
                                ret_type = function_return_types[key];
                            }
                        }
                        else if (first->get_type() == cst_type::identifier) {
                            auto it = function_return_types.find(first->content);
                            if (it != function_return_types.end()) {
                                ret_type = it->second;
                            }
                        }
                    }
                    stk.push_back(ret_type);
                    is_zero.push_back(false);
                    break;
                }
            case cst_type::memberaccess:
                stk.push_back("");
                is_zero.push_back(false);
                break;

            case cst_type::arrayaccess:
                {
                    std::string elem;
                    if (!node->get_children().empty()) {
                        const auto& base = node->get_children().front();
                        if (base && base->get_type() == cst_type::identifier) {
                            std::string t = lookup_type(base->content);
                            if (t.size() >= 2 && t.substr(t.size() - 2) == "[]") {
                                elem = t.substr(0, t.size() - 2);
                            }
                        }
                    }
                    stk.push_back(elem);
                    is_zero.push_back(false);
                    break;
                }

            case cst_type::add_operator:
            case cst_type::subtract_operator:
            case cst_type::multiply_operator:
            case cst_type::division_operator:
            case cst_type::modulo_operator:
            case cst_type::bitwise_and:
            case cst_type::bitwise_or:
            case cst_type::xor_operator:
            case cst_type::bitwise_lshift:
            case cst_type::bitwise_rshift:
                {
                    if (stk.size() >= 2) {
                        std::string rhs = stk.back();
                        stk.pop_back();
                        bool rhs_zero = is_zero.back();
                        is_zero.pop_back();
                        std::string lhs = stk.back();
                        stk.pop_back();
                        is_zero.pop_back();

                        if (rhs_zero && (node->get_type() == cst_type::division_operator || node->get_type() == cst_type::modulo_operator)) {
                            report("Division by zero", lint_error::severity::warning);
                        }

                        if (lhs.empty() || rhs.empty()) {
                            stk.push_back("");
                        }
                        else if (lhs == "<number>" || lhs == "<float>") {
                            stk.push_back(rhs);
                        }
                        else if (rhs == "<number>" || rhs == "<float>") {
                            stk.push_back(lhs);
                        }
                        else {
                            stk.push_back(lhs);
                        }
                    }
                    else {
                        stk.push_back("");
                    }
                    is_zero.push_back(false);
                    break;
                }

            case cst_type::equals_operator:
            case cst_type::not_equals_operator:
            case cst_type::greater_than_operator:
            case cst_type::less_than_operator:
            case cst_type::greater_than_or_equal_operator:
            case cst_type::less_than_or_equal_operator:
                {
                    if (stk.size() >= 2) {
                        std::string rhs = stk.back();
                        stk.pop_back();
                        const bool rhs_null = is_zero.back();
                        is_zero.pop_back();
                        std::string lhs = stk.back();
                        stk.pop_back();
                        const bool lhs_null = is_zero.back();
                        is_zero.pop_back();
                        if (rhs_null && (lhs.ends_with('*') || lhs == "str"))
                            rhs = "<null>";
                        if (lhs_null && (rhs.ends_with('*') || rhs == "str"))
                            lhs = "<null>";
                        if (!types_compatible(lhs, rhs)) {
                            report("Type mismatch in comparison: cannot compare '" + lhs + "' with '" + rhs + "'");
                        }
                    }
                    stk.push_back("bool");
                    is_zero.push_back(false);
                    break;
                }

            case cst_type::and_operator:
            case cst_type::or_operator:
                if (stk.size() >= 2) {
                    stk.pop_back();
                    stk.pop_back();
                    is_zero.pop_back();
                    is_zero.pop_back();
                }
                stk.push_back("bool");
                is_zero.push_back(false);
                break;

            case cst_type::unary_minus_operator:
            case cst_type::unary_plus_operator:
            case cst_type::unary_bitwise_not:
                break;
            case cst_type::unary_not_operator:
                if (!stk.empty()) {
                    stk.pop_back();
                    is_zero.pop_back();
                }
                stk.push_back("bool");
                is_zero.push_back(false);
                break;

            case cst_type::expr_end:
            case cst_type::expr_start:
                break;

            default:
                stk.push_back("");
                is_zero.push_back(false);
                break;
            }
        }
        std::size_t real = 0;
        cst* only = nullptr;
        for (cst* n : nodes) {
            if (n && n->get_type() != cst_type::expr_start && n->get_type() != cst_type::expr_end) {
                ++real;
                only = n;
            }
        }
        if (real == 1 && only->get_type() == cst_type::number_literal && only->content == "0")
            return "<null>";
        return stk.empty() ? "" : stk.back();
    }

    std::optional<std::string> linter::known_function_name(const std::string& name) const {
        if (known_functions.contains(name)) {
            return name;
        }

        const auto sep = name.find("::");
        if (sep != std::string::npos) {
            const std::string stripped = name.substr(sep + 2);   // "::" is two wide
            if (known_functions.contains(stripped)) {
                return stripped;
            }
        }

        return std::nullopt;
    }
    void linter::collect_functions() {
        // register compiler built-in functions
        static const char* builtins[] = {
            "print_string", "print_integer", "print_newline", "print_char", "alloc", "del", "__bitcast_f64", "__bitcast_i64", "__bitcast_f32", "__bitcast_i32",
        };
        for (const auto* name : builtins) {
            known_functions.insert(name);
        }

        // built-in return types (alloc/del have context-dependent return types)
        function_return_types["__bitcast_f64"] = "float64";
        function_return_types["__bitcast_i64"] = "int64";
        function_return_types["__bitcast_f32"] = "float32";
        function_return_types["__bitcast_i32"] = "int32";

        // built-in parameter counts
        function_param_counts["print_string"] = 1;
        function_param_counts["print_integer"] = 1;
        function_param_counts["print_newline"] = 0;
        function_param_counts["print_char"] = 1;
        function_param_counts["alloc"] = 1;
        function_param_counts["del"] = 1;
        function_param_counts["__bitcast_f64"] = 1;
        function_param_counts["__bitcast_i64"] = 1;
        function_param_counts["__bitcast_f32"] = 1;
        function_param_counts["__bitcast_i32"] = 1;
        function_param_counts["printf"] = -1;
        function_min_param_counts["printf"] = 1;

        // the same definition reached twice (a file included along two paths)
        // is not a second definition
        std::unordered_map<std::string, const cst*> first_definition;
        auto same_place = [](const cst* a, const cst* b) {
            if (!a || !b || a->line == 0 || a->line != b->line || !a->file || !b->file) {
                return false;
            }
            std::error_code ec1, ec2;
            return *a->file == *b->file || std::filesystem::weakly_canonical(*a->file, ec1) == std::filesystem::weakly_canonical(*b->file, ec2);
        };

        for (const auto& c : root->get_children()) {
            if (c->get_type() == cst_type::enumeration) {
                known_enum_types.insert(c->content);
                continue;
            }
            if (c->get_type() == cst_type::moduledecl || c->get_type() == cst_type::importdecl) {
                continue;
            }
            if (c->get_type() == cst_type::function) {
                std::string func_name;
                std::string return_type;
                bool is_external = false;

                for (const auto& child : c->get_children()) {
                    if (child->get_type() == cst_type::func_is_external)
                        is_external = true;
                    if (func_name.empty()) {
                        if (child->get_type() == cst_type::identifier) {
                            func_name = child->content;
                            if (known_functions.insert(func_name).second) {
                                first_definition[func_name] = c.get();
                            }
                            else if (!same_place(first_definition[func_name], c.get())) {
                                duplicate_definitions.push_back(func_name);
                            }
                        }
                        continue;
                    }
                    if (child->get_type() == cst_type::functionarguments) {
                        int real_param_count = 0;
                        bool is_variadic = false;
                        for (const auto& arg : child->get_children()) {
                            if (arg->get_type() == cst_type::variadic) {
                                is_variadic = true;
                                break;
                            }
                            // skip synthetic variadic parameters (prefixed with "__va")
                            static constexpr const char* VARIADIC_PARAM_PREFIX = "__va";
                            bool is_synthetic = false;
                            for (const auto& id : arg->get_children()) {
                                if (id->get_type() == cst_type::identifier && id->content.size() >= 4 && id->content.compare(0, 4, VARIADIC_PARAM_PREFIX) == 0) {
                                    is_synthetic = true;
                                    break;
                                }
                            }
                            if (is_synthetic) {
                                is_variadic = true;
                                break;
                            }
                            real_param_count++;
                            function_param_types[func_name].push_back(arg->is_reference ? "" : type_name_of(arg.get()));
                        }
                        if (is_variadic) {
                            function_param_counts[func_name] = -1;
                            function_min_param_counts[func_name] = real_param_count;
                        }
                        else {
                            function_param_counts[func_name] = real_param_count;
                        }
                        continue;
                    }
                    if (child->get_type() == cst_type::block) {
                        continue;
                    }
                    if (is_type_node(child->get_type()) || child->get_type() == cst_type::structure) {
                        return_type = type_name_of(child.get());
                    }
                }

                if (!func_name.empty() && is_external)
                    extern_function_names.insert(func_name);

                if (!func_name.empty() && !return_type.empty()) {
                    function_return_types[func_name] = return_type;
                }

                if (debug && !func_name.empty()) {
                    std::cout << CYAN << "[LINTER] Registered function '" << func_name << "'";
                    if (!return_type.empty()) {
                        std::cout << " -> " << return_type;
                    }
                    std::cout << RESET << "\n";
                }
            }
        }

        if (!duplicate_definitions.empty()) {
            report(std::to_string(duplicate_definitions.size()) + " functions are defined more than once; the first body wins (-d shows which)",
                   lint_error::severity::warning);
        }
    }

    // lint errors are created without a position: give each the innermost node that was being linted
    void linter::place_errors(std::size_t from, const cst* node) {
        if (!node || node->line == 0) {
            return;
        }
        for (auto i = from; i < errors.size(); ++i) {
            if (errors[i].line == 0) {
                errors[i].file = node->file;
                errors[i].line = node->line;
                errors[i].column = node->column;
            }
        }
    }

    void linter::lint_expr(cst* node) {
        const auto before = errors.size();
        lint_expr_inner(node);
        place_errors(before, node);
    }

    void linter::lint_expr_inner(cst* node) {
        if (!node)
            return;

        switch (node->get_type()) {
        case cst_type::identifier:
            {
                if (!is_declared(node->content) && !known_function_name(node->content)) {
                    report("Use of undeclared variable '" + node->content + "'");
                }
                note_use(node);
                break;
            }

        case cst_type::functioncall:
            {
                if (!node->get_children().empty()) {
                    const auto& first = node->get_children().front();
                    if (first->get_type() == cst_type::identifier) {
                        const bool is_method_style = !first->content.empty() && first->content.front() == '.';

                        int actual_args = 0;
                        for (std::size_t i = 1; i < node->get_children().size(); ++i) {
                            if (node->get_children().at(i)->get_type() == cst_type::functionargument) {
                                actual_args++;
                            }
                        }

                        if (!is_method_style) {
                            note_use(first.get());
                        }
                        else {
                            note_method(node);
                        }

                        // `.name` is a method call; the IR resolves it from the receiver's type
                        const auto known = is_method_style ? std::optional<std::string>()
                                                           : known_function_name(first->content);

                        if (is_method_style) {
                            // the receiver's type picks the method; when it's known,
                            // check the arguments after the receiver like any call's
                            if (const auto key = method_key(node); !key.empty()) {
                                check_method_args(node, key, first->content.substr(1));
                            }
                        }
                        else if (auto fp = fnptr_vars.find(first->content); fp != fnptr_vars.end() && is_declared(first->content)) {
                            // a function-pointer variable: arity comes from its signature
                            int expected = 0, depth = 0;
                            bool any = false;
                            for (std::size_t j = 3; j < fp->second.size(); j++) {
                                const char ch = fp->second[j];
                                if (ch == '(') depth++;
                                if (ch == ')') { if (depth == 0) break; depth--; }
                                if (ch == ',' && depth == 0) expected++;
                                else any = true;
                            }
                            if (any) expected++;
                            if (actual_args != expected) {
                                report("Function pointer '" + first->content + "' expects " + std::to_string(expected) + " arguments, but " + std::to_string(actual_args) + " were provided");
                            }
                        }
                        else if (!known) {
                            report("Call to undeclared function '" + first->content + "'");
                        }
                        else {
                            const std::string& key = *known;

                            auto pc_it = function_param_counts.find(key);
                            if (pc_it == function_param_counts.end() && first->content != key) {
                                pc_it = function_param_counts.find(first->content);
                            }
                            if (pc_it == function_param_counts.end()) {
                                const auto sep2 = key.find("::");
                                if (sep2 != std::string::npos) {
                                    pc_it = function_param_counts.find(key.substr(sep2 + 2));
                                }
                            }
                            if (pc_it == function_param_counts.end()) {
                                // nothing further is known about this callee
                            }
                            else if (pc_it->second == -1) {
                                auto min_it = function_min_param_counts.find(key);
                                if (min_it == function_min_param_counts.end()) {
                                    min_it = function_min_param_counts.find(pc_it->first);
                                }
                                if (min_it != function_min_param_counts.end() && actual_args < min_it->second) {
                                    report("Function '" + first->content + "' expects at least " + std::to_string(min_it->second) + " arguments, but " + std::to_string(actual_args) + " were provided");
                                }
                                else {
                                    check_printf_format(pc_it->first, node);
                                }
                            }
                            else if (actual_args != pc_it->second) {
                                report("Function '" + first->content + "' expects " + std::to_string(pc_it->second) + " arguments, but " + std::to_string(actual_args) + " were provided");
                            }
                            else if (auto pt = function_param_types.find(key); pt != function_param_types.end() && pt->second.size() == static_cast<std::size_t>(actual_args)) {
                                for (std::size_t j = 0; j < pt->second.size(); ++j) {
                                    const auto& arg = node->get_children().at(j + 1);
                                    if (arg->get_type() != cst_type::functionargument)
                                        continue;
                                    check_arg(arg.get(), pt->second[j], j + 1, first->content);
                                }
                            }
                        }
                    }
                    else if (first->get_type() == cst_type::memberaccess) { // `<expr>.m(...)`
                        lint_expr(first.get());
                        note_method(node);
                    }
                    for (std::size_t i = 1; i < node->get_children().size(); ++i) {
                        lint_expr(node->get_children().at(i).get());
                    }
                }
                break;
            }

        case cst_type::memberaccess:
            {
                if (!node->get_children().empty()) {
                    const auto& base = node->get_children().front();
                    if (base->get_type() == cst_type::identifier) {
                        if (!is_declared(base->content)) {
                            report("Use of undeclared variable '" + base->content + "'");
                        }
                        note_members(node);
                    }
                    else {
                        lint_expr(base.get()); // e.g. f().x
                        note_members(node);
                    }
                    // the field names are identifiers too, but not variables; what follows them
                    // (`p.x = <expr>`) is an ordinary expression
                    for (std::size_t i = 1; i < node->get_children().size(); ++i) {
                        if (node->get_children().at(i)->get_type() != cst_type::identifier) {
                            lint_expr(node->get_children().at(i).get());
                        }
                    }
                }
                break;
            }

        case cst_type::arrayaccess:
            {
                if (!node->get_children().empty()) {
                    const auto& first = node->get_children().front();
                    if (first->get_type() == cst_type::identifier) {
                        if (!is_declared(first->content)) {
                            report("Use of undeclared array '" + first->content + "'");
                        }
                        note_use(first.get());
                    }
                    else {
                        lint_expr(first.get());
                    }
                }
                // check for negative array indices
                for (std::size_t i = 1; i < node->get_children().size(); ++i) {
                    const auto& child = node->get_children().at(i);
                    if (child->get_type() == cst_type::unary_minus_operator) {
                        if (i + 1 < node->get_children().size() && node->get_children().at(i + 1)->get_type() == cst_type::number_literal) {
                            report("Negative array index is not allowed", lint_error::severity::warning);
                        }
                    }
                    lint_expr(child.get());
                }
                break;
            }

        default:
            {
                for (const auto& child : node->get_children()) {
                    lint_expr(child.get());
                }
                break;
            }
        }
    }

    static std::vector<cst*> to_raw(const std::vector<std::unique_ptr<cst>>& v) {
        std::vector<cst*> r;
        r.reserve(v.size());
        for (const auto& p : v)
            r.push_back(p.get());
        return r;
    }

    bool linter::assignable(const std::string& to, const std::string& from) const {
        static const std::unordered_set<std::string> ints = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64"};
        if (to == "char")
            return from == "char";
        // @arr, the address of an array of T, is a pointer to its first T
        if (from.size() > 3 && from.ends_with("[]*") && to == from.substr(0, from.size() - 3) + "*")
            return true;
        return types_compatible(to, from) || (from == "char" && ints.count(to));
    }

    std::string linter::array_name_of(cst* array_node) {
        for (const auto& child : array_node->get_children()) {
            if (!is_type_node(child->get_type()) || child->get_children().empty()) {
                continue;
            }
            const auto& id = child->get_children().front();
            if (id->get_type() == cst_type::identifier) {
                return id->content;
            }
        }
        return "array";
    }

    void linter::check_array_initializer_count(cst* array_node) {
        cst* body = nullptr;
        for (const auto& child : array_node->get_children()) {
            if (child->get_type() == cst_type::arraybody) {
                body = child.get();
            }
        }
        if (body == nullptr) {
            return; // no initializer: nothing to count
        }

        cst* dims = nullptr;
        for (const auto& child : array_node->get_children()) {
            if (child->get_type() == cst_type::dimensions_count) {
                dims = child.get();
            }
        }
        if (dims == nullptr || dims->get_children().size() != 1) {
            return; // only one-dimensional initializers are counted
        }

        std::uint64_t declared = 0;
        try {
            declared = std::stoull(dims->get_children().front()->content);
        }
        catch (...) {
            return;
        }

        const std::size_t given = body->get_children().size();
        if (given > declared) {
            report("Array '" + array_name_of(array_node) + "' is declared with " + std::to_string(declared) +
                       " element" + (declared == 1 ? "" : "s") + " and the initializer gives " + std::to_string(given) +
                       "; the last " + std::to_string(given - declared) + " value" +
                       ((given - declared) == 1 ? " is" : "s are") + " not stored");
        }
    }

    void linter::check_assignment_type(const std::string& var, const std::string& decl_type, const std::string& rhs_type) {
        if (var.starts_with("__occult_err_payload_")) {
            return; // an error's field slots hold numbers and strings alike
        }
        if (!assignable(decl_type, rhs_type)) {
            report("Type mismatch: cannot assign '" + rhs_type + "' to variable '" + var + "' of type '" + decl_type + "'");
        }
    }

    static int printf_format_slot(const std::string& name) {
        if (name == "printf")                       return 0;
        if (name == "fprintf" ||
            name == "sprintf")                      return 1;
        if (name == "snprintf")                     return 2;
        return -1;
    }

    // A conversion in a format string: the letter, and how many `*`s (width,
    // precision) take a number from an argument of their own.
    struct printf_conversion {
        char spec;
        int stars;
    };

    static std::string printf_type_word(const std::string& t) {
        if (t == "<number>") return "a plain number";
        if (t == "<float>")  return "a decimal number";
        if (t == "<str>")    return "a text";
        if (t == "<null>")   return "a nil pointer";
        if (t == "char")     return "a character";
        if (t == "str")      return "a text";
        return "a value of type '" + t + "'";
    }

    static std::string printf_format_echo(const std::string& fmt) {
        static const char* hex = "0123456789abcdef";
        std::string out;
        for (const char ch : fmt) {
            const unsigned char u = static_cast<unsigned char>(ch);
            if (ch == '\n')      out += "\\n";
            else if (ch == '\t') out += "\\t";
            else if (ch == '\r') out += "\\r";
            else if (u < 0x20 || u == 0x7F) {
                out += "\\x";
                out += hex[(u >> 4) & 0xF];
                out += hex[u & 0xF];
            }
            else
                out += ch;
        }
        return out;
    }

    void linter::check_printf_format(const std::string& key, cst* call_node) {
        if (!call_node)
            return;

        // A registered name can carry a module (`std::printf`).  The family is
        // the name after the last `::`.
        std::string name = key;
        if (auto sep = name.rfind("::"); sep != std::string::npos)
            name = name.substr(sep + 2);

        int slot = printf_format_slot(name);
        if (slot < 0 && key == "std::format")
            slot = 0;                     // printf's formatting, into a string
        if (slot < 0)
            return;

        const auto& kids = call_node->get_children();
        std::vector<cst*> args;
        for (std::size_t i = 1; i < kids.size(); ++i) {
            if (kids[i] && kids[i]->get_type() == cst_type::functionargument)
                args.push_back(kids[i].get());
        }
        if (args.size() <= static_cast<std::size_t>(slot))
            return;

        const auto& fmt_arg = args[static_cast<std::size_t>(slot)];
        if (!fmt_arg || fmt_arg->get_children().size() != 1)
            return;
        const auto& lit = fmt_arg->get_children().front();
        if (!lit || lit->get_type() != cst_type::stringliteral)
            return;
        const std::string fmt = lit->content;
        const std::string esc = printf_format_echo(fmt);   // the format, fit to print in a message

        const bool libc_dialect = extern_function_names.count(key) > 0 ||
                                  extern_function_names.count(name) > 0;

        std::vector<printf_conversion> convs;
        std::string problem;
        bool unreadable = false;
        for (std::size_t i = 0; i < fmt.size(); ++i) {
            if (fmt[i] != '%')
                continue;

            std::size_t j = i + 1;
            if (j >= fmt.size()) {
                problem = "the format ends with a '%' that has no conversion after it";
                break;
            }
            if (fmt[j] == '%') {          // "%%" is a literal percent sign
                i = j;
                continue;
            }

            int stars = 0;
            std::string flags;
            while (j < fmt.size() && (fmt[j] == '-' || fmt[j] == '+' || fmt[j] == ' ' ||
                                      fmt[j] == '#' || fmt[j] == '0' || fmt[j] == '\'')) {
                flags.push_back(fmt[j]);
                j++;
            }
            while (j < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[j]))) {
                j++;
            }
            if (j < fmt.size() && fmt[j] == '*') { stars++; j++; }
            if (j < fmt.size() && fmt[j] == '.') {
                j++;
                while (j < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[j])))
                    j++;
                if (j < fmt.size() && fmt[j] == '*') { stars++; j++; }
            }
            while (j < fmt.size() && (fmt[j] == 'h' || fmt[j] == 'l' || fmt[j] == 'L' ||
                                      fmt[j] == 'q' || fmt[j] == 'z' || fmt[j] == 'j' ||
                                      fmt[j] == 't')) {
                j++;
            }

            if (j >= fmt.size()) {
                problem = "the format ends in the middle of a conversion";
                break;
            }

            const char spec = fmt[j];
            static const std::string known = "diuoxXfFeEgGaAcspnm";
            if (known.find(spec) == std::string::npos) {
                problem = "'" + std::string("%") + spec + "' is not a conversion " + name + " knows";
                unreadable = true;
                i = j;
                continue;                 // keep scanning; do not count it
            }
            if (!libc_dialect) {
                static const std::string occ_specs = "diuoxXcspfFeEgG";
                const bool spec_known = occ_specs.find(spec) != std::string::npos;
                const bool flags_allowed = flags.find('\'') == std::string::npos;
                if (!spec_known || !flags_allowed) {
                    report(name + ": \"" + printf_format_echo(fmt.substr(i, j - i + 1)) +
                           "\" is not implemented by the Occult printf, which prints those characters "
                           "as text and takes no argument for them (it knows %d %i %u %o %x %X %c %s %p "
                           "%f %F %e %E %g %G, with C's flags other than `'`, width, precision and length modifiers)");
                    unreadable = true;
                    i = j;
                    continue;             // it consumes nothing, so it is not counted
                }
            }

            if (spec != 'm')              // %m prints strerror(errno): no argument
                convs.push_back({ spec, stars });
            i = j;
        }

        if (!problem.empty())
            report(name + ": " + problem + " in \"" + esc + "\"");

        if (unreadable)
            return;

        std::size_t wanted = 0;
        for (const auto& c : convs)
            wanted += 1 + c.stars;        // each `*` takes a number of its own, before the value

        const std::size_t given = args.size() - static_cast<std::size_t>(slot) - 1;
        if (wanted != given) {
            report(name + ": the format \"" + esc + "\" wants " + std::to_string(wanted) +
                   " argument" + (wanted == 1 ? "" : "s") + ", but " + std::to_string(given) +
                   " " + (given == 1 ? "was" : "were") + " given");
            // Skip the per-argument checks when the count is already wrong.
            return;
        }

        static const std::unordered_set<std::string> narrow_ints =
        { "int8", "int16", "int32", "uint8", "uint16", "uint32" };
        const auto is_float = [](const std::string& t) { return t == "<float>" || t == "float32" || t == "float64"; };
        const auto is_number = [](const std::string& t) { return t == "<number>" || t == "bool" || t == "char" ||
                                                              t == "int8" || t == "int16" || t == "int32" || t == "int64" ||
                                                              t == "uint8" || t == "uint16" || t == "uint32" || t == "uint64"; };
        const auto is_pointer = [](const std::string& t) { return !t.empty() && t.back() == '*'; };
        const auto is_text = [](const std::string& t) { return t == "<str>" || t == "str"; };
        const auto is_address = [&](const std::string& t) {
            return is_pointer(t) || is_text(t) || t == "<null>" ||
                   t == "int64" || t == "uint64";
        };

        auto arg_type = [&](std::size_t index) -> std::string {
            // `index` counts the arguments after the format string, from 0.
            const std::size_t at = static_cast<std::size_t>(slot) + 1 + index;
            if (at >= args.size() || !args[at])
                return "";
            return infer_type_rpn(to_raw(args[at]->get_children()));
        };

        std::size_t k = 0;
        for (const auto& c : convs) {
            for (int s = 0; s < c.stars; ++s) {
                // The width/precision that `*` asks for is an int, always.
                if (const auto t = arg_type(k); !t.empty() && !is_number(t))
                    report(name + ": '*' in \"" + esc + "\" wants a whole number for its width or precision, not " + printf_type_word(t));
                k++;
            }

            const std::string t = arg_type(k);
            k++;
            if (t.empty())
                continue;             // type unknown

            const std::string spec = std::string("%") + c.spec;
            bool bad = false;
            const char* want = "";
            switch (c.spec) {
            case 'd': case 'i':
                want = "a whole number";
                bad = is_float(t) || is_text(t) || is_pointer(t);
                break;
            case 'u': case 'o':
                want = "a whole number";
                bad = is_float(t) || is_text(t) || is_pointer(t);
                break;   // `<null>` is a literal zero, which is a whole number
            case 'x': case 'X':
                want = "a whole number (an address prints as one, which is what %x is for)";
                bad = is_float(t) || is_text(t);
                break;
            case 'c':
                want = "a whole number, printed as one character";
                bad = is_float(t) || is_text(t) || is_pointer(t);
                break;
            case 's':
                want = "a text or a byte address (a plain number is read as an address, and crashes)";
                bad = is_float(t) || t == "char" || t == "<number>" || narrow_ints.count(t);
                break;
            case 'p':
                // `%p` on a string prints its address.
                want = "an address";
                bad = is_float(t) || t == "char" || narrow_ints.count(t);
                break;
            case 'n':
                want = "an address to write a count through";
                bad = is_float(t) || is_text(t) || t == "char" || t == "<number>" || narrow_ints.count(t);
                break;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
                want = "a decimal number (f64 or f32)";
                bad = is_number(t) || is_text(t) || is_address(t);
                break;
            default:
                break;
            }

            if (bad)
                report(name + ": '" + spec + "' wants " + std::string(want) + ", not " + printf_type_word(t) +
                       " (format \"" + esc + "\")");
        }
    }

    void linter::lint_block(cst_block* block_node) {
        push_scope();

        for (const auto& c : block_node->get_children()) {
            const auto before = errors.size();
            lint_stmt(c.get());
            place_errors(before, c.get());
        }

        pop_scope();
    }

    // warn when a condition is a value of a non-bool type with no comparison:
    // `if n` on an integer, not `if done`, `if !s.empty()` or `while true`
    void linter::lint_condition(const std::vector<cst*>& cond) {
        const std::string type = infer_type_rpn(cond);
        if (type.empty() || type == "bool" || type == "<number>") {
            return;
        }
        for (auto* n : cond) {
            switch (n->get_type()) {
            case cst_type::equals_operator:
            case cst_type::not_equals_operator:
            case cst_type::greater_than_operator:
            case cst_type::less_than_operator:
            case cst_type::greater_than_or_equal_operator:
            case cst_type::less_than_or_equal_operator:
                return;
            default:
                break;
            }
        }
        if (!cond.empty()) {
            report("Conditions need a bool or a comparison (==, !=, <, >, <=, >=)", lint_error::severity::warning);
        }
    }

    // lint each child of `n` as a block or an expression
    void linter::lint_children(cst* n) {
        for (const auto& child : n->get_children()) {
            if (child->get_type() == cst_type::block) {
                lint_block(cst::cast_raw<cst_block>(child.get()));
            }
            else {
                lint_expr(child.get());
            }
        }
    }

    void linter::lint_stmt(cst* c) {
        if (!c->origin.empty()) {
            location = c->origin;
        }

        switch (c->get_type()) {

            case cst_type::int8_datatype:
            case cst_type::int16_datatype:
            case cst_type::int32_datatype:
            case cst_type::int64_datatype:
            case cst_type::uint8_datatype:
            case cst_type::uint16_datatype:
            case cst_type::uint32_datatype:
            case cst_type::uint64_datatype:
            case cst_type::float32_datatype:
            case cst_type::float64_datatype:
            case cst_type::string_datatype:
            case cst_type::bool_datatype:
            case cst_type::structure:
                {
                    std::string tname = type_name_of(c);
                    // `__var name = expr;` from a rewrite: the type is the expression's
                    const bool inferred = c->content == "__auto";
                    if (inferred && c->get_children().size() >= 2 && !c->get_children().at(1)->get_children().empty()) {
                        tname = infer_type_rpn(to_raw(c->get_children().at(1)->get_children()));
                    }
                    if (!c->get_children().empty()) {
                        const auto& id_node = c->get_children().front();
                        if (id_node->get_type() == cst_type::identifier) {
                            declare_var(id_node->content, tname, id_node.get());
                            if (!c->fnptr_sig.empty()) {
                                fnptr_vars[id_node->content] = c->fnptr_sig;
                            }
                            if (c->is_const) {
                                const_variables.insert(id_node->content);
                            }
                            if (c->is_const && c->get_children().size() < 2 && c->get_type() != cst_type::structure) {
                                report("const variable '" + id_node->content + "' must be initialized at declaration");
                            }
                        }
                        for (std::size_t i = 1; i < c->get_children().size(); ++i) {
                            lint_expr(c->get_children().at(i).get());
                        }
                        if (c->get_children().size() >= 2 && !inferred) {
                            const auto& assign = c->get_children().at(1);
                            if (assign->get_type() == cst_type::assignment && !assign->get_children().empty()) {
                                check_assignment_type(c->get_children().front()->content, tname, infer_type_rpn(to_raw(assign->get_children())));
                            }
                        }
                    }
                    break;
                }

            case cst_type::enumeration:
                {
                    break;
                }

            case cst_type::moduledecl:
            case cst_type::importdecl:
                {
                    break;
                }

            case cst_type::array:
                {
                    if (!c->get_children().empty()) {
                        auto& type_node = c->get_children().front();
                        if (!type_node->get_children().empty()) {
                            const auto& id_node = type_node->get_children().front();
                            if (id_node->get_type() == cst_type::identifier) {
                                declare_var(id_node->content, type_name_of(type_node.get()) + "[]", id_node.get());
                            }
                        }
                        for (std::size_t i = 1; i < c->get_children().size(); ++i) {
                            lint_expr(c->get_children().at(i).get());
                        }
                        check_array_initializer_count(c);
                    }
                    break;
                }

            case cst_type::identifier:
                {
                    if (!is_declared(c->content)) {
                        report("Assignment to undeclared variable '" + c->content + "'");
                    }
                    if (const_variables.count(c->content)) {
                        report("Cannot reassign to const variable '" + c->content + "'");
                    }
                    note_use(c);
                    for (const auto& child : c->get_children()) {
                        lint_expr(child.get());
                    }
                    if (const auto& kids = c->get_children(); kids.size() > 1 && kids.front()->get_type() == cst_type::assignment && !fnptr_vars.count(c->content)) {
                        std::vector<cst*> rhs;
                        for (std::size_t i = 1; i < kids.size(); ++i)
                            rhs.push_back(kids[i].get());
                        check_assignment_type(c->content, lookup_type(c->content), infer_type_rpn(rhs));
                    }
                    break;
                }

            case cst_type::functioncall:
                lint_expr(c);
                break;

            case cst_type::returnstmt:
                lint_expr(c);
                if (!current_return_type.empty() && !c->get_children().empty()) {
                    if (const auto t = infer_type_rpn(to_raw(c->get_children())); !assignable(current_return_type, t))
                        report("Type mismatch: cannot return '" + t + "' from function returning '" + current_return_type + "'");
                }
                break;

            case cst_type::ifstmt:
                {
                    std::vector<cst*> cond;
                    for (const auto& child : c->get_children()) {
                        if (child->get_type() != cst_type::block && child->get_type() != cst_type::elsestmt && child->get_type() != cst_type::elseifstmt) {
                            cond.push_back(child.get());
                        }
                    }
                    lint_condition(cond);

                    for (const auto& child : c->get_children()) {
                        switch (child->get_type()) {
                        case cst_type::block:
                            lint_block(cst::cast_raw<cst_block>(child.get()));
                            break;
                        case cst_type::elsestmt:
                            lint_children(child.get());
                            break;
                        case cst_type::elseifstmt:
                            {
                                std::vector<cst*> econd;
                                for (const auto& eib : child->get_children()) {
                                    if (eib->get_type() != cst_type::block) {
                                        econd.push_back(eib.get());
                                    }
                                }
                                lint_condition(econd);

                                lint_children(child.get());
                                break;
                            }
                        default:
                            lint_expr(child.get());
                            break;
                        }
                    }
                    break;
                }

            case cst_type::whilestmt:
                {
                    std::vector<cst*> cond;
                    for (const auto& child : c->get_children()) {
                        if (child->get_type() != cst_type::block) {
                            cond.push_back(child.get());
                        }
                    }
                    lint_condition(cond);

                    lint_children(c);
                    break;
                }

            case cst_type::loopstmt:
                {
                    for (const auto& child : c->get_children()) {
                        if (child->get_type() == cst_type::block) {
                            lint_block(cst::cast_raw<cst_block>(child.get()));
                        }
                    }
                    break;
                }

            case cst_type::forstmt:
                {
                    push_scope();
                    if (!c->get_children().empty()) {
                        auto& init_node = c->get_children().front();
                        if (is_type_node(init_node->get_type())) {
                            // check for float for-loop counter
                            if (init_node->get_type() == cst_type::float32_datatype || init_node->get_type() == cst_type::float64_datatype) {
                                report("Float types are not allowed as for-loop counter variables", lint_error::severity::error);
                            }

                            if (!init_node->get_children().empty()) {
                                const auto& id_node = init_node->get_children().front();
                                if (id_node->get_type() == cst_type::identifier) {
                                    const std::string itype = type_name_of(init_node.get());
                                    declare_var(id_node->content, itype, id_node.get());
                                    if (init_node->get_children().size() >= 2) {
                                        const auto& init_assign = init_node->get_children().at(1);
                                        if (init_assign->get_type() == cst_type::assignment && !init_assign->get_children().empty()) {
                                            check_assignment_type(id_node->content, itype, infer_type_rpn(to_raw(init_assign->get_children())));
                                        }
                                    }
                                }
                                for (std::size_t i = 1; i < init_node->get_children().size(); ++i) {
                                    lint_expr(init_node->get_children().at(i).get());
                                }
                            }
                        }
                    }
                    for (std::size_t i = 1; i < c->get_children().size(); ++i) {
                        auto& child = c->get_children().at(i);
                        if (child->get_type() == cst_type::block) {
                            lint_block(cst::cast_raw<cst_block>(child.get()));
                        }
                        else if (child->get_type() == cst_type::forcondition) {
                            lint_condition(to_raw(child->get_children()));

                            for (const auto& gc : child->get_children()) {
                                lint_expr(gc.get());
                            }
                        }
                        else {
                            for (const auto& gc : child->get_children()) {
                                lint_expr(gc.get());
                            }
                        }
                    }
                    pop_scope();
                    break;
                }

            case cst_type::memberaccess:
            case cst_type::arrayaccess:
            case cst_type::dereference:
                lint_expr(c);
                break;

            case cst_type::breakstmt:
            case cst_type::continuestmt:
                break;
            case cst_type::switchstmt:
                {
                    for (const auto& child : c->get_children()) {
                        if (child->get_type() == cst_type::casestmt) {
                            lint_children(child.get());
                        }
                        else if (child->get_type() == cst_type::defaultstmt) {
                            for (const auto& dc : child->get_children()) {
                                if (dc->get_type() == cst_type::block) {
                                    lint_block(cst::cast_raw<cst_block>(dc.get()));
                                }
                            }
                        }
                        else {
                            lint_expr(child.get());
                        }
                    }
                    break;
                }

            // ---- other statement forms ----

            case cst_type::deferstmt:
                for (const auto& child : c->get_children()) {
                    if (child->get_type() == cst_type::block) {
                        lint_block(cst::cast_raw<cst_block>(child.get()));
                    }
                }
                break;

            case cst_type::trystmt:
                // children: the try body, then the catch clauses in source
                // order, then finally.  Matched by type, as ir_gen does.
                for (const auto& child : c->get_children()) {
                    if (child->get_type() == cst_type::block) {
                        lint_block(cst::cast_raw<cst_block>(child.get()));
                    }
                    else if (child->get_type() == cst_type::catchclause) {
                        push_scope();
                        if (child->type_id == 0 && !child->content.empty()) {
                            declare_var(child->content, "int64");
                        }
                        for (const auto& cb : child->get_children()) {
                            if (cb->get_type() == cst_type::block) {
                                lint_block(cst::cast_raw<cst_block>(cb.get()));
                            }
                        }
                        pop_scope();
                    }
                    else if (child->get_type() == cst_type::finallyblock) {
                        for (const auto& fb : child->get_children()) {
                            if (fb->get_type() == cst_type::block) {
                                lint_block(cst::cast_raw<cst_block>(fb.get()));
                            }
                        }
                    }
                    else {
                        lint_expr(child.get());
                    }
                }
                break;

            case cst_type::errorstmt:
                lint_expr(c);
                break;

            case cst_type::labelstmt:
                break;   // the name is gathered by collect_labels, before the walk

            case cst_type::gotostmt:
                if (!c->content.empty() && !function_labels.contains(c->content)) {
                    report("goto targets label '" + c->content + "', which is not in this function");
                }
                break;

            case cst_type::asm_code:
            case cst_type::shellcode:
                break;

            case cst_type::type_alias:
                // The parser expands type aliases at each use; this node has no children.
                break;

            case cst_type::root:
                for (const auto& child : c->get_children()) {
                    lint_stmt(child.get());
                }
                break;

            case cst_type::function:
                // A `fn` in a block: a nested function, an `extern fn`, and
                // every function reached through the root above.
                lint_function(cst::cast_raw<cst_function>(c));
                break;

            default:
                break;
            }
    }

    void linter::collect_labels(cst* node, std::unordered_set<std::string>& labels) {
        if (!node) {
            return;
        }

        if (node->get_type() == cst_type::labelstmt && !node->content.empty()) {
            labels.insert(node->content);
        }

        for (const auto& c : node->get_children()) {
            collect_labels(c.get(), labels);
        }
    }

    void linter::lint_function(cst_function* func_node) {
        push_scope();
        current_return_type.clear();
        if (!func_node->get_children().empty() && func_node->get_children().front()->get_type() == cst_type::identifier) {
            if (auto r = function_return_types.find(func_node->get_children().front()->content); r != function_return_types.end())
                current_return_type = r->second;
        }

        // A `goto` may target a label written below it, so the names are known
        // before the body is walked.
        function_labels.clear();
        collect_labels(func_node, function_labels);
        for (const auto& c : func_node->get_children()) {
            switch (c->get_type()) {
            case cst_type::functionarguments:
                {
                    for (const auto& arg : c->get_children()) {
                        if (arg->get_type() == cst_type::variadic) {
                            declare_var("__varargs", "int64");
                            declare_var("__varargs_size", "int64");
                            continue;
                        }
                        const std::string atype = type_name_of(arg.get());
                        for (const auto& id : arg->get_children()) {
                            if (id->get_type() == cst_type::identifier) {
                                declare_var(id->content, atype, id.get(), "param");
                                if (!arg->fnptr_sig.empty()) {
                                    fnptr_vars[id->content] = arg->fnptr_sig;
                                }
                                break;
                            }
                        }
                    }
                    break;
                }
            case cst_type::block:
                lint_block(cst::cast_raw<cst_block>(c.get()));
                break;
            default:
                break;
            }
        }

        pop_scope();
    }

    bool linter::analyze() {
        collect_functions();
        index_declarations();

        push_scope();

        for (const auto& c : root->get_children()) {
            const bool is_struct_var = c->get_type() == cst_type::structure && !c->get_children().empty() &&
                                       c->get_children().front()->get_type() == cst_type::identifier &&
                                       (c->num_pointers > 0 || c->get_children().front()->content != c->content);
            if (is_struct_var && c->num_pointers == 0) {
                report("global '" + c->get_children().front()->content + "' of struct type '" + c->content + "' must be a pointer (" + c->content + "*)");
                continue;
            }
            if (is_type_node(c->get_type()) || is_struct_var) {
                const std::string tname = type_name_of(c.get());
                if (!c->get_children().empty()) {
                    const auto& id_node = c->get_children().front();
                    if (id_node->get_type() == cst_type::identifier) {
                        declare_var(id_node->content, tname, id_node.get(), "global");
                        if (!c->fnptr_sig.empty()) {
                            fnptr_vars[id_node->content] = c->fnptr_sig;
                        }
                        if (c->is_const) {
                            const_variables.insert(id_node->content);
                            if (c->get_children().size() < 2) {
                                report("const variable '" + id_node->content + "' must be initialized at declaration");
                            }
                        }
                    }
                }
            }
        }

        for (const auto& c : root->get_children()) {
            if (c->get_type() == cst_type::function) {
                const auto before = errors.size();
                lint_function(cst::cast_raw<cst_function>(c.get()));
                place_errors(before, c.get());
                if (!c->get_children().empty() && c->get_children().front()->get_type() == cst_type::identifier) {
                    for (auto i = before; i < errors.size(); ++i) {
                        errors[i].function = c->get_children().front()->content; // lets editors find where it happened
                    }
                }
            }
        }

        pop_scope();

        for (const auto& e : errors) {
            if (e.level == lint_error::severity::error) {
                return false;
            }
        }
        return true;
    }
} // namespace occult
