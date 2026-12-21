// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// CX language profile cx.cpp2/1, checked after Cppfront name binding.
// This file belongs to the CX fork. The upstream C++ emitter remains in
// charge of representation, overload resolution and standard C++ interop.

#ifndef CPP2_CX_LANGUAGE_H
#define CPP2_CX_LANGUAGE_H

#include "sema.h"
#include <unordered_map>
#include <unordered_set>

namespace cpp2::cx_language {

using declaration = declaration_node const*;
using object_set = std::unordered_set<declaration>;
using term = expression_list_node::term;

// A declaration, not its spelling, is the identity of an automatic object.
// The analysis intentionally leaves C++ aliases, template specializations,
// subobjects, overload-dependent conversions and non-local effects to CXC.
class checker {
    sema& bindings;
    std::unordered_map<std::string, std::vector<declaration>> functions;

    struct assignment {
        assignment_expression_node const* node;
        declaration target;
        token const* lhs;
        bool initializing;
    };

    struct access {
        declaration target;
        std::size_t argument;
        bool exclusive;
    };

    struct call {
        declaration callee = {};
        bool invocation = false;
        std::size_t index = 0;
        token const* exclusive = {};
        std::vector<access> accesses;
        object_set consume;
        object_set restore;
    };

    struct choice {
        selection_statement_node const* node;
        object_set before;
        object_set after_true;
        bool true_returned = false;
    };

    struct scope {
        declaration function;
        object_set consumed;
        bool returned = false;
    };

    std::vector<scope> frames;
    std::vector<assignment> writes;
    std::vector<choice> branches;
    std::unordered_map<expression_list_node const*, declaration> pending;
    std::vector<call> lists;
    std::unordered_set<token const*> lvalue_arguments;

    auto object(token const* name) const -> declaration {
        if (name) {
            if (auto sym = bindings.get_declaration_of(name); sym && sym->declaration->is_object()) {
                return sym->declaration;
            }
        }
        return {};
    }

    // This is a guaranteed class move only for an explicitly typed mutable
    // std::string passed to an exact by-value std::string parameter. An
    // rvalue cast or a binding to T&& alone does not transfer an object.
    static auto mutable_string(declaration decl) -> bool {
        if (!decl || decl->is_constexpr) {
            return false;
        }
        auto type = decl->get_object_type();
        if (!type || !type->pc_qualifiers.empty()) {
            return false;
        }
        auto name = type->get_qualified_id();
        if (!name || name->ids.size() != 2) {
            return false;
        }
        auto first = name->ids.front().id->get_identifier();
        auto last = name->ids.back().id->get_identifier();
        return first && *first == "std" && last && *last == "string";
    }

    static auto parameters(declaration fn) -> auto const& {
        return std::get<declaration_node::a_function>(fn->type)->parameters->parameters;
    }

    // Resolve only an unambiguous, unqualified, non-member Cpp2 call in
    // the same declaration context. In particular this works when the
    // definition is later in this file. Never guess by name across scopes.
    auto local_callee(token const* name, std::size_t arity) const -> declaration {
        if (!name || frames.empty()) {
            return {};
        }
        auto found = functions.find(name->to_string());
        if (found == functions.end()) {
            return {};
        }
        auto bound = bindings.get_declaration_of(name, true);
        auto parent = frames.back().function->parent_declaration;
        declaration result = {};
        for (auto fn : found->second) {
            if (fn->parent_declaration == parent && parameters(fn).size() == arity) {
                if (result || (bound && bound->declaration != fn)) {
                    return {};
                }
                result = fn;
            }
        }
        return result;
    }

    auto conflict(token const* name) -> void {
        bindings.errors.emplace_back(
            name->position(), "[CX2001] conflicting arguments borrow '" + name->to_string()
            + "' in the same call; use distinct storage or compute a separate value first"
        );
    }

    auto access_object(token const* name) -> void {
        auto target = object(name);
        if (!target || frames.empty()) {
            return;
        }
        bool destination = false;
        for (auto const& write : writes) {
            if (write.target != target) {
                continue;
            }
            if (name == write.lhs) {
                destination = true;
            }
            else if (write.initializing) {
                bindings.errors.emplace_back(
                    name->position(), "[CX2007] '" + name->to_string()
                    + "' is read while computing its first value; initialization completes after the right-hand side"
                );
                return;
            }
        }
        for (auto& list : lists) {
            bool exclusive = name == list.exclusive;
            if (exclusive && list.restore.contains(target)) {
                destination = true;
            }
            for (auto const& prior : list.accesses) {
                if (prior.target == target && prior.argument != list.index && (exclusive || prior.exclusive)) {
                    conflict(name);
                    return;
                }
            }
            list.accesses.push_back({target, list.index, exclusive});
        }
        if (!destination && frames.back().consumed.contains(target)) {
            bindings.errors.emplace_back(
                name->position(), "[CX2002] '" + name->to_string()
                + "' was transferred by value; assign a new value before reading it"
            );
        }
    }

public:
    explicit checker(sema& sema_) : bindings{sema_} {
        for (auto const& sym : bindings.symbols) {
            if (sym.is_declaration() && sym.start) {
                auto fn = sym.as_declaration().declaration;
                if (fn->is_function() && fn->name() && fn->parent_is_namespace()) {
                    functions[fn->name()->to_string()].push_back(fn);
                }
            }
        }
    }

