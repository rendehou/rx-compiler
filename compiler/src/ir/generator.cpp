#include "rx/ir/generator.hpp"
#include <stdexcept>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rx::ir{

    IRGenerator::IRGenerator(const semantic::SemanticInfo& info) : info_(info) {}

    BlockId IRGenerator::currentBlock() const {
        return current_block_;
    }


    IRModule IRGenerator::generateProgram(
        const ast::Program& program
    ) {

        collectDeclarations(program);

        generateFunctions(program);

        return module_;
    }

    void IRGenerator::generateFunctions(
        const ast::Program& program
    ) {
        for (const auto& item : program.items) {
            auto function = std::dynamic_pointer_cast<ast::FunctionItem>(item);
            if (!function) {
                continue;
            }
            FunctionId id = functions_.at(function->node_id);

            generateFunction(*function, id);
        }
    }

    void IRGenerator::generateFunction(
        const ast::FunctionItem& function,
        FunctionId id
    ) {
        IRFunction& ir_function = module_.functions.at(id);

        // 获取 Semantic 保存的函数信息
        const semantic::FunctionInfo& info = info_.symbols.getFunctionByNode(function.node_id);

        FunctionContext context(
            module_,
            id,
            ir_function.return_type
        );

        // 创建入口基本块
        BlockId entry = context.builder.createBlock("entry");
        context.builder.setInsertPoint(entry);

        // 为函数参数分配存储空间
        if (info.parameter_bindings.size() != ir_function.parameters.size()) {
            throw std::runtime_error("generateFunction");
        }

        for (std::size_t i = 0; i < ir_function.parameters.size(); ++i) {

            IRValue parameter = ir_function.parameters[i];
            semantic::BindingId binding_id = info.parameter_bindings[i];

            // 为参数申请内存
            IRValue address = context.builder.createAlloca(
                parameter.type
            );

            IRPlace place;
            place.address = address;
            place.type = parameter.type;

            // 保存参数的 BindingId 对应地址
            context.locals[binding_id] = place;

            // 将参数值写入对应空间
            emitWrite(place, parameter, context);
        }

        // 生成函数体
        IRResult body = generateBlock(
            *function.body,
            context
        );

        // 函数体已经return
        if (!body.falls_through) {
            if (!context.builder.isTerminated()) {
                throw std::runtime_error("generateFunction");
            }
            return;
        }

        // 处理函数末尾的隐式返回
        if (context.return_type.kind == IRTypeKind::Void) {
            context.builder.createRet();
        }
        else {
            if (!body.has_value) {
                throw std::runtime_error("generateFunction");
            }
            context.builder.createRet(body.value);
        }
    }

    IRResult IRGenerator::generateBlock(
        const ast::Block& block,
        FunctionContext& context
    ) {
        // 按顺序生成普通语句
        for (const auto& statement : block.statements) {

            IRResult result = generateStatement(
                *statement,
                context
            );

            // return、break 等导致无法继续执行
            if (!result.falls_through) {
                return result;
            }
        }

        // 生成块末尾表达式
        if (block.tail) {
            IRResult result = generateExpr(*block.tail, context);
            if (result.falls_through && result.has_value) {
                result.value = applyAdjustment(*block.tail, result.value,
                    block.node_id, semantic::AdjustmentRole::BlockTail, 0, context);
            }
            return result;
        }

        // 没有末尾表达式，结果为 Unit
        return IRResult();
    }


    IRResult IRGenerator::generateExpr(
        const ast::Expr& expr,
        FunctionContext& context
    ) {
        switch (expr.category) {

            case ast::NodeKind::IntegerExpr:
                return generateInteger(
                    static_cast<const ast::IntegerExpr&>(expr),
                    context
                );

            case ast::NodeKind::BooleanExpr:
                return generateBoolean(
                    static_cast<const ast::BooleanExpr&>(expr),
                    context
                );

            case ast::NodeKind::UnitExpr:
                return IRResult();

            case ast::NodeKind::PathExpr:
                return generatePath(
                    static_cast<const ast::PathExpr&>(expr),
                    context
                );

            case ast::NodeKind::UnaryExpr:
                return generateUnary(
                    static_cast<const ast::UnaryExpr&>(expr),
                    context
                );

            case ast::NodeKind::BinaryExpr:
                return generateBinary(
                    static_cast<const ast::BinaryExpr&>(expr),
                    context
                );

            case ast::NodeKind::CastExpr:
                return generateCast(
                    static_cast<const ast::CastExpr&>(expr),
                    context
                );

            case ast::NodeKind::BlockExpr: {

                const ast::BlockExpr& block =
                    static_cast<const ast::BlockExpr&>(expr);

                return generateBlock(
                    *block.block,
                    context
                );
            }

            case ast::NodeKind::FieldAccessExpr:
            case ast::NodeKind::IndexExpr: {

                PlaceResult place = emitPlace(
                    expr,
                    context
                );

                if (!place.falls_through) {
                    IRResult result;
                    result.falls_through = false;
                    return result;
                }

                if (!place.has_place) {
                    throw std::runtime_error("generateExpr");
                }

                return emitRead(
                    place.place,
                    context
                );
            }

            default:
                throw std::runtime_error("generateExpr");
        }
    }


    // 按Checker保存的顺序逐步执行隐式类型调整。
    IRValue IRGenerator::applyAdjustment(
        const ast::Expr& expression,
        IRValue value,
        ast::NodeId owner,
        semantic::AdjustmentRole role,
        std::size_t index,
        FunctionContext& context
    ) {
        const semantic::AdjustmentPlan* plan = info_.adjustments.findPlan(owner, role, index);
        if (!plan) return value;

        for (std::size_t i = 0; i < plan->steps.size(); ++i) {
            const semantic::AdjustmentStep& step = plan->steps[i];
            switch (step.kind) {
                case semantic::AdjustmentKind::Deref: {
                    // Deref紧接Borrow时保留原对象地址，避免先复制聚合值。
                    bool borrow_next = i + 1 < plan->steps.size() &&
                        (plan->steps[i + 1].kind == semantic::AdjustmentKind::BorrowShared ||
                         plan->steps[i + 1].kind == semantic::AdjustmentKind::BorrowMutable);
                    if (!borrow_next) {
                        value = context.builder.createLoad(lowerType(step.target_type), value);
                    }
                    break;
                }
                case semantic::AdjustmentKind::BorrowShared:
                case semantic::AdjustmentKind::BorrowMutable:
                    // 首步借用存储位置由generateAdjustedExpr处理；临时值需要栈槽。
                    if (value.type.kind != IRTypeKind::Pointer) {
                        IRValue address = context.builder.createAlloca(lowerType(step.source_type));
                        context.builder.createStore(value, address);
                        value = address;
                    }
                    break;
                case semantic::AdjustmentKind::MutToShared:
                    // LLVM opaque pointer中权限调整不改变机器值。
                    break;
            }
        }
        return value;
    }

    // 根据调整计划判断要生成地址还是右值，避免对借用变量重复求值。
    IRResult IRGenerator::generateAdjustedExpr(
        const ast::Expr& expression,
        ast::NodeId owner,
        semantic::AdjustmentRole role,
        std::size_t index,
        FunctionContext& context
    ) {
        const semantic::AdjustmentPlan* plan = info_.adjustments.findPlan(owner, role, index);
        if (plan && !plan->steps.empty() &&
            (plan->steps.front().kind == semantic::AdjustmentKind::BorrowShared ||
             plan->steps.front().kind == semantic::AdjustmentKind::BorrowMutable) &&
            isPlaceExpression(expression)) {
            PlaceResult place = emitPlace(expression, context);
            IRResult result;
            result.falls_through = place.falls_through;
            if (!place.falls_through) return result;
            if (!place.has_place) throw std::runtime_error("generateAdjustedExpr");
            result.has_value = true;
            result.value = place.place.address;
            return result; // 地址即是&/&mut的LLVM表示
        }
        IRResult result = generateExpr(expression, context);
        if (result.falls_through && result.has_value) {
            result.value = applyAdjustment(expression, result.value, owner, role, index, context);
        }
        return result;
    }

    IRType IRGenerator::lowerType(
        const semantic::Type& type
    ) {
        IRType result;

        switch (type.kind) {

            case semantic::TypeKind::I32:
            case semantic::TypeKind::U32:
            case semantic::TypeKind::ISize:
            case semantic::TypeKind::USize:
                result.kind = IRTypeKind::Integer;
                result.bits = 32;
                break;

            case semantic::TypeKind::Bool:
                result.kind = IRTypeKind::Integer;
                result.bits = 1;
                break;

            case semantic::TypeKind::Unit:
            case semantic::TypeKind::Never:
                result.kind = IRTypeKind::Void;
                break;

            case semantic::TypeKind::Struct:
                result.kind = IRTypeKind::NamedStruct;
                result.name = type.struct_name;
                break;

            case semantic::TypeKind::Reference:
            case semantic::TypeKind::Box:
            case semantic::TypeKind::Vec:
                result.kind = IRTypeKind::Pointer;
                break;

            case semantic::TypeKind::Array:
                result.kind = IRTypeKind::Array;
                result.element = std::make_shared<IRType>(
                    lowerType(*type.inner)
                );
                result.length = type.array_length;
                break;

            default:
                throw std::runtime_error("lowerType");
        }

        return result;
    }


    void IRGenerator::collectDeclarations(
        const ast::Program& program
    ) {
        // 清空上一轮生成的数据,ir程序可能多轮
        functions_.clear();
        module_.type_defs.clear();
        module_.functions.clear();
        module_.globals.clear();

        // 收集结构体类型定义
        for (const auto& item : program.items) {

            auto structure = std::dynamic_pointer_cast<ast::StructItem>(item);

            if (!structure) {
                continue;
            }

            IRTypeDef type_def;
            type_def.name = structure->name;

            // 收集结构体字段类型
            for (const auto& field : structure->fields) {

                semantic::Type field_type = 
                semantic::resolveType(
                        field->type,
                        structure->name
                    );

                type_def.fields.push_back(
                    lowerType(field_type)
                );
            }

            module_.type_defs.push_back(type_def);
        }

        // 收集普通函数签名
        for (const auto& item : program.items) {

            auto function = std::dynamic_pointer_cast<ast::FunctionItem>(item);

            if (!function) {
                continue;
            }

            IRFunction ir_function;

            // 保存函数名称
            ir_function.name = function->name;

            // 解析返回类型
            semantic::Type return_type = function->return_type
                ? semantic::resolveType(function->return_type)
                : semantic::Type::makeUnit();

            ir_function.return_type = lowerType(return_type);

            // 收集参数
            for (std::size_t i = 0; i < function->parameters.size(); ++i) {

                const auto& parameter = function->parameters[i];

                semantic::Type parameter_type = semantic::resolveType(parameter->type);

                IRValue ir_parameter;
                ir_parameter.kind = IRValueKind::Parameter;
                ir_parameter.type = lowerType(parameter_type);
                ir_parameter.id = i;

                ir_function.parameters.push_back(ir_parameter);
            }

            // 分配 FunctionId
            FunctionId id = module_.functions.size();

            // 记录 AST 函数和 IR 函数的对应关系
            functions_[function->node_id] = id;

            // 保存函数
            module_.functions.push_back(ir_function);
        }
    }


    IRResult IRGenerator::generateInteger(
        const ast::IntegerExpr& expr,
        FunctionContext& context
    ) {
        // 获取 Semantic 已经确定的整数类型
        IRType type = lowerType(
            info_.expressions.get(expr.node_id).type
        );
        std::string spelling = expr.spelling;

        const std::string suffixes[] = {
            "usize", "isize", "i32", "u32"
        };

        for (const std::string& suffix : suffixes) {
            if (spelling.size() >= suffix.size() &&
                spelling.compare(
                    spelling.size() - suffix.size(),
                    suffix.size(),
                    suffix
                ) == 0) {

                spelling.erase(spelling.size() - suffix.size());
                break;
            }
        }

        std::string digits;

        for (char c : spelling) {
            if (c != '_') {
                digits.push_back(c);
            }
        }

        // 根据前缀判断进制
        int base = 10;

        if (digits.size() > 2 && digits[0] == '0') {
            if (digits[1] == 'x' || digits[1] == 'X') {
                base = 16;
                digits.erase(0, 2);
            }
            else if (digits[1] == 'b' || digits[1] == 'B') {
                base = 2;
                digits.erase(0, 2);
            }
            else if (digits[1] == 'o' || digits[1] == 'O') {
                base = 8;
                digits.erase(0, 2);
            }
        }

        // 解析整数数值
        std::size_t position = 0;
        unsigned long long number = 0;

        try {
            number = std::stoull(digits, &position, base);
        }
        catch (...) {
            throw std::runtime_error("generateInteger");
        }

        if (digits.empty() ||
            position != digits.size() ||
            number > 0xFFFFFFFFULL) {
            throw std::runtime_error("generateInteger");
        }

        // 构造整数常量
        IRValue value;
        value.kind = IRValueKind::IntegerConstant;
        value.type = type;
        value.integer = static_cast<std::int64_t>(number);

        // 返回表达式结果
        IRResult result;
        result.has_value = true;
        result.value = value;

        return result;
    }


    IRResult IRGenerator::generateBoolean(
        const ast::BooleanExpr& expr,
        FunctionContext& context
    ) {
        // bool 在 LLVM IR 中是 i1
        IRType type;
        type.kind = IRTypeKind::Integer;
        type.bits = 1;

        // 创建布尔常量
        IRValue value;
        value.kind = IRValueKind::IntegerConstant;
        value.type = type;
        value.integer = expr.value ? 1 : 0;

        IRResult result;
        result.has_value = true;
        result.value = value;

        return result;
    }


    IRResult IRGenerator::generatePath(
        const ast::PathExpr& expr,
        FunctionContext& context
    ) {
        // 根据 NodeId 找到 BindingId
        semantic::BindingId binding_id =
            info_.symbols.getBindingId(expr.node_id);

        // 根据 BindingId 获取变量存储位置
        const IRPlace& place = context.locals.at(binding_id);

        // 读取变量的值
        return emitRead(place, context);
    }


    IRResult IRGenerator::generateLet(
        const ast::LetStatement& statement,
        FunctionContext& context
    ) {
        // 获取变量 BindingId
        semantic::BindingId binding_id =
            info_.symbols.getBindingId(statement.node_id);

        // 获取变量类型
        const semantic::Type& variable_type =
            info_.symbols.getBinding(binding_id).type;

        IRType type = lowerType(variable_type);

        // Unit没有可分配的IR存储类型
        if (type.kind == IRTypeKind::Void) {
            throw std::runtime_error("generateLet");
        }

        // 生成初始化表达式
        IRResult initializer;

        if (statement.initializer) {
            initializer = generateExpr(
                *statement.initializer,
                context
            );

            if (!initializer.falls_through) {
                return initializer;
            }

            if (!initializer.has_value) {
                throw std::runtime_error("generateLet");
            }
        }

        // 分配变量存储空间
        IRValue address = context.builder.createAlloca(type);

        IRPlace place;
        place.address = address;
        place.type = type;

        // 保存变量的存储位置
        context.locals[binding_id] = place;

        // 写入初始化值
        if (statement.initializer) {
            emitWrite(
                place,
                applyAdjustment(*statement.initializer, initializer.value,
                    statement.node_id, semantic::AdjustmentRole::LetInitializer, 0, context),
                context
            );
        }

        // let语句自身不产生值
        return IRResult();
    }


    IRResult IRGenerator::generateUnary(
        const ast::UnaryExpr& expr,
        FunctionContext& context
    ) {
        // 先生成操作数
        IRResult operand = generateExpr(*expr.operand, context);

        if (!operand.falls_through) {
            return operand;
        }

        if (!operand.has_value) {
            throw std::runtime_error("generateUnary");
        }

        IRValue result_value;
        operand.value = applyAdjustment(*expr.operand, operand.value,
            expr.node_id, semantic::AdjustmentRole::UnaryOperand, 0, context);

        switch (expr.op) {

            case ast::UnaryOperator::Negate: {
                // -x 相当于 0 - x
                IRValue zero;
                zero.kind = IRValueKind::IntegerConstant;
                zero.type = operand.value.type;
                zero.integer = 0;

                result_value = context.builder.createBinary(
                    IROpcode::Sub,
                    zero,
                    operand.value
                );
                break;
            }

            case ast::UnaryOperator::Not: {
                // bool: xor 1
                // integer: xor -1，翻转所有位
                IRValue mask;
                mask.kind = IRValueKind::IntegerConstant;
                mask.type = operand.value.type;

                mask.integer = operand.value.type.bits == 1 ? 1 : -1;

                result_value = context.builder.createBinary(
                    IROpcode::Xor,
                    operand.value,
                    mask
                );
                break;
            }

            case ast::UnaryOperator::Dereference:
            case ast::UnaryOperator::BorrowShared:
            case ast::UnaryOperator::BorrowMutable:
                throw std::runtime_error("generateUnary");

            default:
                throw std::runtime_error("generateUnary");
        }

        IRResult result;
        result.has_value = true;
        result.value = result_value;

        return result;
    }

    IRResult IRGenerator::generateCast(
        const ast::CastExpr& expr,
        FunctionContext& context
    ) {
        // 生成源表达式
        IRResult source = generateExpr(*expr.value, context);

        if (!source.falls_through) {
            return source;
        }

        if (!source.has_value) {
            throw std::runtime_error("generateCast");
        }

        // 获取 Semantic 已经确定的源类型与目标类型
        // 显式转换的类型和指令种类由OperationInfo提供。
        const semantic::CastInfo& operation = info_.operations.getCast(expr.node_id);
        IRType target_ir_type = lowerType(operation.target_type);
        IRValue value = source.value;
        switch (operation.kind) {
            case semantic::CastKind::NoOp:
                value.type = target_ir_type;
                break;
            case semantic::CastKind::Trunc:
                value = context.builder.createCast(IROpcode::Trunc, value, target_ir_type);
                break;
            case semantic::CastKind::ZeroExtend:
                value = context.builder.createCast(IROpcode::ZExt, value, target_ir_type);
                break;
            case semantic::CastKind::SignExtend:
                value = context.builder.createCast(IROpcode::SExt, value, target_ir_type);
                break;
        }

        IRResult result;
        result.has_value = true;
        result.value = value;

        return result;
    }

    IRResult IRGenerator::generateBinary(
        const ast::BinaryExpr& expr,
        FunctionContext& context
    ) {
        const semantic::BinaryInfo& operation = info_.operations.getBinary(expr.node_id);

        // 先生成左操作数
        IRResult left = generateExpr(*expr.left, context);

        if (!left.falls_through) {
            return left;
        }

        if (!left.has_value) {
            throw std::runtime_error("generateBinary");
        }

        // 逻辑与、逻辑或需要短路求值
        if (expr.op == ast::BinaryOperator::LogicalAnd || expr.op == ast::BinaryOperator::LogicalOr) {

            IRType bool_type;
            bool_type.kind = IRTypeKind::Integer;
            bool_type.bits = 1;

            IRValue short_value;
            short_value.kind = IRValueKind::IntegerConstant;
            short_value.type = bool_type;
            short_value.integer = expr.op == ast::BinaryOperator::LogicalOr ? 1 : 0;

            BlockId left_block = context.builder.currentBlock();
            BlockId right_block = context.builder.createBlock("logic.right");
            BlockId merge_block = context.builder.createBlock("logic.end");

            if (expr.op == ast::BinaryOperator::LogicalAnd) {
                context.builder.createCondBr(
                    left.value,
                    right_block,
                    merge_block
                );
            }
            else {
                context.builder.createCondBr(
                    left.value,
                    merge_block,
                    right_block
                );
            }

            // 只在需要的时候生成右侧表达式
            context.builder.setInsertPoint(right_block);

            IRResult right = generateExpr(*expr.right, context);

            std::vector<IRPhiIncoming> incoming;

            // 短路路径直接产生 false 或 true
            IRPhiIncoming short_incoming;
            short_incoming.value = short_value;
            short_incoming.block = left_block;
            incoming.push_back(short_incoming);

            // 右侧正常结束时，加入右侧结果
            if (right.falls_through) {
                if (!right.has_value) {
                    throw std::runtime_error("generateBinary");
                }

                BlockId right_end = context.builder.currentBlock();

                context.builder.createBr(merge_block);

                IRPhiIncoming right_incoming;
                right_incoming.value = right.value;
                right_incoming.block = right_end;

                incoming.push_back(right_incoming);
            }

            // 合并控制流
            context.builder.setInsertPoint(merge_block);

            IRValue value = context.builder.createPhi(
                bool_type,
                incoming
            );

            IRResult result;
            result.has_value = true;
            result.value = value;

            return result;
        }

        // 生成普通二元运算的右操作数
        IRResult right = generateExpr(*expr.right, context);

        if (!right.falls_through) {
            return right;
        }

        if (!right.has_value) {
            throw std::runtime_error("generateBinary");
        }

        IRValue left_value = left.value;
        IRValue right_value = right.value;

        left_value = applyAdjustment(*expr.left, left_value, expr.node_id,
            semantic::AdjustmentRole::BinaryLeft, 0, context);
        right_value = applyAdjustment(*expr.right, right_value, expr.node_id,
            semantic::AdjustmentRole::BinaryRight, 0, context);

        IRValue value;
        IROpcode opcode = IROpcode::Add;
        IRPredicate predicate = IRPredicate::EQ;

        bool is_comparison = false;
        bool is_signed = operation.is_signed;

        switch (expr.op) {

            case ast::BinaryOperator::Add:
                opcode = IROpcode::Add;
                break;

            case ast::BinaryOperator::Subtract:
                opcode = IROpcode::Sub;
                break;

            case ast::BinaryOperator::Multiply:
                opcode = IROpcode::Mul;
                break;

            case ast::BinaryOperator::Divide:
                opcode = is_signed ?
                    IROpcode::SDiv : IROpcode::UDiv;
                break;

            case ast::BinaryOperator::Remainder:
                opcode = is_signed ?
                    IROpcode::SRem : IROpcode::URem;
                break;

            case ast::BinaryOperator::BitAnd:
                opcode = IROpcode::And;
                break;

            case ast::BinaryOperator::BitOr:
                opcode = IROpcode::Or;
                break;

            case ast::BinaryOperator::BitXor:
                opcode = IROpcode::Xor;
                break;

            case ast::BinaryOperator::ShiftLeft:
                opcode = IROpcode::Shl;
                break;

            case ast::BinaryOperator::ShiftRight:
                opcode = is_signed ?
                    IROpcode::AShr : IROpcode::LShr;
                break;

            case ast::BinaryOperator::Equal:
                is_comparison = true;
                predicate = IRPredicate::EQ;
                break;

            case ast::BinaryOperator::NotEqual:
                is_comparison = true;
                predicate = IRPredicate::NE;
                break;

            case ast::BinaryOperator::Less:
                is_comparison = true;
                predicate = is_signed ?
                    IRPredicate::SLT : IRPredicate::ULT;
                break;

            case ast::BinaryOperator::LessEqual:
                is_comparison = true;
                predicate = is_signed ?
                    IRPredicate::SLE : IRPredicate::ULE;
                break;

            case ast::BinaryOperator::Greater:
                is_comparison = true;
                predicate = is_signed ?
                    IRPredicate::SGT : IRPredicate::UGT;
                break;

            case ast::BinaryOperator::GreaterEqual:
                is_comparison = true;
                predicate = is_signed ?
                    IRPredicate::SGE : IRPredicate::UGE;
                break;

            default:
                throw std::runtime_error("generateBinary");
        }

        if (is_comparison) {
            value = context.builder.createICmp(
                predicate,
                left_value,
                right_value
            );
        }
        else {
            value = context.builder.createBinary(
                opcode,
                left_value,
                right_value
            );
        }

        IRResult result;
        result.has_value = true;
        result.value = value;

        return result;
    }


    IRResult IRGenerator::generateReturn(
        const ast::ReturnExpr& expr,
        FunctionContext& context
    ) {
        IRResult result;
        result.falls_through = false;

        // return;
        if (!expr.value) {
            context.builder.createRet();
            return result;
        }

        // return value;
        IRResult value = generateExpr(
            *expr.value,
            context
        );

        // 如果返回值表达式本身已经终结
        if (!value.falls_through) {
            return value;
        }

        // Unit 类型不需要传递实际的 SSA 值
        if (context.return_type.kind == IRTypeKind::Void) {
            context.builder.createRet();
            return result;
        }

        if (!value.has_value) {
            throw std::runtime_error("generateReturn");
        }

        context.builder.createRet(
            applyAdjustment(*expr.value, value.value, expr.node_id,
                semantic::AdjustmentRole::ReturnValue, 0, context)
        );

        return result;
    }


    IRResult IRGenerator::generateAssignment(
        const ast::AssignmentExpr& expr,
        FunctionContext& context
    ) {
        // 获取赋值目标的地址
        PlaceResult place = emitPlace(
            *expr.place,
            context
        );

        if (!place.falls_through) {
            IRResult result;
            result.falls_through = false;
            return result;
        }

        if (!place.has_place) {
            throw std::runtime_error("generateAssignment");
        }

        // 对于复合赋值，先读取旧值
        IRResult old_value;

        if (expr.op != ast::AssignmentOperator::Assign) {
            old_value = emitRead(place.place, context);
        }

        // 生成右侧表达式
        IRResult right = generateExpr(
            *expr.value,
            context
        );

        if (!right.falls_through) {
            return right;
        }

        if (!right.has_value) {
            throw std::runtime_error("generateAssignment");
        }

        // 普通赋值
        if (expr.op == ast::AssignmentOperator::Assign) {
            emitWrite(
                place.place,
                applyAdjustment(*expr.value, right.value, expr.node_id,
                    semantic::AdjustmentRole::AssignmentValue, 0, context),
                context
            );

            return IRResult();
        }

        const semantic::AssignmentInfo& operation = info_.operations.getAssignment(expr.node_id);
        IRValue right_value = applyAdjustment(*expr.value, right.value,
            expr.node_id, semantic::AdjustmentRole::AssignmentValue, 0, context);

        IROpcode opcode = IROpcode::Add;
        bool is_signed = operation.is_signed;

        switch (expr.op) {

            case ast::AssignmentOperator::Add:
                opcode = IROpcode::Add;
                break;

            case ast::AssignmentOperator::Subtract:
                opcode = IROpcode::Sub;
                break;

            case ast::AssignmentOperator::Multiply:
                opcode = IROpcode::Mul;
                break;

            case ast::AssignmentOperator::Divide:
                opcode = is_signed ?
                    IROpcode::SDiv : IROpcode::UDiv;
                break;

            case ast::AssignmentOperator::Remainder:
                opcode = is_signed ?
                    IROpcode::SRem : IROpcode::URem;
                break;

            case ast::AssignmentOperator::BitAnd:
                opcode = IROpcode::And;
                break;

            case ast::AssignmentOperator::BitOr:
                opcode = IROpcode::Or;
                break;

            case ast::AssignmentOperator::BitXor:
                opcode = IROpcode::Xor;
                break;

            case ast::AssignmentOperator::ShiftLeft:
                opcode = IROpcode::Shl;
                break;

            case ast::AssignmentOperator::ShiftRight:
                opcode = is_signed ?
                    IROpcode::AShr : IROpcode::LShr;
                break;

            default:
                throw std::runtime_error("generateAssignment");
        }

        // 生成复合运算
        IRValue value = context.builder.createBinary(
            opcode,
            old_value.value,
            right_value
        );

        // 写回原来的地址
        emitWrite(
            place.place,
            value,
            context
        );

        // 赋值表达式结果是 Unit
        return IRResult();
    }


    bool sameIRType( //判断是不是相同的ir类型
        const IRType& left,
        const IRType& right
    ) {
        if (left.kind != right.kind) {
            return false;
        }

        switch (left.kind) {

            case IRTypeKind::Integer:
                return left.bits == right.bits;

            case IRTypeKind::NamedStruct:
                return left.name == right.name;

            case IRTypeKind::Array:
                return left.length == right.length &&
                    left.element && right.element &&
                    sameIRType(*left.element, *right.element);

            case IRTypeKind::LiteralStruct:
                if (left.fields.size() != right.fields.size()) {
                    return false;
                }
                for (std::size_t i = 0; i < left.fields.size(); ++i) {
                    if (!sameIRType( left.fields[i], right.fields[i])) {
                        return false;
                    }
                }
                return true;

            default:
                return true;
        }
    }

    

    bool isPlaceExpression(const ast::Expr& expr) {//是否可以存储

        switch (expr.category) {
            case ast::NodeKind::PathExpr:
            case ast::NodeKind::FieldAccessExpr:
            case ast::NodeKind::IndexExpr:
                return true;

            case ast::NodeKind::UnaryExpr:
                return static_cast<const ast::UnaryExpr&>(expr).op == ast::UnaryOperator::Dereference;

            default:
                return false;
        }
    }



    PlaceResult IRGenerator::emitPlace(
        const ast::Expr& expr,
        FunctionContext& context
    ) {
        PlaceResult result;

        // 普通变量
        if (expr.category == ast::NodeKind::PathExpr) {

            const ast::PathExpr& path = static_cast<const ast::PathExpr&>(expr);

            semantic::BindingId binding_id = info_.symbols.getBindingId(path.node_id);

            result.place = context.locals.at(binding_id);
            result.has_place = true;

            return result;
        }

        // 解引用
        if (expr.category == ast::NodeKind::UnaryExpr) {

            const ast::UnaryExpr& unary = static_cast<const ast::UnaryExpr&>(expr);

            if (unary.op != ast::UnaryOperator::Dereference || !unary.operand) {
                throw std::runtime_error("emitPlace");
            }

            IRResult pointer = generateExpr(
                *unary.operand,
                context
            );

            if (!pointer.falls_through) {
                result.falls_through = false;
                return result;
            }

            if (!pointer.has_value || pointer.value.type.kind != IRTypeKind::Pointer) {
                throw std::runtime_error("emitPlace");
            }

            result.place.address = pointer.value;
            result.place.type = lowerType(
                info_.expressions.get(expr.node_id).type
            );

            result.has_place = true;

            return result;
        }

        // 结构体字段
        if (expr.category == ast::NodeKind::FieldAccessExpr) {

            const ast::FieldAccessExpr& field = static_cast<const ast::FieldAccessExpr&>(expr);

            if (!field.base) {
                throw std::runtime_error("emitPlace");
            }

            semantic::Type base_type = info_.expressions.get(field.base->node_id).type;
            std::size_t derefs = info_.access_adjustments.at(expr.node_id).base_derefs;

            IRValue base_address;

            // 直接访问结构体
            if (derefs == 0) {

                if (isPlaceExpression(*field.base)) {

                    PlaceResult base = emitPlace(
                        *field.base,
                        context
                    );

                    if (!base.falls_through) {
                        return base;
                    }

                    base_address = base.place.address;
                }
                else {
                    IRResult base = generateExpr(
                        *field.base,
                        context
                    );

                    if (!base.falls_through) {
                        result.falls_through = false;
                        return result;
                    }

                    if (!base.has_value) {
                        throw std::runtime_error("emitPlace");
                    }

                    base_address = context.builder.createAlloca(
                        lowerType(base_type)
                    );

                    context.builder.createStore(
                        base.value,
                        base_address
                    );
                }
            }
            else {

                // 引用或 Box 自动解引用
                IRResult base = generateExpr(
                    *field.base,
                    context
                );

                if (!base.falls_through) {
                    result.falls_through = false;
                    return result;
                }

                if (!base.has_value || base.value.type.kind != IRTypeKind::Pointer) {
                    throw std::runtime_error("emitPlace");
                }

                base_address = base.value;

                for (std::size_t i = 0; i < derefs; ++i) {
                    base_type = *base_type.inner;
                    if (i + 1 < derefs) {
                        base_address = context.builder.createLoad(
                            lowerType(base_type),
                            base_address
                        );
                    }
                }
            }

            // 查找结构体信息
            const semantic::StructInfo* struct_info = nullptr;

            for (const auto& entry : info_.structs) {

                if (entry.second.name == base_type.struct_name) {
                    struct_info = &entry.second;
                    break;
                }
            }

            if (!struct_info) {
                throw std::runtime_error("emitPlace");
            }

            // 查找字段
            const semantic::StructFieldInfo* field_info = nullptr;

            for (const auto& item : struct_info->fields) {

                if (item.name == field.field) {
                    field_info = &item;
                    break;
                }
            }

            if (!field_info) {
                throw std::runtime_error("emitPlace");
            }

            // GEP 索引，其中第0个是field_index
            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;

            IRValue index;
            index.kind = IRValueKind::IntegerConstant;
            index.type.kind = IRTypeKind::Integer;
            index.type.bits = 32;
            index.integer = static_cast<std::int64_t>(field_info->index);

            result.place.address = context.builder.createGEP(
                lowerType(base_type),
                base_address,
                {zero, index}
            );

            result.place.type = lowerType(field_info->type);
            result.has_place = true;

            return result;
        }

        // 数组索引
        if (expr.category == ast::NodeKind::IndexExpr) {

            const ast::IndexExpr& index_expr = static_cast<const ast::IndexExpr&>(expr);

            if (!index_expr.base || !index_expr.index) {
                throw std::runtime_error("emitPlace");
            }

            semantic::Type base_type = info_.expressions.get(index_expr.base->node_id).type;
            const semantic::AccessAdjustments& adjustments = info_.access_adjustments.at(expr.node_id);
            std::size_t derefs = adjustments.base_derefs;
            if (adjustments.is_vec) {
                throw std::runtime_error("emitPlace");
            }

            IRValue base_address;

            // 直接访问数组
            if (derefs == 0) {

                if (isPlaceExpression(*index_expr.base)) {

                    PlaceResult base = emitPlace(
                        *index_expr.base,
                        context
                    );

                    if (!base.falls_through) {
                        return base;
                    }

                    base_address = base.place.address;
                }
                else {

                    IRResult base = generateExpr(
                        *index_expr.base,
                        context
                    );

                    if (!base.falls_through) {
                        result.falls_through = false;
                        return result;
                    }

                    if (!base.has_value) {
                        throw std::runtime_error("emitPlace");
                    }

                    base_address = context.builder.createAlloca(
                        lowerType(base_type)
                    );

                    context.builder.createStore(
                        base.value,
                        base_address
                    );
                }
            }
            else {

                // 处理引用或 Box 指向的数组
                IRResult base = generateExpr(
                    *index_expr.base,
                    context
                );

                if (!base.falls_through) {
                    result.falls_through = false;
                    return result;
                }

                if (!base.has_value || base.value.type.kind != IRTypeKind::Pointer) {
                    throw std::runtime_error("emitPlace");
                }

                base_address = base.value;

                for (std::size_t i = 0; i < derefs; ++i) {
                    base_type = *base_type.inner;
                    if (i + 1 < derefs) {
                        base_address = context.builder.createLoad(
                            lowerType(base_type),
                            base_address
                        );
                    }
                }
            }

            if (!base_type.inner) {
                throw std::runtime_error("emitPlace");
            }

            // 生成索引
            IRResult index = generateExpr(
                *index_expr.index,
                context
            );

            if (!index.falls_through) {
                result.falls_through = false;
                return result;
            }

            if (!index.has_value) {
                throw std::runtime_error("emitPlace");
            }

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;

            result.place.address = context.builder.createGEP(
                lowerType(base_type),
                base_address,
                {zero, index.value}
            );

            result.place.type = lowerType(*base_type.inner);
            result.has_place = true;

            return result;
        }

        throw std::runtime_error("emitPlace");
    }

    IRResult IRGenerator::emitRead(
        const IRPlace& place,
        FunctionContext& context
    ) {
        if (place.address.type.kind != IRTypeKind::Pointer || place.type.kind == IRTypeKind::Void) {
            throw std::runtime_error("emitRead");
        }

        IRValue value = context.builder.createLoad(
            place.type,
            place.address
        );

        IRResult result;
        result.has_value = true;
        result.value = value;

        return result;
    }

    void IRGenerator::emitWrite(
        const IRPlace& place,
        const IRValue& value,
        FunctionContext& context
    ) {
        context.builder.createStore(
            value,
            place.address
        );
    }

    IRResult IRGenerator::emitClone(
        const IRValue& value,
        const semantic::Type& type,
        FunctionContext& context
    ) {
        IRResult result;

        IRType ir_type = lowerType(type);

        if (type.isUnit()) {
            return result;
        }

        if (type.isNever() || type.isError() || !sameIRType(value.type, ir_type)) {
            throw std::runtime_error("emitClone");
        }

        // 基本类型和共享引用直接复制
        if (type.isInteger() || type.isBool()) {
            result.has_value = true;
            result.value = value;
            return result;
        }

        if (type.isReference()) {
            result.has_value = true;
            result.value = value;
            return result;
        }

        // 数组,逐个 Clone 元素
        if (type.isArray()) {
            IRType element_type = lowerType(*type.inner);
            if (element_type.kind == IRTypeKind::Void) {
                throw std::runtime_error("emitClone");
            }
            // 保存源数组
            IRValue source_address = context.builder.createAlloca(ir_type);
            context.builder.createStore(
                value,
                source_address
            );

            // 创建目标数组
            IRValue target_address = context.builder.createAlloca(ir_type);

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;

            // 逐个复制元素
            for (std::uint64_t i = 0; i < type.array_length; ++i) {

                IRValue index;
                index.kind = IRValueKind::IntegerConstant;
                index.type.kind = IRTypeKind::Integer;
                index.type.bits = 32;
                index.integer = static_cast<std::int64_t>(i);

                IRValue source_element = context.builder.createGEP(
                    ir_type,
                    source_address,
                    {zero, index}
                );

                IRValue element_value = context.builder.createLoad(
                    element_type,
                    source_element
                );

                IRResult cloned = emitClone(
                    element_value,
                    *type.inner,
                    context
                );

                if (!cloned.falls_through || !cloned.has_value) {
                    throw std::runtime_error("emitClone");
                }

                IRValue target_element = context.builder.createGEP(
                    ir_type,
                    target_address,
                    {zero, index}
                );

                context.builder.createStore(
                    cloned.value,
                    target_element
                );
            }

            result.value = context.builder.createLoad(
                ir_type,
                target_address
            );

            result.has_value = true;
            return result;
        }

        // Struct,逐个 Clone 字段
        if (type.isStruct()) {

            const semantic::StructInfo* struct_info = nullptr;

            for (const auto& entry : info_.structs) {

                if (entry.second.name == type.struct_name) {
                    struct_info = &entry.second;
                    break;
                }
            }

            if (!struct_info) {
                throw std::runtime_error("emitClone");
            }

            IRValue source_address = context.builder.createAlloca(ir_type);

            context.builder.createStore(
                value,
                source_address
            );

            IRValue target_address = context.builder.createAlloca(ir_type);

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;

            for (const auto& field : struct_info->fields) {

                IRType field_type = lowerType(field.type);

                if (field_type.kind == IRTypeKind::Void) {
                    throw std::runtime_error("emitClone");
                }

                IRValue index;
                index.kind = IRValueKind::IntegerConstant;
                index.type.kind = IRTypeKind::Integer;
                index.type.bits = 32;
                index.integer = static_cast<std::int64_t>(field.index);

                IRValue source_field = context.builder.createGEP(
                    ir_type,
                    source_address,
                    {zero, index}
                );

                IRValue field_value = context.builder.createLoad(
                    field_type,
                    source_field
                );

                IRResult cloned = emitClone(
                    field_value,
                    field.type,
                    context
                );

                if (!cloned.falls_through || !cloned.has_value) {
                    throw std::runtime_error("emitClone");
                }

                IRValue target_field = context.builder.createGEP(
                    ir_type,
                    target_address,
                    {zero, index}
                );

                context.builder.createStore(
                    cloned.value,
                    target_field
                );
            }

            result.value = context.builder.createLoad(
                ir_type,
                target_address
            );

            result.has_value = true;
            return result;
        }

        // (Box和Vec需要Runtime) TBD
        throw std::runtime_error("emitClone");
    }
}