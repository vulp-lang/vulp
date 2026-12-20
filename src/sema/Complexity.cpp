#include "sema/Complexity.hpp"
#include "sema/Types.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <unordered_set>
#include <variant>

namespace {
    using namespace AST;
    using Cost = std::optional<int>; // polynomial degree; nullopt means unknown

    Cost max_cost(Cost a, Cost b) {
        if (!a || !b) return std::nullopt;
        return std::max(*a, *b);
    }

    Cost expr_cost(const Expr& e) {
        return std::visit(overloaded{
            [](const IntLit&) -> Cost { return 0; }, [](const FloatLit&) -> Cost { return 0; },
            [](const CharLit&) -> Cost { return 0; }, [](const StringLit&) -> Cost { return 0; },
            [](const BoolLit&) -> Cost { return 0; }, [](const NameExpr&) -> Cost { return 0; },
            [](const ArrayLit& a) -> Cost {
                Cost result = 0;
                for (const auto& item : a.elems) result = max_cost(result, expr_cost(*item));
                return result;
            },
            [](const RangeLit& r) -> Cost { return max_cost(expr_cost(*r.lo), expr_cost(*r.hi)); },
            [](const UnaryExpr& u) -> Cost { return expr_cost(*u.operand); },
            [](const BinaryExpr& b) -> Cost { return max_cost(expr_cost(*b.lhs), expr_cost(*b.rhs)); },
            [](const AssignExpr& a) -> Cost { return max_cost(expr_cost(*a.target), expr_cost(*a.value)); },
            [](const IncDecExpr& i) -> Cost { return expr_cost(*i.target); },
            [](const CastExpr& c) -> Cost { return expr_cost(*c.operand); },
            [](const IndexExpr& i) -> Cost {
                if (i.base->type && i.base->type->kind == Sema::TypeKind::Map) return std::nullopt;
                return max_cost(expr_cost(*i.base), expr_cost(*i.index));
            },
            [](const FieldExpr& f) -> Cost { return expr_cost(*f.base); },
            [](const CallExpr& c) -> Cost {
                if (c.kind != CallKind::Builtin) return std::nullopt;
                Cost result = 0;
                for (const auto& arg : c.args) result = max_cost(result, expr_cost(*arg));
                return result;
            },
            [](const MethodCallExpr&) -> Cost { return std::nullopt; }
        }, e.node);
    }

    void writes(const Expr& e, std::unordered_set<const Sema::VarInfo*>& changed) {
        std::visit(overloaded{
            [&](const AssignExpr& a) {
                if (const auto* n = std::get_if<NameExpr>(&a.target->node); n && n->var) changed.insert(n->var);
                writes(*a.target, changed); writes(*a.value, changed);
            },
            [&](const IncDecExpr& i) {
                if (const auto* n = std::get_if<NameExpr>(&i.target->node); n && n->var) changed.insert(n->var);
                writes(*i.target, changed);
            },
            [&](const UnaryExpr& x) { writes(*x.operand, changed); },
            [&](const BinaryExpr& x) { writes(*x.lhs, changed); writes(*x.rhs, changed); },
            [&](const CallExpr& x) { for (const auto& a : x.args) writes(*a, changed); },
            [&](const MethodCallExpr& x) { writes(*x.base, changed); for (const auto& a : x.args) writes(*a, changed); },
            [&](const IndexExpr& x) { writes(*x.base, changed); writes(*x.index, changed); },
            [&](const FieldExpr& x) { writes(*x.base, changed); },
            [&](const CastExpr& x) { writes(*x.operand, changed); },
            [&](const ArrayLit& x) { for (const auto& a : x.elems) writes(*a, changed); },
            [&](const RangeLit& x) { writes(*x.lo, changed); writes(*x.hi, changed); },
            [&](const auto&) {}
        }, e.node);
    }