    auto start(declaration_node const& n, int) -> void {
        if (n.is_function()) {
            frames.push_back({&n, {}});
        }
        else if (n.is_object() && n.parent_is_function() && n.name() && n.initializer) {
            writes.push_back({nullptr, &n, n.name(), true});
        }
    }

    auto end(declaration_node const& n, int) -> void {
        if (n.is_function()) {
            frames.pop_back();
        }
        else if (!writes.empty() && writes.back().target == &n) {
            writes.pop_back();
        }
    }

    auto start(assignment_expression_node const& n, int) -> void {
        if (n.is_standalone_expression() && !n.terms.empty()
            && n.terms.front().op->type() == lexeme::Assignment)
        {
            auto lhs = n.expr->get_identifier();
            if (auto target = object(lhs)) {
                writes.push_back({&n, target, lhs, is_definite_initialization(lhs)});
            }
        }
    }

    auto end(assignment_expression_node const& n, int) -> void {
        if (!writes.empty() && writes.back().node == &n) {
            if (!frames.empty()) {
                frames.back().consumed.erase(writes.back().target);
            }
            writes.pop_back();
        }
    }

    auto start(postfix_expression_node const& n, int) -> void {
        auto base = n.expr->get_identifier();
        if (base) {
            access_object(base);
        }
        for (auto const& op : n.ops) {
            if (op.op && op.op->type() == lexeme::LeftParen && op.expr_list) {
                auto args = op.expr_list.get();
                auto fn = &op == &n.ops.front() ? local_callee(base, args->expressions.size()) : nullptr;
                pending.emplace(args, fn);
            }
        }
    }

    auto start(expression_list_node const& n, int) -> void {
        auto& list = lists.emplace_back();
        if (auto i = pending.find(&n); i != pending.end()) {
            list.invocation = true;
            list.callee = i->second;
            pending.erase(i);
        }
    }

    auto start(term const& arg, int) -> void {
        auto& list = lists.back();
        list.exclusive = nullptr;
        auto name = arg.expr->get_identifier();
        auto target = object(name);
        if (!target) {
            return;
        }
        auto param = list.callee ? parameters(list.callee)[list.index].get() : nullptr;
        auto sym = bindings.get_declaration_of(name);
        if (list.invocation && arg.pass != passing_style::forward) {
            // A named lvalue remains an lvalue at the C++ call boundary.
            // Last use alone must not select another overload or prevent
            // binding T&. Only a known value/move sink may infer a move.
            // Keep forwarding the caller's category for forward parameters.
            auto forwarding = sym->parameter && sym->parameter->pass == passing_style::forward;
            auto sink = param && (param->pass == passing_style::copy || param->pass == passing_style::move);
            if (arg.pass == passing_style::move || (param && param->pass == passing_style::inout)
                || (!sink && !forwarding))
            {
                lvalue_arguments.insert(name);
            }
        }
        if (arg.pass == passing_style::out) {
            list.exclusive = name;
            list.restore.insert(target);
        }
        else if (param && param->pass == passing_style::inout) {
            list.exclusive = name;
        }
        else if (param && param->pass == passing_style::copy && arg.pass == passing_style::move
                 && mutable_string(param->declaration.get()) && mutable_string(target))
        {
            if (!sym->parameter || sym->parameter->pass == passing_style::copy
                || sym->parameter->pass == passing_style::move)
            {
                list.exclusive = name;
                list.consume.insert(target);
            }
        }
    }

    auto end(term const&, int) -> void {
        ++lists.back().index;
    }

    auto end(expression_list_node const&, int) -> void {
        if (!frames.empty()) {
            auto& consumed = frames.back().consumed;
            auto const& list = lists.back();
            consumed.insert(list.consume.begin(), list.consume.end());
            for (auto decl : list.restore) {
                consumed.erase(decl);
            }
        }
        lists.pop_back();
    }

    auto start(selection_statement_node const& n, int) -> void {
        branches.push_back({&n, {}, {}});
    }

    auto start(compound_statement_node const& n, int) -> void {
        if (frames.empty() || branches.empty()) {
            return;
        }
        auto& branch = branches.back();
        auto& frame = frames.back();
        if (&n == branch.node->true_branch.get()) {
            branch.before = frame.consumed;
        }
        else if (&n == branch.node->false_branch.get()) {
            branch.after_true = frame.consumed;
            branch.true_returned = frame.returned;
            frame.consumed = branch.before;
            frame.returned = false;
        }
    }

    auto end(selection_statement_node const& n, int) -> void {
        if (!frames.empty()) {
            auto& frame = frames.back();
            auto const& branch = branches.back();
            auto const& other = n.false_branch ? branch.after_true : branch.before;
            if (frame.returned) {
                frame.consumed = other;
            }
            else if (!branch.true_returned) {
                frame.consumed.insert(other.begin(), other.end());
            }
            frame.returned = frame.returned && branch.true_returned;
        }
        branches.pop_back();
    }

    auto end(return_statement_node const&, int) -> void {
        if (!frames.empty()) {
            frames.back().returned = true;
        }
    }

    auto apply_argument_categories() const -> void {
        for (auto& use : definite_last_uses) {
            if (lvalue_arguments.contains(use.t)) {
                use.safe_to_move = false;
            }
        }
    }

    auto start(auto const&, int) -> void {}
    auto end(auto const&, int) -> void {}
};

inline auto check(parser const& tree, sema& bindings) -> void {
    auto pass = checker{bindings};
    tree.visit(pass);
    pass.apply_argument_categories();
}

} // namespace cpp2::cx_language

#endif
