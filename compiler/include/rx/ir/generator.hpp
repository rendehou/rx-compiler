#pragma once

#include <unordered_map>

#include "rx/ast/program.hpp"
#include "rx/ast/expression.hpp"
#include "rx/ast/statement.hpp"

#include "rx/ir/context.hpp"

namespace rx::ir {

    class IRGenerator {
    public:
        explicit IRGenerator(const semantic::SemanticInfo& info);

        // 生成整个模块
        IRModule generateProgram(const ast::Program& program);
        
    private:
        // 固定的语义信息
        const semantic::SemanticInfo& info_;

        // 正在生成的 IR 模块
        IRModule module_;

        // Ir函数编号
        std::unordered_map<semantic::FunctionSymbolId, FunctionId> functions_;


        // 第一遍收集函数签名、类型、常量等
        void collectDeclarations(const ast::Program& program);

        // 第二遍生成函数体
        void generateFunctions(const ast::Program& program);

        void generateFunction(
            const ast::FunctionItem& function,
            FunctionId id
        );

        IRResult generateBlock(
            const ast::Block& block,
            FunctionContext& context
        );

        IRResult generateStatement(
            const ast::Statement& statement,
            FunctionContext& context
        );

        IRResult generateExpr(
            const ast::Expr& expr,
            FunctionContext& context
        );

        IRResult generateInteger(
            const ast::IntegerExpr& expr,
            FunctionContext& context
        );

        IRResult generateBoolean(
            const ast::BooleanExpr& expr,
            FunctionContext& context
        );

        IRResult generatePath(
            const ast::PathExpr& expr,
            FunctionContext& context
        );

        IRResult generateUnary(
            const ast::UnaryExpr& expr,
            FunctionContext& context
        );

        IRResult generateBinary(
            const ast::BinaryExpr& expr,
            FunctionContext& context
        );

        IRResult generateCast(
            const ast::CastExpr& expr,
            FunctionContext& context
        );

        IRResult generateAssignment(
            const ast::AssignmentExpr& expr,
            FunctionContext& context
        );

        // 控制流
        IRResult generateIf(
            const ast::IfExpr& expr,
            FunctionContext& context
        );

        IRResult generateWhile(
            const ast::WhileExpr& expr,
            FunctionContext& context
        );

        IRResult generateLoop(
            const ast::LoopExpr& expr,
            FunctionContext& context
        );

        IRResult generateBreak(
            const ast::BreakExpr& expr,
            FunctionContext& context
        );

        IRResult generateContinue(
            const ast::ContinueExpr& expr,
            FunctionContext& context
        );

        IRResult generateReturn(
            const ast::ReturnExpr& expr,
            FunctionContext& context
        );

        // 调用
        IRResult generateCall(
            const ast::CallExpr& expr,
            FunctionContext& context
        );

        IRResult generateMethodCall(
            const ast::MethodCallExpr& expr,
            FunctionContext& context
        );

        // 复合类型
        IRResult generateArrayList(
            const ast::ArrayListExpr& expr,
            FunctionContext& context
        );

        IRResult generateArrayRepeat(
            const ast::ArrayRepeatExpr& expr,
            FunctionContext& context
        );

        IRResult generateStructInit(
            const ast::StructInitExpr& expr,
            FunctionContext& context
        );

        IRResult generateLet(
            const ast::LetStatement& statement,
            FunctionContext& context
        );


        //辅助函数
        // 一个操作数可能是内存位置，也可能是普通SSA值
        struct OperandResult {
            bool falls_through = true;
            bool has_place = false;
            IRPlace place;
            IRResult result;
            semantic::Type type;
        };

        // 统一执行SemanticInfo中按顺序保存的隐式调整
        OperandResult emitAdjustedOperand(
            const ast::Expr& expr,
            semantic::NodeId owner,
            semantic::AdjustmentRole role,
            std::size_t index,
            FunctionContext& context,
            bool prefer_place = false
        );

        // 在分支值已经生成后执行剩余的引用转换，不再次求值表达式
        IRValue applyValuePlan(
            IRValue value,
            const semantic::AdjustmentPlan& plan,
            FunctionContext& context
        );

        IRResult emitAdjustedValue(
            const ast::Expr& expr,
            semantic::NodeId owner,
            semantic::AdjustmentRole role,
            std::size_t index,
            FunctionContext& context
        );

        PlaceResult emitAdjustedPlace(
            const ast::Expr& expr,
            semantic::NodeId owner,
            semantic::AdjustmentRole role,
            std::size_t index,
            FunctionContext& context
        );

        // 取得一个表达式的存储位置
        PlaceResult emitPlace(
            const ast::Expr& expr,
            FunctionContext& context
        );

        // 从存储位置读取值
        IRResult emitRead(
            const IRPlace& place,
            FunctionContext& context
        );

        // 向存储位置写入值
        void emitWrite(
            const IRPlace& place,
            const IRValue& value,
            FunctionContext& context
        );

        // 显式 Clone
        IRResult emitClone(
            const IRValue& value,
            const semantic::Type& type,
            FunctionContext& context
        );

        // 通过已经解析的CallResolution统一生成调用
        IRResult emitResolvedCall(
            semantic::NodeId node,
            const ast::Expr* receiver,
            const std::vector<std::shared_ptr<ast::Expr>>& arguments,
            FunctionContext& context
        );

        // Rx 类型转换为 LLVM IR 类型
        IRType lowerType(const semantic::Type& type);

    };

}