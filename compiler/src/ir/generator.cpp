#include "rx/ir/generator.hpp"
#include <stdexcept>

namespace rx::ir{

    IRGenerator::IRGenerator(const semantic::SemanticInfo& info)
        : info_(info) {}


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
            return;
        }

        // 处理函数末尾的隐式返回
        if (context.return_type.kind == IRTypeKind::Void) {
            context.builder.createRet();
        }
        else {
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
            return emitOperand(
                *block.tail, block.node_id,
                semantic::AdjustmentRole::BlockTail, 0, context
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

                return emitRead(
                    place.place,
                    context
                );
            }

            case ast::NodeKind::AssignmentExpr:
                return generateAssignment(
                    static_cast<const ast::AssignmentExpr&>(expr), context
                );

            case ast::NodeKind::ReturnExpr:
                return generateReturn(
                    static_cast<const ast::ReturnExpr&>(expr), context
                );

            default:
                throw std::runtime_error("generateExpr");
        }
    }


    IRValue IRGenerator::integerConstant(std::int64_t number) {
        IRValue value;
        value.kind = IRValueKind::IntegerConstant;
        value.type.kind = IRTypeKind::Integer;
        value.type.bits = 32;
        value.integer = number;
        return value;
    }

    IRValue IRGenerator::emitAdjustments(
        IRValue value,
        const semantic::AdjustmentPlan* plan,
        FunctionContext& context
    ) {
        if (!plan) return value;

        //info已经顺序排列,依次操作
        for (const auto& step : plan->steps) {
            if (step.kind == semantic::AdjustmentKind::Deref) {
                value = context.builder.createLoad(lowerType(step.target_type), value);
            }
        }
        return value;
    }

    IRResult IRGenerator::emitOperand(
        const ast::Expr& expr,
        ast::NodeId owner,
        semantic::AdjustmentRole role,
        std::size_t index,
        FunctionContext& context
    ) {

        const semantic::AdjustmentPlan* plan = info_.adjustments.findPlan(owner, role, index);

        // 自动借用需要地址，不能先读出局部变量再借用它的副本
        if (plan && !plan->steps.empty()) {
            semantic::AdjustmentKind last = plan->steps.back().kind;

            if (last == semantic::AdjustmentKind::BorrowShared ||
                last == semantic::AdjustmentKind::BorrowMutable) {

                IRResult result;
                if (plan->steps.size() == 1 &&
                    info_.expressions.get(expr.node_id).value_kind == semantic::ExprValueKind::Place) { // 仅有平凡的自动借用

                    PlaceResult place = emitPlace(expr, context);
                    result.falls_through = place.falls_through;
                    result.has_value = place.has_place;
                    result.value = place.place.address;
                    return result;
                }

                IRResult value = generateExpr(expr, context);
                if (!value.falls_through) return value;

                // 先自动解引用，再借用
                if (plan->steps.size() > 1) {
                    for (std::size_t i = 0; i + 2 < plan->steps.size(); ++i) {
                        value.value = context.builder.createLoad(
                            lowerType(plan->steps[i].target_type), value.value
                        );
                    }
                    return value;
                }

                IRValue address = context.builder.createAlloca(
                    lowerType(plan->steps.back().source_type)
                );
                context.builder.createStore(value.value, address);
                value.value = address;
                return value;
            }
        }

        IRResult result = generateExpr(expr, context);
        if (!result.falls_through || !result.has_value) return result;
        result.value = emitAdjustments(result.value, plan, context);
        return result;
    }

    PlaceResult IRGenerator::emitBasePlace(
        const ast::Expr& expr,
        ast::NodeId owner,
        semantic::AdjustmentRole role,
        FunctionContext& context
    ) {
        const semantic::AdjustmentPlan* plan = info_.adjustments.findPlan(owner, role);

        // 已经是一个 Place 时直接沿用原来的地址
        if (!plan || plan->steps.empty()) {
            if (info_.expressions.get(expr.node_id).value_kind == semantic::ExprValueKind::Place) {
                return emitPlace(expr, context);
            }

            // SSA先放入内存，后续用GEP读取
            IRResult value = generateExpr(expr, context);
            PlaceResult result;
            result.falls_through = value.falls_through;

            if (!value.falls_through) {
                return result;
            }

            result.place.type = value.value.type;
            result.place.address = context.builder.createAlloca(value.value.type);
            context.builder.createStore(value.value, result.place.address);
            result.has_place = true;
            return result;
        }

        // 引用或 Box 解引用，通过最后一次解引用得到地址
        IRResult value = generateExpr(expr, context);
        PlaceResult result;
        result.falls_through = value.falls_through;

        if (!value.falls_through) {
            return result;
        }

        for (std::size_t i = 0; i + 1 < plan->steps.size(); ++i) {
            value.value = context.builder.createLoad(
                lowerType(plan->steps[i].target_type), value.value
            );
        }

        result.place.address = value.value;
        result.place.type = lowerType(plan->target_type);
        result.has_place = true;
        return result;
    }

    IRType IRGenerator::lowerType(
        const semantic::Type& type
    ) {//判断位数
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
        // 清空上一轮生成的数据，保留原来的两遍遍历
        functions_.clear();
        module_.type_defs.clear();
        module_.functions.clear();
        module_.globals.clear();

        // 收集结构体类型定义
        for (const auto& item : program.items) {
            auto structure = std::dynamic_pointer_cast<ast::StructItem>(item);
            if (!structure) continue;

            const semantic::StructInfo& info =
                info_.symbols.getStructByNode(structure->node_id);
            IRTypeDef type_def;
            type_def.name = info.name;
            for (const auto& field : info.fields) {
                type_def.fields.push_back(lowerType(field.type));
            }
            module_.type_defs.push_back(type_def);
        }

        // 收集普通函数签名
        for (const auto& item : program.items) {
            auto function = std::dynamic_pointer_cast<ast::FunctionItem>(item);
            if (!function) {
                continue;
            }

            // 函数签名已经由 SemanticInfo 确定
            const semantic::FunctionInfo& info = info_.symbols.getFunctionByNode(function->node_id);
            IRFunction ir_function;
            ir_function.name = info.name;
            ir_function.return_type = lowerType(info.return_type);

            for (std::size_t i = 0; i < info.parameter_types.size(); ++i) {//处理参数
                IRValue parameter;
                parameter.kind = IRValueKind::Parameter;
                parameter.type = lowerType(info.parameter_types[i]);
                parameter.id = i;
                ir_function.parameters.push_back(parameter);
            }

            FunctionId id = module_.functions.size();
            functions_[function->node_id] = id;
            module_.functions.push_back(ir_function);
        }
    }


    IRResult IRGenerator::generateInteger(
        const ast::IntegerExpr& expr,
        FunctionContext& context
    ) {
        // 获取已经确定的整数类型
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
        unsigned long long number = std::stoull(digits, nullptr, base);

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
        if (info_.symbols.hasBinding(expr.node_id)) {
            semantic::BindingId binding_id = info_.symbols.getBindingId(expr.node_id);

            // 根据 BindingId 获取变量存储位置
            const semantic::Type& type = info_.symbols.getBinding(binding_id).type;
            if (type.isUnit()) return IRResult();
            const IRPlace& place = context.locals.at(binding_id);

            // 读取变量的值
            return emitRead(place, context);
        }

        // 常量值由 Semantic 保存，直接生成常量
        const semantic::PathResolution& path = info_.symbols.getPathResolution(expr.node_id);
        const semantic::ConstantInfo& constant = info_.symbols.getConstant(path.constant_id);
        if (constant.type.isUnit()) return IRResult();

        IRValue value;
        value.kind = IRValueKind::IntegerConstant;
        value.type = lowerType(constant.type);

        if (constant.type.isBool()) {
            value.integer = constant.value.bool_value ? 1 : 0;
        }
        else if (constant.type.isSignedInteger()) {
            value.integer = constant.value.signed_value;
        }
        else {
            value.integer = static_cast<std::int64_t>(
                constant.value.unsigned_value
            );
        }

        IRResult result;
        result.has_value = true;
        result.value = value;
        return result;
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

        // 生成初始化表达式
        IRResult initializer;

        if (statement.initializer) {
            initializer = emitOperand(
                *statement.initializer, statement.node_id,
                semantic::AdjustmentRole::LetInitializer, 0, context
            );

            if (!initializer.falls_through) {
                return initializer;
            }

        }

        if (type.kind == IRTypeKind::Void) return IRResult();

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
        // 显式借用和解引用只需要确定地址，不需要重新做类型检查
        if (expr.op == ast::UnaryOperator::BorrowShared ||
            expr.op == ast::UnaryOperator::BorrowMutable) {
            if (info_.expressions.get(expr.operand->node_id).value_kind == semantic::ExprValueKind::Place) {
                PlaceResult place = emitPlace(*expr.operand, context);
                IRResult result;
                result.falls_through = place.falls_through;
                result.has_value = place.has_place;
                result.value = place.place.address;
                return result;
            }

            IRResult operand = generateExpr(*expr.operand, context);
            if (!operand.falls_through) {
                return operand;
            }

            IRValue address = context.builder.createAlloca(operand.value.type);
            context.builder.createStore(operand.value, address);
            operand.value = address;
            return operand;
        }

        if (expr.op == ast::UnaryOperator::Dereference) {
            PlaceResult place = emitPlace(expr, context);

            if (!place.falls_through) {
                IRResult result;
                result.falls_through = false;
                return result;
            }
            return emitRead(place.place, context);
        }

        IRResult operand = emitOperand(
            *expr.operand, expr.node_id,
            semantic::AdjustmentRole::UnaryOperand, 0, context
        );
        if (!operand.falls_through) return operand;

        IRValue mask;
        mask.kind = IRValueKind::IntegerConstant;
        mask.type = operand.value.type;

        if (expr.op == ast::UnaryOperator::Negate) {
            mask.integer = 0;
        }
        else if (operand.value.type.bits == 1) {
            mask.integer = 1;
        }
        else {
            mask.integer = -1;
        }

        IRResult result;
        result.has_value = true;

        result.value = context.builder.createBinary(
            expr.op == ast::UnaryOperator::Negate ? IROpcode::Sub : IROpcode::Xor,
            expr.op == ast::UnaryOperator::Negate ? mask : operand.value,
            expr.op == ast::UnaryOperator::Negate ? operand.value : mask
        );
        return result;
    }

    IRResult IRGenerator::generateCast(
        const ast::CastExpr& expr,
        FunctionContext& context
    ) {
        IRResult source = generateExpr(*expr.value, context);
        if (!source.falls_through) return source;

        const semantic::CastInfo& cast = info_.operations.getCast(expr.node_id);
        if (cast.kind == semantic::CastKind::NoOp) return source;

        IROpcode opcode = IROpcode::Trunc;
        if (cast.kind == semantic::CastKind::ZeroExtend) opcode = IROpcode::ZExt;
        if (cast.kind == semantic::CastKind::SignExtend) opcode = IROpcode::SExt;

        source.value = context.builder.createCast(
            opcode, source.value, lowerType(cast.target_type)
        );
        return source;
    }

    IRResult IRGenerator::generateBinary(
        const ast::BinaryExpr& expr,
        FunctionContext& context
    ) {
        const semantic::BinaryInfo& info = info_.operations.getBinary(expr.node_id);

        // 先生成左操作数
        IRResult left = emitOperand(
            *expr.left, expr.node_id,
            semantic::AdjustmentRole::BinaryLeft, 0, context
        );

        if (!left.falls_through) {
            return left;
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

            IRResult right = emitOperand(
                *expr.right, expr.node_id,
                semantic::AdjustmentRole::BinaryRight, 0, context
            );

            std::vector<IRPhiIncoming> incoming;

            // 短路路径直接产生 false 或 true
            IRPhiIncoming short_incoming;
            short_incoming.value = short_value;
            short_incoming.block = left_block;
            incoming.push_back(short_incoming);

            // 右侧正常结束时，加入右侧结果
            if (right.falls_through) {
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
        IRResult right = emitOperand(
            *expr.right, expr.node_id,
            semantic::AdjustmentRole::BinaryRight, 0, context
        );

        if (!right.falls_through) {
            return right;
        }

        IRValue left_value = left.value;
        IRValue right_value = right.value;

        IRValue value;
        IROpcode opcode = IROpcode::Add;
        IRPredicate predicate = IRPredicate::EQ;

        bool is_comparison = false;
        bool is_signed = info.is_signed;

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
        IRResult value = emitOperand(
            *expr.value, expr.node_id,
            semantic::AdjustmentRole::ReturnValue, 0, context
        );

        // 如果返回值表达式本身已经结束
        if (!value.falls_through) {
            return value;
        }

        if (context.return_type.kind == IRTypeKind::Void) {
            context.builder.createRet();
            return result;
        }

        context.builder.createRet(value.value);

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

        // 对于复合赋值，先读取旧值
        IRResult old_value;

        if (expr.op != ast::AssignmentOperator::Assign) {
            old_value = emitRead(place.place, context);
        }

        // 生成右侧表达式
        IRResult right = emitOperand(
            *expr.value, expr.node_id,
            semantic::AdjustmentRole::AssignmentValue, 0, context
        );

        if (!right.falls_through) {
            return right;
        }

        // 普通赋值
        if (expr.op == ast::AssignmentOperator::Assign) {
            emitWrite(
                place.place,
                right.value,
                context
            );

            return IRResult();
        }

        const semantic::AssignmentInfo& info = info_.operations.getAssignment(expr.node_id);

        IRValue right_value = right.value;

        // 选择运算指令
        IROpcode opcode = IROpcode::Add;
        bool is_signed = info.is_signed;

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



    




    PlaceResult IRGenerator::emitPlace(
        const ast::Expr& expr,
        FunctionContext& context
    ) {
        PlaceResult result;

        // 普通变量
        if (expr.category == ast::NodeKind::PathExpr) {
            semantic::BindingId binding_id =
                info_.symbols.getBindingId(expr.node_id);
            result.place = context.locals.at(binding_id);
            result.has_place = true;
            return result;
        }

        // 显式解引用：操作数的值就是要访问的地址
        if (expr.category == ast::NodeKind::UnaryExpr) {
            const ast::UnaryExpr& unary =
                static_cast<const ast::UnaryExpr&>(expr);
            IRResult pointer = generateExpr(*unary.operand, context);
            if (!pointer.falls_through) {
                result.falls_through = false;
                return result;
            }
            result.place.address = pointer.value;
            result.place.type = lowerType(
                info_.places.getDereference(expr.node_id).target_type
            );
            result.has_place = true;
            return result;
        }

        // 结构体字段
        if (expr.category == ast::NodeKind::FieldAccessExpr) {
            const ast::FieldAccessExpr& field = static_cast<const ast::FieldAccessExpr&>(expr);
            const semantic::FieldAccessInfo& access = info_.places.getFieldAccess(expr.node_id);

            PlaceResult base = emitBasePlace(
                *field.base, expr.node_id,
                semantic::AdjustmentRole::FieldBase, context
            );
            if (!base.falls_through) return base;

            IRValue zero = integerConstant(0);
            IRValue index = integerConstant(access.field_index);
            result.place.address = context.builder.createGEP(
                lowerType(access.base_type), base.place.address, {zero, index}
            );
            result.place.type = lowerType(access.field_type);
            result.has_place = true;
            return result;
        }

        // 数组索引
        const ast::IndexExpr& expr_index = static_cast<const ast::IndexExpr&>(expr);
        const semantic::IndexInfo& index_info = info_.places.getIndex(expr.node_id);

        PlaceResult base = emitBasePlace(
            *expr_index.base, expr.node_id,
            semantic::AdjustmentRole::IndexBase, context
        );
        if (!base.falls_through) return base;

        IRResult index = emitOperand(
            *expr_index.index, expr.node_id,
            semantic::AdjustmentRole::IndexValue, 0, context
        );
        if (!index.falls_through) {
            result.falls_through = false;
            return result;
        }

        // Vec索引留给后续Runtime实现
        if (index_info.kind == semantic::IndexBaseKind::Vec) {
            throw std::runtime_error("emitPlace");
        }

        result.place.address = context.builder.createGEP(
            lowerType(index_info.container_type),
            base.place.address, {integerConstant(0), index.value}
        );
        result.place.type = lowerType(index_info.element_type);
        result.has_place = true;
        return result;
    }

    IRResult IRGenerator::emitRead(
        const IRPlace& place,
        FunctionContext& context
    ) {
        IRResult result;
        result.has_value = true;
        result.value = context.builder.createLoad(place.type, place.address);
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

            const semantic::StructInfo& struct_info =
                info_.symbols.getStruct(
                    info_.symbols.getStructIdByName(type.struct_name)
                );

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

            for (const auto& field : struct_info.fields) {

                IRType field_type = lowerType(field.type);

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