#include "ir/generator.hpp"
#include <stdexcept>

namespace rx::ir{

    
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
                if (!type.inner) {
                    throw std::runtime_error("lowerType");
                }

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
            info_.expr_types.at(expr.node_id)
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
            info_.bindings.at(expr.node_id);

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
            info_.bindings.at(statement.node_id);

        // 获取变量类型
        const semantic::Type& variable_type =
            info_.binding_types.at(binding_id);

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
                initializer.value,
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
        if (!expr.operand) {
            throw std::runtime_error("generateUnary");
        }

        // 先生成操作数
        IRResult operand = generateExpr(*expr.operand, context);

        if (!operand.falls_through) {
            return operand;
        }

        if (!operand.has_value) {
            throw std::runtime_error("generateUnary");
        }

        IRValue result_value;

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
        if (!expr.value) {
            throw std::runtime_error("generateCast");
        }

        // 生成源表达式
        IRResult source = generateExpr(*expr.value, context);

        if (!source.falls_through) {
            return source;
        }

        if (!source.has_value) {
            throw std::runtime_error("generateCast");
        }

        // 获取 Semantic 已经确定的源类型与目标类型
        const semantic::Type& source_type = info_.expr_types.at(expr.value->node_id);

        const semantic::Type& target_type = info_.expr_types.at(expr.node_id);

        IRType target_ir_type = lowerType(target_type);
        IRValue value = source.value;

        unsigned source_bits = value.type.bits;
        unsigned target_bits = target_ir_type.bits;

        // 位宽相同，不需要生成转换指令
        if (source_bits == target_bits) {
            value.type = target_ir_type;
        }

        // 扩展位宽，sext与zext
        else if (source_bits < target_bits) {

            IROpcode opcode = source_type.isSignedInteger() ? IROpcode::SExt : IROpcode::ZExt;
            value = context.builder.createCast(
                opcode,
                value,
                target_ir_type
            );
        }

        // trunc保留低位
        else {
            value = context.builder.createCast(
                IROpcode::Trunc,
                value,
                target_ir_type
            );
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
        if (!expr.left || !expr.right) {
            throw std::runtime_error("generateBinary");
        }

        // 获取左右操作数的语义类型
        semantic::Type left_type = info_.expr_types.at(expr.left->node_id);

        semantic::Type right_type = info_.expr_types.at(expr.right->node_id);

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

        // 算术、位运算允许一层共享引用
        if (left_type.isReference() && !left_type.mutable_reference &&
            left_type.inner && (left_type.inner->isInteger() ||
            left_type.inner->isBool())) {

            left_value = context.builder.createLoad(
                lowerType(*left_type.inner),
                left_value
            );

            left_type = *left_type.inner;
        }

        if (right_type.isReference() && !right_type.mutable_reference &&
            right_type.inner && (right_type.inner->isInteger() ||
            right_type.inner->isBool())) {

            right_value = context.builder.createLoad(
                lowerType(*right_type.inner),
                right_value
            );

            right_type = *right_type.inner;
        }

        // 比较操作允许自动解引用引用
        if (expr.op == ast::BinaryOperator::Equal ||
            expr.op == ast::BinaryOperator::NotEqual ||
            expr.op == ast::BinaryOperator::Less ||
            expr.op == ast::BinaryOperator::LessEqual ||
            expr.op == ast::BinaryOperator::Greater ||
            expr.op == ast::BinaryOperator::GreaterEqual) {

            while (left_type.isReference() && left_type.inner) {
                left_value = context.builder.createLoad(
                    lowerType(*left_type.inner),
                    left_value
                );
                left_type = *left_type.inner;
            }

            while (right_type.isReference() && right_type.inner) {
                right_value = context.builder.createLoad(
                    lowerType(*right_type.inner),
                    right_value
                );
                right_type = *right_type.inner;
            }
        }

        // 当前普通运算要求两个操作数都是整数或 bool
        if ((!left_type.isInteger() && !left_type.isBool()) ||
            (!right_type.isInteger() && !right_type.isBool())) {
            throw std::runtime_error("generateBinary");
        }

        IRValue value;
        IROpcode opcode = IROpcode::Add;
        IRPredicate predicate = IRPredicate::EQ;

        bool is_comparison = false;
        bool is_signed = left_type.isSignedInteger();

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
            if (left_type != right_type || (!left_type.isInteger() && !left_type.isBool())) {
                throw std::runtime_error("generateBinary");
            }

            value = context.builder.createICmp(
                predicate,
                left_value,
                right_value
            );
        }
        else {
            if (left_value.type.kind != IRTypeKind::Integer ||
                right_value.type.kind != IRTypeKind::Integer ||
                left_value.type.bits != right_value.type.bits) {
                throw std::runtime_error("generateBinary");
            }

            // 移位操作允许左右两侧语义类型不同
            if (expr.op != ast::BinaryOperator::ShiftLeft &&
                expr.op != ast::BinaryOperator::ShiftRight &&
                left_type != right_type) {
                throw std::runtime_error("generateBinary");
            }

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


}