#ifndef VULP_COMPLEXITY_HPP
#define VULP_COMPLEXITY_HPP

#include "ast/Ast.hpp"
#include "misc/Diagnostics.hpp"

// Checks explicit function complexity contracts after semantic name/type resolution.
class ComplexityAnalyzer {
    AST::Program& program;
    Diagnostics& diagnostics;
public:
    ComplexityAnalyzer(AST::Program& p, Diagnostics& d) : program(p), diagnostics(d) {}
    void analyze();
};

#endif
