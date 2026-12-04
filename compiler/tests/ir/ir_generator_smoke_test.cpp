#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "rx/ast/program.hpp"
#include "rx/ast/expression.hpp"
#include "rx/semantic/checker.hpp"
#include "rx/ir/generator.hpp"
#include "rx/ir/printer.hpp"

int main() {
    auto program = std::make_shared<rx::ast::Program>();

    auto helper = std::make_shared<rx::ast::FunctionItem>();
    helper->name = "helper";
    helper->body = std::make_shared<rx::ast::Block>();
    program->items.push_back(helper);

    auto main_function = std::make_shared<rx::ast::FunctionItem>();
    main_function->name = "main";
    main_function->body = std::make_shared<rx::ast::Block>();
    program->items.push_back(main_function);

    auto integer = std::make_shared<rx::ast::IntegerExpr>();
    integer->spelling = "42";
    auto let = std::make_shared<rx::ast::LetStatement>();
    let->name = "x";
    let->initializer = integer;
    main_function->body->statements.push_back(let);

    auto call = std::make_shared<rx::ast::CallExpr>();
    auto callee = std::make_shared<rx::ast::PathExpr>();
    callee->path = std::make_shared<rx::ast::Path>();
    auto segment = std::make_shared<rx::ast::PathSegment>();
    segment->name = "helper";
    callee->path->segments.push_back(segment);
    call->callee = callee;
    auto statement = std::make_shared<rx::ast::ExpressionStatement>();
    statement->expression = call;
    statement->has_semicolon = true;
    main_function->body->statements.push_back(statement);

    rx::ast::assignNodeIds(*program);
    rx::semantic::Checker checker;
    if (!checker.checkProgram(program)) {
        std::cerr << "Checker failed" << std::endl;
        return 1;
    }
    rx::ir::IRGenerator generator(checker.getInfo());
    rx::ir::IRModule module = generator.generateProgram(*program);
    std::ostringstream output;
    rx::ir::IRPrinter printer(module);
    printer.print(output);
    const std::string text = output.str();
    if (text.find("define void @\\\"main\\\"") == std::string::npos ||
        text.find("define void @\\\"helper\\\"") == std::string::npos ||
        text.find("call void @\\\"helper\\\"()") == std::string::npos) {
        std::cerr << text;
        return 1;
    }
    std::cout << "IR generator smoke passed" << std::endl;
    return 0;
}
