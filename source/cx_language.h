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
    };

    struct scope {
        declaration function;
        object_set consumed;
        std::vector<object_set> handlers;
        int loops = 0;
        std::size_t jumps = 0;
        std::vector<std::size_t> block_entry;

        explicit scope(declaration fn) : function{fn} {}
    };

    // A transfer reaches the next statement only through a continuing arm.
    // Derive termination from whole statements. A throw in an operand,
    // conditional loop body or nested function may never be evaluated.
    std::unordered_set<compound_statement_node const*> stopped;

    auto exits(compound_statement_node const& block) const -> bool {
        if (block.statements.empty()) {
            return false;
        }
        auto const& stmt = *block.statements.back();
        if (stmt.is_return()) {
            return true;
        }
        if (auto compound = stmt.get_if<compound_statement_node>()) {
            return stopped.contains(compound);
        }
        if (auto branch = stmt.get_if<selection_statement_node>()) {
            return stopped.contains(branch->true_branch.get()) && stopped.contains(branch->false_branch.get());
        }
        auto expression = stmt.get_if<expression_statement_node>();
        if (!expression || !expression->expr) {
            return false;
        }
        auto call = expression->expr->expr->get_if_only_a_postfix_expression_node();
        if (!call || call->ops.size() != 1 || !call->starts_with_function_call_with_n_parameters(1)) {
            return false;
        }
        auto base = call->expr->get_token();
        return base && *base == "throw";
    }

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
            frames.emplace_back(&n);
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
            // Parameter construction precedes the call. A callee may throw
            // before a subsequent full assignment or out can restore this slot.
            for (auto& pending : frames.back().handlers) {
                pending.insert(list.consume.begin(), list.consume.end());
            }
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
        if (frames.empty()) {
            return;
        }
        auto& frame = frames.back();
        if (!branches.empty()) {
            auto& branch = branches.back();
            if (&n == branch.node->true_branch.get()) {
                branch.before = frame.consumed;
            }
            else if (&n == branch.node->false_branch.get()) {
                branch.after_true = frame.consumed;
                frame.consumed = branch.before;
            }
        }
        if (!n.handlers.empty()) {
            frame.handlers.push_back(frame.consumed);
        }
        frame.block_entry.push_back(frame.jumps);
    }

    auto end(compound_statement_node const& n, int) -> void {
        if (frames.empty()) {
            return;
        }
        auto& frame = frames.back();
        // A break or continue in this arm can bypass its last statement.
        // An unconditional return in a sibling arm still ends that arm,
        // including when the selection itself appears inside a loop.
        bool stops = frame.block_entry.back() == frame.jumps && exits(n);
        frame.block_entry.pop_back();
        if (!n.handlers.empty()) {
            // Upstream's compound visitor leaves catch bodies opaque to name
            // lookup. A handler may resume with any observed transfer unless
            // it ends with an unconditional return or throw. Do not infer a
            // restoration from an unbound spelling inside a handler.
            for (auto const& handler : n.handlers) {
                if (frame.loops || !exits(*handler.statement)) {
                    auto const& pending = frame.handlers.back();
                    frame.consumed.insert(pending.begin(), pending.end());
                    stops = false;
                    break;
                }
            }
            frame.handlers.pop_back();
        }
        if (stops) {
            stopped.insert(&n);
        }
    }

    auto start(jump_statement_node const&, int) -> void {
        if (!frames.empty()) {
            ++frames.back().jumps;
        }
    }

    auto start(iteration_statement_node const&, int) -> void {
        if (!frames.empty()) {
            ++frames.back().loops;
        }
    }

    auto end(iteration_statement_node const&, int) -> void {
        if (!frames.empty()) {
            --frames.back().loops;
        }
    }

    auto end(selection_statement_node const& n, int) -> void {
        if (!frames.empty()) {
            auto& frame = frames.back();
            auto const& branch = branches.back();
            auto const& other = n.false_branch ? branch.after_true : branch.before;
            auto last = n.false_branch ? n.false_branch.get() : n.true_branch.get();
            if (stopped.contains(last)) {
                frame.consumed = other;
            }
            else if (!n.false_branch || !stopped.contains(n.true_branch.get())) {
                frame.consumed.insert(other.begin(), other.end());
            }
        }
        branches.pop_back();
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