    void writes(const Stmt& s, std::unordered_set<const Sema::VarInfo*>& changed) {
        std::visit(overloaded{
            [&](const ExprStmt& x) { writes(*x.expr, changed); },
            [&](const BlockStmt& x) { for (const auto& item : x.stmts) writes(*item, changed); },
            [&](const VarDeclStmt& x) { for (const auto& d : x.decls) if (d.init) writes(*d.init, changed); },
            [&](const PrintStmt& x) { for (const auto& e : x.args) writes(*e, changed); },
            [&](const IfStmt& x) { writes(*x.cond, changed); writes(*x.then_branch, changed); if (x.else_branch) writes(*x.else_branch, changed); },
            [&](const WhileStmt& x) { writes(*x.cond, changed); writes(*x.body, changed); },
            [&](const ForInStmt& x) { writes(*x.iterable, changed); writes(*x.body, changed); },
            [&](const ForCStmt& x) { if (x.init) writes(*x.init, changed); if (x.cond) writes(*x.cond, changed); if (x.step) writes(*x.step, changed); writes(*x.body, changed); },
            [&](const TCStmt& x) { writes(*x.body, changed); },
            [&](const ReturnStmt& x) { if (x.value) writes(*x.value, changed); },
            [&](const auto&) {}
        }, s.node);
    }

    Cost stmt_cost(const Stmt& s);

    Cost counted_loop(const ForCStmt& loop) {
        if (!loop.cond || !loop.step) return std::nullopt;
        const auto* compare = std::get_if<BinaryExpr>(&loop.cond->node);
        const auto* step = std::get_if<IncDecExpr>(&loop.step->node);
        if (!compare || !step || (compare->op != TokenType::LESS && compare->op != TokenType::GREATER)) return std::nullopt;
        const auto* iv = std::get_if<NameExpr>(&compare->lhs->node);
        const auto* sv = std::get_if<NameExpr>(&step->target->node);
        if (!iv || !sv || !iv->var || iv->var != sv->var ||
            (step->op != TokenType::PLUS_PLUS && step->op != TokenType::MINUS_MINUS)) return std::nullopt;
        const bool increasing = compare->op == TokenType::LESS && step->op == TokenType::PLUS_PLUS;
        const bool decreasing = compare->op == TokenType::GREATER && step->op == TokenType::MINUS_MINUS;
        if (!increasing && !decreasing) return std::nullopt;
        int loop_degree = 1;
        const auto rhs = expr_cost(*compare->rhs);
        if (!rhs || *rhs != 0) return std::nullopt;
        if (!std::holds_alternative<IntLit>(compare->rhs->node) &&
            !std::holds_alternative<NameExpr>(compare->rhs->node)) return std::nullopt;
        const auto* bound = std::get_if<NameExpr>(&compare->rhs->node);
        if (bound && bound->var == iv->var) return std::nullopt;
        if (increasing && !bound && !std::holds_alternative<IntLit>(compare->rhs->node)) return std::nullopt;
        if (increasing) loop_degree = bound ? 1 : 0;
        bool initialized_to_constant = false;
        const Sema::VarInfo* changing_bound = nullptr;
        if (loop.init) {
            if (const auto* decl = std::get_if<VarDeclStmt>(&loop.init->node); decl && decl->decls.size() == 1 &&
                decl->decls.front().var == iv->var && decl->decls.front().init) {
                if (std::holds_alternative<IntLit>(decl->decls.front().init->node)) initialized_to_constant = increasing;
                if (const auto* init_name = std::get_if<NameExpr>(&decl->decls.front().init->node);
                    init_name && init_name->var && init_name->var != iv->var && decreasing &&
                    std::holds_alternative<IntLit>(compare->rhs->node) &&
                    std::get<IntLit>(compare->rhs->node).value.isZero()) {
                    changing_bound = init_name->var;
                    initialized_to_constant = true;
                }
            }
            if (const auto* expr = std::get_if<ExprStmt>(&loop.init->node)) {
                if (const auto* assign = std::get_if<AssignExpr>(&expr->expr->node)) {
                    const auto* target = std::get_if<NameExpr>(&assign->target->node);
                    if (target && target->var == iv->var && std::holds_alternative<IntLit>(assign->value->node))
                        initialized_to_constant = increasing;
                    if (target && target->var == iv->var && decreasing &&
                        std::holds_alternative<IntLit>(compare->rhs->node) &&
                        std::get<IntLit>(compare->rhs->node).value.isZero()) {
                        if (const auto* init_name = std::get_if<NameExpr>(&assign->value->node);
                            init_name && init_name->var && init_name->var != iv->var) {
                            changing_bound = init_name->var;
                            initialized_to_constant = true;
                        }
                    }
                }
            }
        }
        if (!initialized_to_constant) return std::nullopt;
        std::unordered_set<const Sema::VarInfo*> changed;
        writes(*loop.body, changed);
        if (changed.contains(iv->var) || (bound && changed.contains(bound->var)) ||
            (changing_bound && changed.contains(changing_bound))) return std::nullopt;
        const auto body = stmt_cost(*loop.body);
        if (!body) return std::nullopt;
        return *body + loop_degree;
    }

