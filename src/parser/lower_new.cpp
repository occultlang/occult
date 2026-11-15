#include "lower_new.hpp"

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include "../lexer/lexer.hpp"
#include "parser.hpp"

namespace occult {
    namespace {
        // Linux calls mmap directly (4th syscall argument in r10, not rcx); Windows uses msvcrt::malloc
        constexpr const char* alloc_runtime_linux = R"(
module __occult_rt {
    fn alloc(i64 nbytes) asm(x86_64) i64 {
        mov rsi, rdi
        xor edi, edi
        mov edx, 3
        mov r10, 34
        mov r8, -1
        xor r9d, r9d
        mov eax, 9
        syscall
        ret
    }
}
)";

        constexpr const char* alloc_runtime_win64 = R"(
module msvcrt link "msvcrt" {
    extern fn malloc(i64 nbytes) i64;
}

module __occult_rt {
    fn alloc(i64 nbytes) i64 {
        return msvcrt::malloc(nbytes);
    }
}
)";

        constexpr const char* alloc_fn = "__occult_rt::alloc";

        // The call inside a declaration's initializer, when the declared variable is
        // the call's receiver:
        //
        //   cst_struct "Q_i64" (num_pointers = 1)
        //     cst_identifier  "q"
        //     cst_assignment
        //       cst_functioncall
        //         cst_identifier  ".init"     (a leading `.` marks a member call)
        //         cst_functionargument -> cst_identifier "q"   (the receiver: the declared variable)
        //         cst_functionargument -> 5
        //
        // The parser adds the receiver argument only for a method that takes one, so
        // this shape also means the call reads the variable before it has a value.
        bool is_self_construction(cst* decl, std::string& type_name, std::string& var_name, cst*& call) {
            if (decl->get_type() != cst_type::structure || decl->num_pointers != 1) {
                return false;
            }

            const auto& kids = decl->get_children();
            if (kids.size() < 2 || kids[0]->get_type() != cst_type::identifier || kids[1]->get_type() != cst_type::assignment) {
                return false;
            }

            const auto& rhs = kids[1]->get_children();
            if (rhs.size() != 1 || rhs[0]->get_type() != cst_type::functioncall) {
                return false;
            }

            cst* fn = rhs[0].get();
            const auto& fkids = fn->get_children();
            if (fkids.size() < 2 || fkids[0]->get_type() != cst_type::identifier) {
                return false;
            }

            const std::string& callee = fkids[0]->content; // a member call: `.method`
            if (callee.size() < 2 || callee[0] != '.') {
                return false;
            }

            if (fkids[1]->get_type() != cst_type::functionargument) {
                return false;
            }
            const auto& receiver = fkids[1]->get_children();
            if (receiver.size() != 1 || receiver[0]->get_type() != cst_type::identifier) {
                return false;
            }

            var_name = kids[0]->content;
            if (receiver[0]->content != var_name) {
                return false;
            }

            type_name = decl->content;
            call = fn;
            return true;
        }

        // Pre-allocate only when the method takes the receiver and returns that struct (or no struct pointer)
        bool should_prealloc(cst* root, const std::string& struct_name, const std::string& callee) {
            const std::string want = struct_name + "::" + (callee.empty() ? callee : callee.substr(1)); // ".init" -> "Type::init"

            std::function<bool(cst*)> find = [&](cst* n) -> bool {
                for (auto& c : n->get_children()) {
                    if (c->get_type() == cst_type::function && !c->get_children().empty() &&
                        c->get_children().front()->get_type() == cst_type::identifier &&
                        c->get_children().front()->content == want) {
                        bool has_params = false;
                        for (auto& k : c->get_children()) {
                            if (k->get_type() == cst_type::functionarguments) {
                                has_params = !k->get_children().empty();
                                break;
                            }
                        }
                        if (!has_params) {
                            return false; // factory
                        }
                        for (auto& k : c->get_children()) {
                            if (k->get_type() == cst_type::structure && k->num_pointers > 0) {
                                return k->content == struct_name;
                            }
                        }
                        return true; // returns a non-struct-pointer: `self` is still a pointer back to us
                    }
                    if (find(c.get())) {
                        return true;
                    }
                }
                return false;
            };

            return find(root);
        }

        std::unique_ptr<cst> make_alloc_call(const std::string& type_name) {
            auto call = cst::new_node<cst_functioncall>("start_call");
            call->add_child(cst::new_node<cst_identifier>(alloc_fn));

            auto arg = cst::new_node<cst_functionarg>();
            arg->add_child(cst::new_node<cst_sizeof_expr>(type_name));
            call->add_child(std::move(arg));

            call->add_child(cst::new_node<cst_functioncall>("end_call"));
            return call;
        }
    } // namespace

    void lower_self_construction(cst* root, bool target_win64) {
        if (root == nullptr) {
            return;
        }

        std::size_t rewritten = 0;

        // Any node that holds statements: a function's block, a nested block,
        // a `try` body, a `finally`, the block an `include` brought in.
        std::function<void(cst*)> walk = [&](cst* node) {
            for (std::size_t i = 0; i < node->get_children().size(); i++) {
                cst* child = node->get_children()[i].get();

                std::string type_name;
                std::string var_name;
                cst* call = nullptr;

                if (is_self_construction(child, type_name, var_name, call) && should_prealloc(root, type_name, call->get_children()[0]->content)) {
                    std::unique_ptr<cst> user_call = call->clone();

                    child->get_children()[1]->get_children().clear();
                    child->get_children()[1]->add_child(make_alloc_call(type_name));

                    user_call->origin = child->origin; // the line the program wrote

                    node->get_children().insert(node->get_children().begin() + static_cast<std::ptrdiff_t>(i) + 1, std::move(user_call));
                    i++; // step over the statement that was just inserted
                    rewritten++;
                }

                walk(child);
            }
        };

        walk(root);

        if (rewritten == 0) {
            return;
        }

        lexer l(std::string(target_win64 ? alloc_runtime_win64 : alloc_runtime_linux));
        const auto tokens = l.analyze();
        parser p(tokens, "<self construction>");
        auto runtime = p.parse();
        if (p.get_state() == parser::state::failed) {
            throw std::runtime_error("the allocator for a self-constructing declaration did not parse");
        }
        for (auto& ch : runtime->get_children()) {
            root->add_child(std::move(ch));
        }
    }
} // namespace occult
