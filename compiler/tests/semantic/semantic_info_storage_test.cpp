#include <memory>
#include <stdexcept>
#include <string>
#include <iostream>

#include "rx/ast/program.hpp"
#include "rx/ast/expression.hpp"
#include "rx/ast/statement.hpp"
#include "rx/ast/item.hpp"
#include "rx/semantic/checker.hpp"

namespace {

void expect(bool ok, const char* description) {
    if (!ok) throw std::runtime_error(description);
}

std::shared_ptr<rx::ast::Path> makePath(const std::string& name) {
    auto path = std::make_shared<rx::ast::Path>();
    auto segment = std::make_shared<rx::ast::PathSegment>();
    segment->name = name;
    path->segments.push_back(segment);
    return path;
}

std::shared_ptr<rx::ast::TypeSyntax> makeType(const std::string& name) {
    auto result = std::make_shared<rx::ast::TypeSyntax>();
    result->kind = rx::ast::TypeSyntaxKind::Path;
    result->path = makePath(name);
    return result;
}

std::shared_ptr<rx::ast::PathExpr> makePathExpr(const std::string& name) {
    auto expr = std::make_shared<rx::ast::PathExpr>();
    expr->path = makePath(name);
    return expr;
}

std::shared_ptr<rx::ast::IntegerExpr> makeInteger(const std::string& spelling) {
    auto expr = std::make_shared<rx::ast::IntegerExpr>();
    expr->spelling = spelling;
    return expr;
}

std::shared_ptr<rx::ast::ExpressionStatement> makeStatement(
    const std::shared_ptr<rx::ast::Expr>& expr
) {
    auto statement = std::make_shared<rx::ast::ExpressionStatement>();
    statement->expression = expr;
    statement->has_semicolon = true;
    return statement;
}

std::shared_ptr<rx::ast::LetStatement> makeLet(
    const std::string& name,
    const std::shared_ptr<rx::ast::Expr>& initializer
) {
    auto result = std::make_shared<rx::ast::LetStatement>();
    result->name = name;
    result->initializer = initializer;
    return result;
}

void testStorage() {
    auto program = std::make_shared<rx::ast::Program>();

    auto structure = std::make_shared<rx::ast::StructItem>();
    structure->name = "Point";
    auto field_y = std::make_shared<rx::ast::StructField>();
    field_y->name = "y";
    field_y->type = makeType("i32");
    structure->fields.push_back(field_y);
    auto field = std::make_shared<rx::ast::StructField>();
    field->name = "x";
    field->type = makeType("i32");
    structure->fields.push_back(field);
    program->items.push_back(structure);

    auto main_function = std::make_shared<rx::ast::FunctionItem>();
    main_function->name = "main";
    main_function->body = std::make_shared<rx::ast::Block>();
    program->items.push_back(main_function);
    auto body = main_function->body;

    // 普通用户函数用于验证CallResolution的FunctionSymbolId
    auto helper = std::make_shared<rx::ast::FunctionItem>();
    helper->name = "helper";
    helper->body = std::make_shared<rx::ast::Block>();
    program->items.push_back(helper);

    // let mut p = Point { x: 10 };
    auto init = std::make_shared<rx::ast::StructInitExpr>();
    init->path = makePath("Point");
    auto init_field = std::make_shared<rx::ast::StructInitializerField>();
    init_field->name = "x";
    init_field->value = makeInteger("10");
    init->fields.push_back(init_field);
    auto init_field_y = std::make_shared<rx::ast::StructInitializerField>();
    init_field_y->name = "y";
    init_field_y->value = makeInteger("20");
    init->fields.push_back(init_field_y);
    auto let_p = makeLet("p", init);
    let_p->mutable_binding = true;
    body->statements.push_back(let_p);

    // p.x;
    auto access = std::make_shared<rx::ast::FieldAccessExpr>();
    access->base = makePathExpr("p");
    access->field = "x";
    body->statements.push_back(makeStatement(access));

    // let r = &p; *r;  显式解引用应有PlaceInfo
    auto borrow = std::make_shared<rx::ast::UnaryExpr>();
    borrow->op = rx::ast::UnaryOperator::BorrowShared;
    borrow->operand = makePathExpr("p");
    body->statements.push_back(makeLet("r", borrow));
    auto dereference = std::make_shared<rx::ast::UnaryExpr>();
    dereference->op = rx::ast::UnaryOperator::Dereference;
    dereference->operand = makePathExpr("r");
    body->statements.push_back(makeStatement(dereference));

    // let a = [1, 2];
    auto array = std::make_shared<rx::ast::ArrayListExpr>();
    array->elements.push_back(makeInteger("1"));
    array->elements.push_back(makeInteger("2"));
    body->statements.push_back(makeLet("a", array));

    // a.len();  方法语法需要保留自动共享借用计划
    auto len = std::make_shared<rx::ast::MethodCallExpr>();
    len->receiver = makePathExpr("a");
    len->method = std::make_shared<rx::ast::PathSegment>();
    len->method->name = "len";
    body->statements.push_back(makeStatement(len));

    // let z = [1; 3];
    auto repeat = std::make_shared<rx::ast::ArrayRepeatExpr>();
    repeat->element = makeInteger("1");
    repeat->count = std::make_shared<rx::ast::ConstValueSyntax>();
    repeat->count->kind = rx::ast::ConstValueKind::Integer;
    repeat->count->integer_spelling = "3";
    body->statements.push_back(makeLet("z", repeat));

    // let y = a[0usize];
    auto index = std::make_shared<rx::ast::IndexExpr>();
    index->base = makePathExpr("a");
    index->index = makeInteger("0usize");
    body->statements.push_back(makeLet("y", index));

    // print_i32(y);
    auto print = std::make_shared<rx::ast::CallExpr>();
    print->callee = makePathExpr("print_i32");
    print->arguments.push_back(makePathExpr("y"));
    body->statements.push_back(makeStatement(print));
    auto user_call = std::make_shared<rx::ast::CallExpr>();
    user_call->callee = makePathExpr("helper");
    body->statements.push_back(makeStatement(user_call));

    // if true { };
    auto conditional = std::make_shared<rx::ast::IfExpr>();
    conditional->condition = std::make_shared<rx::ast::BooleanExpr>();
    std::static_pointer_cast<rx::ast::BooleanExpr>(conditional->condition)->value = true;
    conditional->then_block = std::make_shared<rx::ast::Block>();
    body->statements.push_back(makeStatement(conditional));

    // loop { break; };
    auto loop = std::make_shared<rx::ast::LoopExpr>();
    loop->body = std::make_shared<rx::ast::Block>();
    auto break_expr = std::make_shared<rx::ast::BreakExpr>();
    loop->body->statements.push_back(makeStatement(break_expr));
    body->statements.push_back(makeStatement(loop));

    // return;
    auto return_expr = std::make_shared<rx::ast::ReturnExpr>();
    body->statements.push_back(makeStatement(return_expr));

    rx::ast::assignNodeIds(*program);
    rx::semantic::Checker checker;
    expect(checker.checkProgram(program), "checker rejected valid program");
    const auto& info = checker.getInfo();

    expect(info.symbols.hasStruct(structure->node_id), "StructId missing");
    expect(info.symbols.hasFunction(main_function->node_id), "FunctionSymbolId missing");
    expect(info.symbols.hasBinding(let_p->node_id), "BindingId missing");
    expect(info.expressions.has(access->node_id), "ExprInfo missing");
    expect(info.places.hasFieldAccess(access->node_id), "FieldAccessInfo missing");
    expect(info.places.getFieldAccess(access->node_id).field_index == 1, "field index is wrong");
    expect(info.places.hasDereference(dereference->node_id), "DereferenceInfo missing");
    expect(info.places.hasIndex(index->node_id), "IndexInfo missing");
    expect(info.places.getIndex(index->node_id).array_length == 2, "array length is wrong");
    expect(info.calls.has(print->node_id), "CallResolution missing");
    expect(info.calls.get(print->node_id).builtin == rx::semantic::BuiltinKind::PrintI32, "print builtin wrong");
    expect(info.calls.has(user_call->node_id) &&
           info.calls.get(user_call->node_id).kind == rx::semantic::CallKind::UserFunction,
           "user function CallResolution missing");
    expect(info.calls.has(len->node_id) &&
           info.calls.get(len->node_id).builtin == rx::semantic::BuiltinKind::ArrayLen,
           "ArrayLen method resolution missing");
    const rx::semantic::AdjustmentPlan* receiver_plan = info.adjustments.findPlan(
        len->node_id, rx::semantic::AdjustmentRole::MethodReceiver
    );
    expect(receiver_plan && receiver_plan->steps.size() == 1 &&
           receiver_plan->steps[0].kind == rx::semantic::AdjustmentKind::BorrowShared,
           "method receiver autoborrow missing");
    expect(info.control_flow.hasBlock(body->node_id), "BlockInfo missing");
    expect(info.control_flow.hasIf(conditional->node_id), "IfInfo missing");
    expect(info.control_flow.hasLoop(loop->node_id), "LoopInfo missing");
    expect(info.control_flow.hasBreak(break_expr->node_id), "BreakInfo missing");
    expect(info.control_flow.hasReturn(return_expr->node_id), "ReturnInfo missing");
    expect(info.aggregates.hasArray(array->node_id), "ArrayInfo missing");
    expect(info.aggregates.hasArray(repeat->node_id) &&
           info.aggregates.getArray(repeat->node_id).length == 3 &&
           info.aggregates.getArray(repeat->node_id).element_requires_copy,
           "repeated ArrayInfo missing");
    expect(info.aggregates.hasStructInit(init->node_id), "StructInitInfo missing");
    const auto& fields = info.aggregates.getStructInit(init->node_id).fields;
    expect(fields.size() == 2 && fields[0].field_index == 1 && fields[1].field_index == 0,
        "struct initializer did not preserve source order and layout indices");

    rx::semantic::StructId struct_id = info.symbols.getStructId(structure->node_id);
    expect(info.aggregates.hasTraits(struct_id), "TraitInfo missing");
    expect(info.control_flow.getBreak(break_expr->node_id).target_loop ==
           info.control_flow.getLoopId(loop->node_id), "break LoopId mismatch");
}

} // namespace

int main() {
    try {
        testStorage();
        std::cout << "SemanticInfo storage passed\n";
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