    Cost stmt_cost(const Stmt& s) {
        return std::visit(overloaded{
            [](const ExprStmt& x) { return expr_cost(*x.expr); },
            [](const BlockStmt& x) { Cost result = 0; for (const auto& item : x.stmts) result = max_cost(result, stmt_cost(*item)); return result; },
            [](const VarDeclStmt& x) { Cost result = 0; for (const auto& d : x.decls) if (d.init) result = max_cost(result, expr_cost(*d.init)); return result; },
            [](const PrintStmt& x) { Cost result = std::nullopt; for (const auto& e : x.args) result = max_cost(result, expr_cost(*e)); return result; },
            [](const ReadStmt&) -> Cost { return std::nullopt; },
            [](const IfStmt& x) { const auto c = expr_cost(*x.cond); return max_cost(c, max_cost(stmt_cost(*x.then_branch), x.else_branch ? stmt_cost(*x.else_branch) : Cost{0})); },
            [](const ForCStmt& x) { return counted_loop(x); },
            [](const WhileStmt&) -> Cost { return std::nullopt; },
            [](const ForInStmt&) -> Cost { return std::nullopt; },
            [](const TCStmt&) -> Cost { return std::nullopt; },
            [](const ReturnStmt& x) { return x.value ? expr_cost(*x.value) : Cost{0}; },
            [](const BreakStmt&) -> Cost { return 0; }, [](const ContinueStmt&) -> Cost { return 0; },
            [](const FnDecl&) -> Cost { return 0; }, [](const StructDecl&) -> Cost { return 0; }
        }, s.node);
    }
}

void ComplexityAnalyzer::analyze() {
    for (auto& item : program.items) {
        auto* fn = std::get_if<AST::FnDecl>(&item->node);
        if (!fn || fn->complexity_degree < 0) continue;
        const auto actual = stmt_cost(*fn->body);
        if (!actual) {
            fn->complexity_status = AST::FnDecl::ComplexityStatus::Unknown;
            fn->complexity_reason = "analysis encountered a loop or operation with unknown cost";
            diagnostics.warning("complexity", fn->complexity_loc,
                "complexity contract could not be verified: " + fn->complexity_reason);
        } else if (*actual > fn->complexity_degree) {
            fn->complexity_status = AST::FnDecl::ComplexityStatus::Violation;
            fn->complexity_reason = "analyzed polynomial degree is " + std::to_string(*actual);
            diagnostics.error("complexity", fn->complexity_loc,
                "complexity contract O(n^" + std::to_string(fn->complexity_degree) +
                ") is violated; analyzed growth is O(n^" + std::to_string(*actual) + ")");
        } else {
            fn->complexity_status = AST::FnDecl::ComplexityStatus::Verified;
        }
    }
}
