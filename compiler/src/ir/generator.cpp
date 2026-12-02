#include "ir/generator.hpp"
#include <stdexcept>

namespace rx::ir{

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
        if (!function.body) {
            throw std::runtime_error("generateFunction");
        }

        IRFunction& ir_function = module_.functions.at(id);

        // 获取 Semantic 保存的函数信息
        const semantic::FunctionInfo& info = info_.functions.at(function.node_id);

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

            if (!statement) {
                throw std::runtime_error("generateBlock");
            }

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
            return generateExpr(
                *block.tail,
                context
            );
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

                if (!block.block) {
                    throw std::runtime_error("generateExpr");
                }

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

            semantic::BindingId binding_id = info_.bindings.at(path.node_id);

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
                info_.expr_types.at(expr.node_id)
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

            semantic::Type base_type = info_.expr_types.at(field.base->node_id);

            IRValue base_address;

            // 直接访问结构体
            if (base_type.isStruct()) {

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

                while (!base_type.isStruct()) {

                    if ((!base_type.isReference() &&
                        !base_type.isBox()) ||
                        !base_type.inner) {
                        throw std::runtime_error("emitPlace");
                    }

                    // 如果内部还是指针类型，需要读取内层指针
                    if (base_type.inner->isReference() ||
                        base_type.inner->isBox()) {

                        base_address = context.builder.createLoad(
                            lowerType(*base_type.inner),
                            base_address
                        );
                    }

                    base_type = *base_type.inner;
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

            semantic::Type base_type = info_.expr_types.at(index_expr.base->node_id);

            IRValue base_address;

            // 直接访问数组
            if (base_type.isArray()) {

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

                while (!base_type.isArray()) {

                    if ((!base_type.isReference() &&
                        !base_type.isBox()) ||
                        !base_type.inner) {
                        throw std::runtime_error("emitPlace");
                    }

                    if (base_type.inner->isReference() ||
                        base_type.inner->isBox()) {

                        base_address = context.builder.createLoad(
                            lowerType(*base_type.inner),
                            base_address
                        );
                    }

                    base_type = *base_type.inner;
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
        if (place.address.type.kind != IRTypeKind::Pointer || place.type.kind == IRTypeKind::Void || !sameIRType(place.type, value.type)) {
            throw std::runtime_error("emitWrite");
        }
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
            if (type.mutable_reference) {
                throw std::runtime_error("emitClone");
            }

            result.has_value = true;
            result.value = value;
            return result;
        }

        // 数组,逐个 Clone 元素
        if (type.isArray()) {

            if (!type.inner) {
                throw std::runtime_error("emitClone");
            }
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

            IRValue source_address =
                context.builder.createAlloca(ir_type);

            context.builder.createStore(
                value,
                source_address
            );

            IRValue target_address =
                context.builder.createAlloca(ir_type);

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