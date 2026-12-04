#include "rx/ir/generator.hpp"
#include <stdexcept>
#include <cstdint>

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
            if (function) {
                semantic::FunctionSymbolId id =
                    info_.symbols.getFunctionId(function->node_id);
                generateFunction(*function, functions_.at(id));
                continue;
            }

            auto implementation = std::dynamic_pointer_cast<ast::ImplItem>(item);
            if (!implementation) continue;

            for (const auto& member : implementation->items) {
                auto method = std::get_if<std::shared_ptr<ast::FunctionItem>>(
                    &member->value
                );
                if (!method || !*method) continue;
                semantic::FunctionSymbolId id =
                    info_.symbols.getFunctionId((*method)->node_id);
                generateFunction(**method, functions_.at(id));
            }
        }
    }


    void IRGenerator::generateFunction(
        const ast::FunctionItem& function,
        FunctionId id
    ) {
        IRFunction& ir_function = module_.functions.at(id);

        // 获取 Semantic 保存的函数信息
        const semantic::FunctionInfo& info =
            info_.symbols.getFunctionByNode(function.node_id);

        FunctionContext context(module_, id, ir_function.return_type);
        BlockId entry = context.builder.createBlock("entry");
        context.builder.setInsertPoint(entry);

        // 参数的BindingId和顺序都由SemanticInfo确定
        if (info.parameter_bindings.size() != ir_function.parameters.size()) {
            throw std::runtime_error("generateFunction");
        }

        for (std::size_t i = 0; i < ir_function.parameters.size(); ++i) {
            IRValue parameter = ir_function.parameters[i];
            semantic::BindingId binding_id = info.parameter_bindings[i];
            IRValue address = context.builder.createAlloca(parameter.type);

            IRPlace place;
            place.address = address;
            place.type = parameter.type;
            context.locals[binding_id] = place;
            emitWrite(place, parameter, context);
        }

        IRResult body = generateBlock(*function.body, context);
        if (!body.falls_through) {
            if (!context.builder.isTerminated()) {
                throw std::runtime_error("generateFunction");
            }
            return;
        }

        if (context.return_type.kind == IRTypeKind::Void) {
            context.builder.createRet();
        }
        else {
            if (!body.has_value) throw std::runtime_error("generateFunction");
            context.builder.createRet(body.value);
        }
    }


    IRResult IRGenerator::generateBlock(
        const ast::Block& block,
        FunctionContext& context
    ) {
        // 按顺序生成普通语句
        for (const auto& statement : block.statements) {
            IRResult result = generateStatement(*statement, context);
            if (!result.falls_through) return result;
        }

        // 块尾的隐式引用转换已经由Checker保存
        if (block.tail) {
            return emitAdjustedValue(
                *block.tail, block.node_id,
                semantic::AdjustmentRole::BlockTail, 0, context
            );
        }

        return IRResult();
    }



    IRResult IRGenerator::generateExpr(
        const ast::Expr& expr,
        FunctionContext& context
    ) {
        switch (expr.category) {
            case ast::NodeKind::IntegerExpr:
                return generateInteger(static_cast<const ast::IntegerExpr&>(expr), context);

            case ast::NodeKind::BooleanExpr:
                return generateBoolean(static_cast<const ast::BooleanExpr&>(expr), context);

            case ast::NodeKind::UnitExpr:
                return IRResult();

            case ast::NodeKind::PathExpr:
                return generatePath(static_cast<const ast::PathExpr&>(expr), context);

            case ast::NodeKind::UnaryExpr:
                return generateUnary(static_cast<const ast::UnaryExpr&>(expr), context);

            case ast::NodeKind::BinaryExpr:
                return generateBinary(static_cast<const ast::BinaryExpr&>(expr), context);

            case ast::NodeKind::CastExpr:
                return generateCast(static_cast<const ast::CastExpr&>(expr), context);

            case ast::NodeKind::AssignmentExpr:
                return generateAssignment(static_cast<const ast::AssignmentExpr&>(expr), context);

            case ast::NodeKind::BlockExpr:
                return generateBlock(*static_cast<const ast::BlockExpr&>(expr).block, context);

            case ast::NodeKind::IfExpr:
                return generateIf(static_cast<const ast::IfExpr&>(expr), context);

            case ast::NodeKind::WhileExpr:
                return generateWhile(static_cast<const ast::WhileExpr&>(expr), context);

            case ast::NodeKind::LoopExpr:
                return generateLoop(static_cast<const ast::LoopExpr&>(expr), context);

            case ast::NodeKind::BreakExpr:
                return generateBreak(static_cast<const ast::BreakExpr&>(expr), context);

            case ast::NodeKind::ContinueExpr:
                return generateContinue(static_cast<const ast::ContinueExpr&>(expr), context);

            case ast::NodeKind::ReturnExpr:
                return generateReturn(static_cast<const ast::ReturnExpr&>(expr), context);

            case ast::NodeKind::CallExpr:
                return generateCall(static_cast<const ast::CallExpr&>(expr), context);

            case ast::NodeKind::MethodCallExpr:
                return generateMethodCall(static_cast<const ast::MethodCallExpr&>(expr), context);

            case ast::NodeKind::ArrayListExpr:
                return generateArrayList(static_cast<const ast::ArrayListExpr&>(expr), context);

            case ast::NodeKind::ArrayRepeatExpr:
                return generateArrayRepeat(static_cast<const ast::ArrayRepeatExpr&>(expr), context);

            case ast::NodeKind::StructInitExpr:
                return generateStructInit(static_cast<const ast::StructInitExpr&>(expr), context);

            case ast::NodeKind::FieldAccessExpr:
            case ast::NodeKind::IndexExpr: {
                PlaceResult place = emitPlace(expr, context);
                if (!place.falls_through) {
                    IRResult result;
                    result.falls_through = false;
                    return result;
                }
                if (!place.has_place) throw std::runtime_error("generateExpr");
                return emitRead(place.place, context);
            }

            default: throw std::runtime_error("generateExpr");
        }
    }



    // 按照SemanticInfo中保存的顺序执行隐式调整
    IRGenerator::OperandResult IRGenerator::emitAdjustedOperand(
        const ast::Expr& expr,
        semantic::NodeId owner,
        semantic::AdjustmentRole role,
        std::size_t index,
        FunctionContext& context,
        bool prefer_place
    ) {
        OperandResult state;
        const semantic::ExprInfo& expr_info = info_.expressions.get(expr.node_id);
        const semantic::AdjustmentPlan* plan =
            info_.adjustments.findPlan(owner, role, index);

        state.type = expr_info.type;

        // 直接借用Place时不能先读取值，否则会丢失原来的地址
        bool borrow_first = plan && !plan->steps.empty() &&
            (plan->steps.front().kind == semantic::AdjustmentKind::BorrowShared ||
             plan->steps.front().kind == semantic::AdjustmentKind::BorrowMutable);

        bool use_place = expr_info.value_kind == semantic::ExprValueKind::Place &&
            (borrow_first || (prefer_place &&
                !expr_info.type.isReference() && !expr_info.type.isBox()));

        if (use_place) {
            PlaceResult place = emitPlace(expr, context);
            if (!place.falls_through) {
                state.falls_through = false;
                return state;
            }
            state.has_place = place.has_place;
            state.place = place.place;
        }
        else {
            state.result = generateExpr(expr, context);
            if (!state.result.falls_through) {
                state.falls_through = false;
                return state;
            }
        }

        if (!plan) {
            return state;
        }

        if (plan->expression_node != expr.node_id ||
            plan->source_type != state.type) {
            throw std::runtime_error("emitAdjustedOperand");
        }

        for (const semantic::AdjustmentStep& step : plan->steps) {
            if (step.source_type != state.type) {
                throw std::runtime_error("emitAdjustedOperand");
            }

            if (step.kind == semantic::AdjustmentKind::Deref) {

                // Deref首先取得被引用对象的Place；末尾需要值时才Load
                IRValue pointer;
                if (state.has_place) {
                    pointer = context.builder.createLoad(
                        lowerType(state.type), state.place.address
                    );
                }
                else {
                    if (!state.result.has_value) {
                        throw std::runtime_error("emitAdjustedOperand");
                    }
                    pointer = state.result.value;
                }

                if (pointer.type.kind != IRTypeKind::Pointer) {
                    throw std::runtime_error("emitAdjustedOperand");
                }

                state.place.address = pointer;
                state.place.type = lowerType(step.target_type);
                state.has_place = true;
                state.result = IRResult();
            }

            else if (step.kind == semantic::AdjustmentKind::BorrowShared ||
                     step.kind == semantic::AdjustmentKind::BorrowMutable) {

                // 对右值借用时先物化临时对象，Place则直接使用原地址
                if (!state.has_place) {
                    if (!state.result.has_value) {
                        throw std::runtime_error("emitAdjustedOperand");
                    }
                    state.place.type = lowerType(state.type);
                    state.place.address = context.builder.createAlloca(state.place.type);
                    context.builder.createStore(state.result.value, state.place.address);
                }

                state.result = IRResult();
                state.result.has_value = true;
                state.result.value = state.place.address;
                state.has_place = false;
            }

            else if (step.kind == semantic::AdjustmentKind::MutToShared) {
                // LLVM采用不透明指针，权限变化不产生机器指令
                if (state.has_place) {
                    state.result = emitRead(state.place, context);
                    state.has_place = false;
                }
            }

            state.type = step.target_type;
        }

        if (state.type != plan->target_type) {
            throw std::runtime_error("Incomplete AdjustmentPlan");
        }

        return state;
    }


    // 已经求值的Phi分支结果只执行转换，不重新求值AST
    IRValue IRGenerator::applyValuePlan(
        IRValue value,
        const semantic::AdjustmentPlan& plan,
        FunctionContext& context
    ) {
        semantic::Type current = plan.source_type;
        for (const semantic::AdjustmentStep& step : plan.steps) {
            if (step.source_type != current) {
                throw std::runtime_error("applyValuePlan");
            }
            if (step.kind == semantic::AdjustmentKind::Deref) {
                value = context.builder.createLoad(lowerType(step.target_type), value);
            }
            else if (step.kind == semantic::AdjustmentKind::BorrowShared ||
                     step.kind == semantic::AdjustmentKind::BorrowMutable) {
                IRValue address = context.builder.createAlloca(lowerType(current));
                context.builder.createStore(value, address);
                value = address;
            }
            // MutToShared共享相同的不透明指针表示
            current = step.target_type;
        }

        if (current != plan.target_type) {
            throw std::runtime_error("Incomplete AdjustmentPlan");
        }
        return value;
    }

    IRResult IRGenerator::emitAdjustedValue(
        const ast::Expr& expr,
        semantic::NodeId owner,
        semantic::AdjustmentRole role,
        std::size_t index,
        FunctionContext& context
    ) {
        OperandResult state = emitAdjustedOperand(
            expr, owner, role, index, context
        );

        if (!state.falls_through) {
            IRResult result;
            result.falls_through = false;
            return result;
        }

        if (state.has_place) {
            return emitRead(state.place, context);
        }

        return state.result;
    }

    PlaceResult IRGenerator::emitAdjustedPlace(
        const ast::Expr& expr,
        semantic::NodeId owner,
        semantic::AdjustmentRole role,
        std::size_t index,
        FunctionContext& context
    ) {
        OperandResult state = emitAdjustedOperand(
            expr, owner, role, index, context, true
        );

        PlaceResult result;
        if (!state.falls_through) {
            result.falls_through = false;
            return result;
        }

        if (state.has_place) {
            result.has_place = true;
            result.place = state.place;
            return result;
        }

        if (!state.result.has_value) {
            throw std::runtime_error("emitAdjustedPlace");
        }

        // Struct、Array等右值必须先物化，才能访问字段或元素地址
        result.place.type = lowerType(state.type);
        result.place.address = context.builder.createAlloca(result.place.type);
        context.builder.createStore(state.result.value, result.place.address);
        result.has_place = true;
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
        functions_.clear();
        module_.type_defs.clear();
        module_.functions.clear();
        module_.globals.clear();

        // 结构体字段类型和顺序直接读取SymbolInfo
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

        // 顶层函数、impl方法统一用Semantic的FunctionSymbolId
        for (const auto& item : program.items) {
            std::vector<std::shared_ptr<ast::FunctionItem>> items;
            auto function = std::dynamic_pointer_cast<ast::FunctionItem>(item);
            if (function) items.push_back(function);

            auto implementation = std::dynamic_pointer_cast<ast::ImplItem>(item);
            if (implementation) {
                for (const auto& member : implementation->items) {
                    auto method = std::get_if<std::shared_ptr<ast::FunctionItem>>(
                        &member->value
                    );
                    if (method && *method) items.push_back(*method);
                }
            }

            for (const auto& item_function : items) {
                const semantic::FunctionInfo& info =
                    info_.symbols.getFunctionByNode(item_function->node_id);

                IRFunction ir_function;
                ir_function.name = info.name;
                if (info.owner_struct_id != semantic::InvalidStructId) {
                    const semantic::StructInfo& owner =
                        info_.symbols.getStruct(info.owner_struct_id);
                    ir_function.name = owner.name + "::" + info.name;
                }

                ir_function.return_type = lowerType(info.return_type);
                for (std::size_t i = 0; i < info.parameter_types.size(); ++i) {
                    IRValue parameter;
                    parameter.kind = IRValueKind::Parameter;
                    parameter.type = lowerType(info.parameter_types[i]);
                    parameter.id = i;
                    ir_function.parameters.push_back(parameter);
                }

                FunctionId id = module_.functions.size();
                functions_[info.id] = id;
                module_.functions.push_back(ir_function);
            }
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
        const semantic::PathResolution& path =
            info_.symbols.getPathResolution(expr.node_id);

        if (path.kind == semantic::PathResolutionKind::Binding) {
            const semantic::BindingInfo& binding =
                info_.symbols.getBinding(path.binding_id);
            if (binding.type.isUnit()) return IRResult();
            return emitRead(context.locals.at(path.binding_id), context);
        }

        // 全局常量和关联常量的值已经在Semantic阶段计算完成
        if (path.kind == semantic::PathResolutionKind::Constant ||
            path.kind == semantic::PathResolutionKind::AssociatedConstant) {
            const semantic::ConstantInfo& constant =
                info_.symbols.getConstant(path.constant_id);
            if (!constant.has_value) throw std::runtime_error("generatePath");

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

        throw std::runtime_error("generatePath");
    }



    IRResult IRGenerator::generateLet(
        const ast::LetStatement& statement,
        FunctionContext& context
    ) {
        const semantic::BindingInfo& binding =
            info_.symbols.getBindingByNode(statement.node_id);
        IRType type = lowerType(binding.type);

        IRResult initializer;
        if (statement.initializer) {
            initializer = emitAdjustedValue(
                *statement.initializer, statement.node_id,
                semantic::AdjustmentRole::LetInitializer, 0, context
            );
            if (!initializer.falls_through) return initializer;
        }

        // Unit绑定不需要在LLVM里分配void对象
        if (type.kind == IRTypeKind::Void) return IRResult();

        IRPlace place;
        place.type = type;
        place.address = context.builder.createAlloca(type);
        context.locals[binding.id] = place;

        if (statement.initializer) {
            if (!initializer.has_value) throw std::runtime_error("generateLet");
            emitWrite(place, initializer.value, context);
        }

        return IRResult();
    }



    IRResult IRGenerator::generateUnary(
        const ast::UnaryExpr& expr,
        FunctionContext& context
    ) {
        const semantic::UnaryInfo& info = info_.operations.getUnary(expr.node_id);

        // 显式借用和解引用是AST运算，不属于隐式AdjustmentPlan
        if (info.op == ast::UnaryOperator::Dereference) {
            PlaceResult place = emitPlace(expr, context);
            if (!place.falls_through) {
                IRResult result;
                result.falls_through = false;
                return result;
            }
            return emitRead(place.place, context);
        }

        if (info.op == ast::UnaryOperator::BorrowShared ||
            info.op == ast::UnaryOperator::BorrowMutable) {
            IRPlace place;
            const semantic::ExprInfo& operand_info =
                info_.expressions.get(expr.operand->node_id);

            if (operand_info.value_kind == semantic::ExprValueKind::Place) {
                PlaceResult source = emitPlace(*expr.operand, context);
                if (!source.falls_through) {
                    IRResult result;
                    result.falls_through = false;
                    return result;
                }
                place = source.place;
            }
            else {
                // 借用右值时将临时对象放到内存中
                IRResult value = generateExpr(*expr.operand, context);
                if (!value.falls_through) return value;
                if (!value.has_value) throw std::runtime_error("generateUnary");

                place.type = lowerType(operand_info.type);
                place.address = context.builder.createAlloca(place.type);
                emitWrite(place, value.value, context);
            }

            IRResult result;
            result.has_value = true;
            result.value = place.address;
            return result;
        }

        IRResult operand = emitAdjustedValue(
            *expr.operand, expr.node_id,
            semantic::AdjustmentRole::UnaryOperand, 0, context
        );
        if (!operand.falls_through) return operand;
        if (!operand.has_value) throw std::runtime_error("generateUnary");

        IRValue value;
        if (info.op == ast::UnaryOperator::Negate) {
            // -x相当于0-x
            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type = operand.value.type;
            zero.integer = 0;
            value = context.builder.createBinary(
                IROpcode::Sub, zero, operand.value
            );
        }
        else if (info.op == ast::UnaryOperator::Not) {
            IRValue mask;
            mask.kind = IRValueKind::IntegerConstant;
            mask.type = operand.value.type;
            mask.integer = mask.type.bits == 1 ? 1 : -1;
            value = context.builder.createBinary(
                IROpcode::Xor, operand.value, mask
            );
        }
        else {
            throw std::runtime_error("generateUnary");
        }

        IRResult result;
        result.has_value = true;
        result.value = value;
        return result;
    }


    IRResult IRGenerator::generateCast(
        const ast::CastExpr& expr,
        FunctionContext& context
    ) {
        IRResult source = generateExpr(*expr.value, context);
        if (!source.falls_through) return source;
        if (!source.has_value) throw std::runtime_error("generateCast");

        // 截断、扩展方式已经在Semantic的CastInfo中确定
        const semantic::CastInfo& info = info_.operations.getCast(expr.node_id);
        IRType target_type = lowerType(info.target_type);
        IRValue value = source.value;

        switch (info.kind) {
            case semantic::CastKind::NoOp:
                value.type = target_type;
                break;

            case semantic::CastKind::Trunc:
                value = context.builder.createCast(IROpcode::Trunc, value, target_type);
                break;

            case semantic::CastKind::ZeroExtend:
                value = context.builder.createCast(IROpcode::ZExt, value, target_type);
                break;

            case semantic::CastKind::SignExtend:
                value = context.builder.createCast(IROpcode::SExt, value, target_type);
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
        const semantic::BinaryInfo& info = info_.operations.getBinary(expr.node_id);

        IRResult left = emitAdjustedValue(
            *expr.left, expr.node_id,
            semantic::AdjustmentRole::BinaryLeft, 0, context
        );
        if (!left.falls_through) return left;
        if (!left.has_value) throw std::runtime_error("generateBinary");

        // 逻辑与、逻辑或必须生成短路分支
        if (info.is_short_circuit) {
            IRType bool_type = lowerType(semantic::Type::makeBool());

            IRValue short_value;
            short_value.kind = IRValueKind::IntegerConstant;
            short_value.type = bool_type;
            short_value.integer =
                info.op == ast::BinaryOperator::LogicalOr ? 1 : 0;

            BlockId left_block = context.builder.currentBlock();
            BlockId right_block = context.builder.createBlock("logic.right");
            BlockId merge_block = context.builder.createBlock("logic.end");

            if (info.op == ast::BinaryOperator::LogicalAnd) {
                context.builder.createCondBr(left.value, right_block, merge_block);
            }
            else {
                context.builder.createCondBr(left.value, merge_block, right_block);
            }

            context.builder.setInsertPoint(right_block);
            IRResult right = emitAdjustedValue(
                *expr.right, expr.node_id,
                semantic::AdjustmentRole::BinaryRight, 0, context
            );

            std::vector<IRPhiIncoming> incoming;
            IRPhiIncoming short_incoming;
            short_incoming.value = short_value;
            short_incoming.block = left_block;
            incoming.push_back(short_incoming);

            if (right.falls_through) {
                if (!right.has_value) throw std::runtime_error("generateBinary");
                BlockId right_end = context.builder.currentBlock();
                context.builder.createBr(merge_block);

                IRPhiIncoming right_incoming;
                right_incoming.value = right.value;
                right_incoming.block = right_end;
                incoming.push_back(right_incoming);
            }

            context.builder.setInsertPoint(merge_block);
            IRResult result;
            result.has_value = true;
            result.value = context.builder.createPhi(bool_type, incoming);
            return result;
        }

        IRResult right = emitAdjustedValue(
            *expr.right, expr.node_id,
            semantic::AdjustmentRole::BinaryRight, 0, context
        );
        if (!right.falls_through) return right;
        if (!right.has_value) throw std::runtime_error("generateBinary");

        IROpcode opcode = IROpcode::Add;
        IRPredicate predicate = IRPredicate::EQ;
        bool comparison = false;

        switch (info.op) {
            case ast::BinaryOperator::Add: opcode = IROpcode::Add; break;
            case ast::BinaryOperator::Subtract: opcode = IROpcode::Sub; break;
            case ast::BinaryOperator::Multiply: opcode = IROpcode::Mul; break;
            case ast::BinaryOperator::Divide:
                opcode = info.is_signed ? IROpcode::SDiv : IROpcode::UDiv; break;
            case ast::BinaryOperator::Remainder:
                opcode = info.is_signed ? IROpcode::SRem : IROpcode::URem; break;
            case ast::BinaryOperator::BitAnd: opcode = IROpcode::And; break;
            case ast::BinaryOperator::BitOr: opcode = IROpcode::Or; break;
            case ast::BinaryOperator::BitXor: opcode = IROpcode::Xor; break;
            case ast::BinaryOperator::ShiftLeft: opcode = IROpcode::Shl; break;
            case ast::BinaryOperator::ShiftRight:
                opcode = info.is_signed ? IROpcode::AShr : IROpcode::LShr; break;

            case ast::BinaryOperator::Equal:
                comparison = true; predicate = IRPredicate::EQ; break;
            case ast::BinaryOperator::NotEqual:
                comparison = true; predicate = IRPredicate::NE; break;
            case ast::BinaryOperator::Less:
                comparison = true;
                predicate = info.is_signed ? IRPredicate::SLT : IRPredicate::ULT; break;
            case ast::BinaryOperator::LessEqual:
                comparison = true;
                predicate = info.is_signed ? IRPredicate::SLE : IRPredicate::ULE; break;
            case ast::BinaryOperator::Greater:
                comparison = true;
                predicate = info.is_signed ? IRPredicate::SGT : IRPredicate::UGT; break;
            case ast::BinaryOperator::GreaterEqual:
                comparison = true;
                predicate = info.is_signed ? IRPredicate::SGE : IRPredicate::UGE; break;
            default: throw std::runtime_error("generateBinary");
        }

        IRValue value;
        if (comparison) {
            // 复合类型相等比较仍需要单独的递归比较lowering
            if (left.value.type.kind != IRTypeKind::Integer ||
                right.value.type.kind != IRTypeKind::Integer) {
                throw std::runtime_error("Composite equality lowering not implemented");
            }
            value = context.builder.createICmp(predicate, left.value, right.value);
        }
        else {
            value = context.builder.createBinary(opcode, left.value, right.value);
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
        const semantic::ReturnInfo& info =
            info_.control_flow.getReturn(expr.node_id);

        IRResult result;
        result.falls_through = false;

        if (!info.has_value) {
            context.builder.createRet();
            return result;
        }

        IRResult value = emitAdjustedValue(
            *expr.value, expr.node_id,
            semantic::AdjustmentRole::ReturnValue, 0, context
        );

        if (!value.falls_through) return value;

        if (lowerType(info.expected_type).kind == IRTypeKind::Void) {
            context.builder.createRet();
        }
        else {
            if (!value.has_value) throw std::runtime_error("generateReturn");
            context.builder.createRet(value.value);
        }

        return result;
    }



    IRResult IRGenerator::generateAssignment(
        const ast::AssignmentExpr& expr,
        FunctionContext& context
    ) {
        const semantic::AssignmentInfo& info =
            info_.operations.getAssignment(expr.node_id);

        PlaceResult place = emitPlace(*expr.place, context);
        if (!place.falls_through) {
            IRResult result;
            result.falls_through = false;
            return result;
        }

        IRResult old_value;
        if (info.is_compound) {
            old_value = emitRead(place.place, context);
        }

        IRResult right = emitAdjustedValue(
            *expr.value, expr.node_id,
            semantic::AdjustmentRole::AssignmentValue, 0, context
        );
        if (!right.falls_through) return right;
        if (!right.has_value) throw std::runtime_error("generateAssignment");

        if (!info.is_compound) {
            emitWrite(place.place, right.value, context);
            return IRResult();
        }

        IROpcode opcode = IROpcode::Add;
        switch (info.op) {
            case ast::AssignmentOperator::Add: opcode = IROpcode::Add; break;
            case ast::AssignmentOperator::Subtract: opcode = IROpcode::Sub; break;
            case ast::AssignmentOperator::Multiply: opcode = IROpcode::Mul; break;
            case ast::AssignmentOperator::Divide:
                opcode = info.is_signed ? IROpcode::SDiv : IROpcode::UDiv; break;
            case ast::AssignmentOperator::Remainder:
                opcode = info.is_signed ? IROpcode::SRem : IROpcode::URem; break;
            case ast::AssignmentOperator::BitAnd: opcode = IROpcode::And; break;
            case ast::AssignmentOperator::BitOr: opcode = IROpcode::Or; break;
            case ast::AssignmentOperator::BitXor: opcode = IROpcode::Xor; break;
            case ast::AssignmentOperator::ShiftLeft: opcode = IROpcode::Shl; break;
            case ast::AssignmentOperator::ShiftRight:
                opcode = info.is_signed ? IROpcode::AShr : IROpcode::LShr; break;
            default: throw std::runtime_error("generateAssignment");
        }

        IRValue value = context.builder.createBinary(
            opcode, old_value.value, right.value
        );
        emitWrite(place.place, value, context);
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

    

    PlaceResult IRGenerator::emitPlace(
        const ast::Expr& expr,
        FunctionContext& context
    ) {
        PlaceResult result;

        if (expr.category == ast::NodeKind::PathExpr) {
            const semantic::PathResolution& path =
                info_.symbols.getPathResolution(expr.node_id);
            if (path.kind != semantic::PathResolutionKind::Binding) {
                throw std::runtime_error("emitPlace");
            }
            result.place = context.locals.at(path.binding_id);
            result.has_place = true;
            return result;
        }

        if (expr.category == ast::NodeKind::UnaryExpr) {
            const ast::UnaryExpr& unary =
                static_cast<const ast::UnaryExpr&>(expr);
            const semantic::DereferenceInfo& info =
                info_.places.getDereference(expr.node_id);

            IRResult pointer = generateExpr(*unary.operand, context);
            if (!pointer.falls_through) {
                result.falls_through = false;
                return result;
            }
            if (!pointer.has_value ||
                pointer.value.type.kind != IRTypeKind::Pointer) {
                throw std::runtime_error("emitPlace");
            }

            result.place.address = pointer.value;
            result.place.type = lowerType(info.target_type);
            result.has_place = true;
            return result;
        }

        if (expr.category == ast::NodeKind::FieldAccessExpr) {
            const ast::FieldAccessExpr& field =
                static_cast<const ast::FieldAccessExpr&>(expr);
            const semantic::FieldAccessInfo& info =
                info_.places.getFieldAccess(expr.node_id);

            PlaceResult base = emitAdjustedPlace(
                *field.base, expr.node_id,
                semantic::AdjustmentRole::FieldBase, 0, context
            );
            if (!base.falls_through) return base;
            if (!base.has_place) throw std::runtime_error("emitPlace");

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;

            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(info.field_index);

            result.place.address = context.builder.createGEP(
                lowerType(info.base_type), base.place.address, {zero, index}
            );
            result.place.type = lowerType(info.field_type);
            result.has_place = true;
            return result;
        }

        if (expr.category == ast::NodeKind::IndexExpr) {
            const ast::IndexExpr& array =
                static_cast<const ast::IndexExpr&>(expr);
            const semantic::IndexInfo& info =
                info_.places.getIndex(expr.node_id);

            // Vec的内部布局需要由Runtime ABI确定，不能当普通数组处理
            if (info.kind == semantic::IndexBaseKind::Vec) {
                throw std::runtime_error("Vec index lowering needs runtime ABI");
            }

            PlaceResult base = emitAdjustedPlace(
                *array.base, expr.node_id,
                semantic::AdjustmentRole::IndexBase, 0, context
            );
            if (!base.falls_through) return base;

            IRResult index = emitAdjustedValue(
                *array.index, expr.node_id,
                semantic::AdjustmentRole::IndexValue, 0, context
            );
            if (!index.falls_through) {
                result.falls_through = false;
                return result;
            }
            if (!index.has_value) throw std::runtime_error("emitPlace");

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;

            result.place.address = context.builder.createGEP(
                lowerType(info.container_type),
                base.place.address,
                {zero, index.value}
            );
            result.place.type = lowerType(info.element_type);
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

        if (type.isUnit()) return result;
        if (type.isNever() || type.isError() ||
            !sameIRType(value.type, ir_type)) {
            throw std::runtime_error("emitClone");
        }

        // 标量和引用的Clone只需复制SSA值
        if (type.isInteger() || type.isBool() || type.isReference()) {
            result.has_value = true;
            result.value = value;
            return result;
        }

        if (!type.isArray() && !type.isStruct()) {
            // Box和Vec需要Runtime
            throw std::runtime_error("emitClone runtime ABI not implemented");
        }

        // 数组和结构体统一按声明顺序递归Clone
        std::vector<semantic::Type> elements;
        if (type.isArray()) {
            for (std::uint64_t i = 0; i < type.array_length; ++i) {
                elements.push_back(*type.inner);
            }
        }
        else {
            const semantic::StructInfo& structure = info_.symbols.getStruct(
                info_.symbols.getStructIdByName(type.struct_name)
            );
            for (const auto& field : structure.fields) {
                elements.push_back(field.type);
            }
        }

        IRValue source = context.builder.createAlloca(ir_type);
        context.builder.createStore(value, source);
        IRValue target = context.builder.createAlloca(ir_type);

        IRValue zero;
        zero.kind = IRValueKind::IntegerConstant;
        zero.type.kind = IRTypeKind::Integer;
        zero.type.bits = 32;

        for (std::size_t i = 0; i < elements.size(); ++i) {
            const semantic::Type& element = elements[i];
            IRType element_type = lowerType(element);

            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(i);

            IRValue source_address = context.builder.createGEP(
                ir_type, source, {zero, index}
            );
            IRValue element_value = context.builder.createLoad(
                element_type, source_address
            );
            IRResult cloned = emitClone(element_value, element, context);
            if (!cloned.falls_through || !cloned.has_value) {
                throw std::runtime_error("emitClone");
            }

            IRValue target_address = context.builder.createGEP(
                ir_type, target, {zero, index}
            );
            context.builder.createStore(cloned.value, target_address);
        }

        result.has_value = true;
        result.value = context.builder.createLoad(ir_type, target);
        return result;
    }

    IRResult IRGenerator::generateStatement(
        const ast::Statement& statement,
        FunctionContext& context
    ) {
        if (statement.category == ast::NodeKind::EmptyStatement) {
            return IRResult();
        }

        if (statement.category == ast::NodeKind::LetStatement) {
            return generateLet(
                static_cast<const ast::LetStatement&>(statement), context
            );
        }

        if (statement.category == ast::NodeKind::ExpressionStatement) {
            const ast::ExpressionStatement& expression =
                static_cast<const ast::ExpressionStatement&>(statement);
            IRResult value = generateExpr(*expression.expression, context);
            IRResult result;
            result.falls_through = value.falls_through;
            return result;
        }

        throw std::runtime_error("generateStatement");
    }


    IRResult IRGenerator::generateIf(
        const ast::IfExpr& expr,
        FunctionContext& context
    ) {
        const semantic::IfInfo& info = info_.control_flow.getIf(expr.node_id);

        IRResult condition = generateExpr(*expr.condition, context);
        if (!condition.falls_through) return condition;
        if (!condition.has_value) throw std::runtime_error("generateIf");

        BlockId then_block = context.builder.createBlock("if.then");
        BlockId else_block = context.builder.createBlock("if.else");
        BlockId merge_block = context.builder.createBlock("if.end");

        context.builder.createCondBr(condition.value, then_block, else_block);

        std::vector<IRPhiIncoming> incoming;
        IRType result_type = lowerType(info.result_type);
        bool has_result = result_type.kind != IRTypeKind::Void;

        context.builder.setInsertPoint(then_block);
        IRResult then_result = generateBlock(*expr.then_block, context);
        if (then_result.falls_through) {
            if (has_result) {
                if (!then_result.has_value) throw std::runtime_error("generateIf");
                IRValue value = then_result.value;

                // 当Block已经使用expected_type完成调整时，不能再执行相同的If调整
                const semantic::BlockInfo& block_info =
                    info_.control_flow.getBlock(expr.then_block->node_id);
                if (!block_info.has_expected_type) {
                    const semantic::AdjustmentPlan* plan = info_.adjustments.findPlan(
                        expr.node_id, semantic::AdjustmentRole::IfThenValue
                    );
                    if (plan) value = applyValuePlan(value, *plan, context);
                }

                IRPhiIncoming item;
                item.value = value;
                item.block = context.builder.currentBlock();
                incoming.push_back(item);
            }
            context.builder.createBr(merge_block);
        }

        context.builder.setInsertPoint(else_block);
        IRResult else_result;
        if (expr.else_branch) {
            else_result = generateExpr(*expr.else_branch, context);
        }

        if (else_result.falls_through) {
            if (has_result) {
                if (!else_result.has_value) throw std::runtime_error("generateIf");
                IRValue value = else_result.value;
                bool already_adjusted = false;

                if (expr.else_branch->category == ast::NodeKind::BlockExpr) {
                    const ast::BlockExpr& block =
                        static_cast<const ast::BlockExpr&>(*expr.else_branch);
                    already_adjusted = info_.control_flow.getBlock(
                        block.block->node_id
                    ).has_expected_type;
                }

                if (!already_adjusted) {
                    const semantic::AdjustmentPlan* plan = info_.adjustments.findPlan(
                        expr.node_id, semantic::AdjustmentRole::IfElseValue
                    );
                    if (plan) value = applyValuePlan(value, *plan, context);
                }

                IRPhiIncoming item;
                item.value = value;
                item.block = context.builder.currentBlock();
                incoming.push_back(item);
            }
            context.builder.createBr(merge_block);
        }

        context.builder.setInsertPoint(merge_block);
        if (!info.has_else || !has_result) {
            if (!then_result.falls_through && !else_result.falls_through) {
                context.builder.createUnreachable();
                IRResult result;
                result.falls_through = false;
                return result;
            }
            return IRResult();
        }

        if (incoming.empty()) {
            context.builder.createUnreachable();
            IRResult result;
            result.falls_through = false;
            return result;
        }

        IRResult result;
        result.has_value = true;
        result.value = context.builder.createPhi(result_type, incoming);
        return result;
    }


    IRResult IRGenerator::generateWhile(
        const ast::WhileExpr& expr,
        FunctionContext& context
    ) {
        const semantic::LoopInfo& info =
            info_.control_flow.getLoopByNode(expr.node_id);

        BlockId condition_block = context.builder.createBlock("while.cond");
        BlockId body_block = context.builder.createBlock("while.body");
        BlockId end_block = context.builder.createBlock("while.end");

        context.builder.createBr(condition_block);
        context.builder.setInsertPoint(condition_block);

        IRResult condition = generateExpr(*expr.condition, context);
        if (!condition.falls_through) {
            context.builder.setInsertPoint(body_block);
            context.builder.createUnreachable();
            context.builder.setInsertPoint(end_block);
            context.builder.createUnreachable();
            IRResult result;
            result.falls_through = false;
            return result;
        }
        if (!condition.has_value) throw std::runtime_error("generateWhile");

        context.builder.createCondBr(condition.value, body_block, end_block);

        LoopFrame frame;
        frame.semantic_id = info.id;
        frame.break_target = end_block;
        frame.continue_target = condition_block;
        context.loops.push_back(frame);

        context.builder.setInsertPoint(body_block);
        IRResult body = generateBlock(*expr.body, context);
        if (body.falls_through) context.builder.createBr(condition_block);

        context.loops.pop_back();
        context.builder.setInsertPoint(end_block);
        return IRResult();
    }


    IRResult IRGenerator::generateLoop(
        const ast::LoopExpr& expr,
        FunctionContext& context
    ) {
        const semantic::LoopInfo& info =
            info_.control_flow.getLoopByNode(expr.node_id);

        IRType result_type = lowerType(info.result_type);

        LoopFrame frame;
        frame.semantic_id = info.id;
        frame.has_result_slot = info.can_complete_normally &&
            result_type.kind != IRTypeKind::Void;

        if (frame.has_result_slot) {
            frame.result_slot.type = result_type;
            frame.result_slot.address = context.builder.createAlloca(result_type);
        }

        BlockId body_block = context.builder.createBlock("loop.body");
        BlockId end_block = context.builder.createBlock("loop.end");

        frame.break_target = end_block;
        frame.continue_target = body_block;
        context.loops.push_back(frame);

        context.builder.createBr(body_block);
        context.builder.setInsertPoint(body_block);

        IRResult body = generateBlock(*expr.body, context);
        if (body.falls_through) context.builder.createBr(body_block);

        context.loops.pop_back();
        context.builder.setInsertPoint(end_block);

        if (!info.can_complete_normally) {
            context.builder.createUnreachable();
            IRResult result;
            result.falls_through = false;
            return result;
        }

        if (!frame.has_result_slot) return IRResult();
        return emitRead(frame.result_slot, context);
    }


    IRResult IRGenerator::generateBreak(
        const ast::BreakExpr& expr,
        FunctionContext& context
    ) {
        const semantic::BreakInfo& info =
            info_.control_flow.getBreak(expr.node_id);

        LoopFrame frame;
        bool found = false;
        for (std::size_t i = context.loops.size(); i > 0; --i) {
            if (context.loops[i - 1].semantic_id == info.target_loop) {
                frame = context.loops[i - 1];
                found = true;
                break;
            }
        }
        if (!found) throw std::runtime_error("generateBreak");

        if (expr.value) {
            IRResult value = emitAdjustedValue(
                *expr.value, expr.node_id,
                semantic::AdjustmentRole::BreakValue, 0, context
            );
            if (!value.falls_through) return value;

            if (frame.has_result_slot) {
                if (!value.has_value) throw std::runtime_error("generateBreak");
                emitWrite(frame.result_slot, value.value, context);
            }
        }

        context.builder.createBr(frame.break_target);
        IRResult result;
        result.falls_through = false;
        return result;
    }


    IRResult IRGenerator::generateContinue(
        const ast::ContinueExpr& expr,
        FunctionContext& context
    ) {
        const semantic::ContinueInfo& info =
            info_.control_flow.getContinue(expr.node_id);

        for (std::size_t i = context.loops.size(); i > 0; --i) {
            if (context.loops[i - 1].semantic_id == info.target_loop) {
                context.builder.createBr(context.loops[i - 1].continue_target);
                IRResult result;
                result.falls_through = false;
                return result;
            }
        }
        throw std::runtime_error("generateContinue");
    }



    IRResult IRGenerator::generateArrayList(
        const ast::ArrayListExpr& expr,
        FunctionContext& context
    ) {
        // Never元素会使数组构造直接发散，此时Checker不会保存ArrayInfo
        if (!info_.aggregates.hasArray(expr.node_id)) {
            for (const auto& element : expr.elements) {
                IRResult value = generateExpr(*element, context);
                if (!value.falls_through) return value;
            }
            throw std::runtime_error("Missing ArrayInfo");
        }

        const semantic::ArrayInfo& info = info_.aggregates.getArray(expr.node_id);
        IRType type = lowerType(info_.expressions.get(expr.node_id).type);

        if (info.length == 0) {
            IRResult result;
            result.has_value = true;
            result.value.kind = IRValueKind::ZeroInitializer;
            result.value.type = type;
            return result;
        }

        IRValue address = context.builder.createAlloca(type);

        IRValue zero;
        zero.kind = IRValueKind::IntegerConstant;
        zero.type.kind = IRTypeKind::Integer;
        zero.type.bits = 32;

        for (std::size_t i = 0; i < expr.elements.size(); ++i) {
            IRResult element = emitAdjustedValue(
                *expr.elements[i], expr.node_id,
                semantic::AdjustmentRole::ArrayElement, i, context
            );
            if (!element.falls_through) return element;
            if (!element.has_value) throw std::runtime_error("generateArrayList");

            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(i);
            IRValue place = context.builder.createGEP(type, address, {zero, index});
            context.builder.createStore(element.value, place);
        }

        IRResult result;
        result.has_value = true;
        result.value = context.builder.createLoad(type, address);
        return result;
    }


    IRResult IRGenerator::generateArrayRepeat(
        const ast::ArrayRepeatExpr& expr,
        FunctionContext& context
    ) {
        // Element为Never时尚未产生数组类型，先生成其终结控制流
        if (!info_.aggregates.hasArray(expr.node_id)) {
            IRResult value = generateExpr(*expr.element, context);
            if (!value.falls_through) return value;
            throw std::runtime_error("Missing ArrayInfo");
        }

        const semantic::ArrayInfo& info = info_.aggregates.getArray(expr.node_id);
        IRType type = lowerType(info_.expressions.get(expr.node_id).type);

        // 重复表达式只求值一次，次数已经在Semantic中求出
        IRResult element = emitAdjustedValue(
            *expr.element, expr.node_id,
            semantic::AdjustmentRole::ArrayRepeatElement, 0, context
        );
        if (!element.falls_through) return element;

        if (info.length == 0) {
            IRResult result;
            result.has_value = true;
            result.value.kind = IRValueKind::ZeroInitializer;
            result.value.type = type;
            return result;
        }
        if (!element.has_value) throw std::runtime_error("generateArrayRepeat");

        IRValue address = context.builder.createAlloca(type);

        IRValue zero;
        zero.kind = IRValueKind::IntegerConstant;
        zero.type.kind = IRTypeKind::Integer;
        zero.type.bits = 32;

        for (std::uint64_t i = 0; i < info.length; ++i) {
            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(i);
            IRValue place = context.builder.createGEP(type, address, {zero, index});
            // Copy的合法性已经由Checker确认，此处只生成值复制
            context.builder.createStore(element.value, place);
        }

        IRResult result;
        result.has_value = true;
        result.value = context.builder.createLoad(type, address);
        return result;
    }


    IRResult IRGenerator::generateStructInit(
        const ast::StructInitExpr& expr,
        FunctionContext& context
    ) {
        const semantic::StructInitInfo& info =
            info_.aggregates.getStructInit(expr.node_id);
        const semantic::StructInfo& structure =
            info_.symbols.getStruct(info.struct_id);

        IRType type = lowerType(semantic::Type::makeStruct(structure.name));
        IRValue address = context.builder.createAlloca(type);

        IRValue zero;
        zero.kind = IRValueKind::IntegerConstant;
        zero.type.kind = IRTypeKind::Integer;
        zero.type.bits = 32;

        // 按源码顺序求值，按字段的真实下标Store
        for (std::size_t i = 0; i < info.fields.size(); ++i) {
            const semantic::StructInitFieldInfo& field = info.fields[i];
            const auto& initializer = expr.fields[i];
            if (field.initializer_node != initializer->node_id) {
                throw std::runtime_error("generateStructInit");
            }

            IRResult value = emitAdjustedValue(
                *initializer->value, expr.node_id,
                semantic::AdjustmentRole::StructFieldValue,
                field.field_index, context
            );
            if (!value.falls_through) return value;
            if (!value.has_value) throw std::runtime_error("generateStructInit");

            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(field.field_index);
            IRValue place = context.builder.createGEP(type, address, {zero, index});
            context.builder.createStore(value.value, place);
        }

        IRResult result;
        result.has_value = true;
        result.value = context.builder.createLoad(type, address);
        return result;
    }



    IRResult IRGenerator::generateCall(
        const ast::CallExpr& expr,
        FunctionContext& context
    ) {
        return emitResolvedCall(expr.node_id, nullptr, expr.arguments, context);
    }


    IRResult IRGenerator::generateMethodCall(
        const ast::MethodCallExpr& expr,
        FunctionContext& context
    ) {
        return emitResolvedCall(expr.node_id, expr.receiver.get(), expr.arguments, context);
    }


    IRResult IRGenerator::emitResolvedCall(
        semantic::NodeId node,
        const ast::Expr* receiver,
        const std::vector<std::shared_ptr<ast::Expr>>& arguments,
        FunctionContext& context
    ) {
        const semantic::CallResolution& info = info_.calls.get(node);
        std::vector<IRValue> values;

        // 点调用的receiver先求值；关联调用的self是显式实参
        if (receiver) {
            IRResult value = emitAdjustedValue(
                *receiver, node,
                semantic::AdjustmentRole::MethodReceiver, 0, context
            );
            if (!value.falls_through) return value;
            if (!value.has_value) throw std::runtime_error("emitResolvedCall");
            values.push_back(value.value);
        }

        for (std::size_t i = 0; i < arguments.size(); ++i) {
            IRResult value = emitAdjustedValue(
                *arguments[i], node,
                semantic::AdjustmentRole::CallArgument, i, context
            );
            if (!value.falls_through) return value;
            if (!value.has_value) throw std::runtime_error("emitResolvedCall");
            values.push_back(value.value);
        }

        if (info.kind == semantic::CallKind::Builtin) {

            if (info.builtin == semantic::BuiltinKind::ArrayLen) {
                semantic::Type type = info.receiver_type;
                if (type.isReference() && type.inner) type = *type.inner;
                if (!type.isArray()) throw std::runtime_error("ArrayLen");

                IRResult result;
                result.has_value = true;
                result.value.kind = IRValueKind::IntegerConstant;
                result.value.type = lowerType(info.return_type);
                result.value.integer = static_cast<std::int64_t>(type.array_length);
                return result;
            }

            if (info.builtin == semantic::BuiltinKind::Clone) {
                if (values.empty()) throw std::runtime_error("Clone");
                // clone(&self)的实参是一个指向目标值的引用
                IRValue source = context.builder.createLoad(
                    lowerType(info.return_type), values[0]
                );
                return emitClone(source, info.return_type, context);
            }

            if (info.builtin == semantic::BuiltinKind::GetI32 ||
                info.builtin == semantic::BuiltinKind::PrintI32 ||
                info.builtin == semantic::BuiltinKind::PrintlnI32) {

                // 外部运行时函数只声明一次
                std::string name = info.target_name;
                bool declared = false;
                for (const IRFunction& function : module_.functions) {
                    if (function.name == name) {
                        declared = true;
                        break;
                    }
                }
                if (!declared) {
                    IRFunction function;
                    function.name = name;
                    function.is_declaration = true;
                    function.return_type = lowerType(info.return_type);
                    for (std::size_t i = 0; i < values.size(); ++i) {
                        IRValue parameter;
                        parameter.kind = IRValueKind::Parameter;
                        parameter.type = values[i].type;
                        parameter.id = i;
                        function.parameters.push_back(parameter);
                    }
                    module_.functions.push_back(function);
                }

                IRValue callee;
                callee.kind = IRValueKind::Global;
                callee.type.kind = IRTypeKind::Pointer;
                callee.name = name;

                IRResult result;
                IRType return_type = lowerType(info.return_type);
                IRValue value = context.builder.createCall(
                    callee, return_type, values
                );
                if (return_type.kind != IRTypeKind::Void) {
                    result.has_value = true;
                    result.value = value;
                }
                return result;
            }

            // Box和Vec依赖Runtime布局与调用约定，暂不编造内部实现
            throw std::runtime_error("Builtin runtime ABI not implemented");
        }

        if (info.function_id == semantic::InvalidFunctionSymbolId) {
            throw std::runtime_error("Missing FunctionSymbolId");
        }

        const IRFunction& function = module_.functions.at(
            functions_.at(info.function_id)
        );

        IRValue callee;
        callee.kind = IRValueKind::Global;
        callee.type.kind = IRTypeKind::Pointer;
        callee.name = function.name;

        IRType return_type = lowerType(info.return_type);
        IRValue value = context.builder.createCall(
            callee, return_type, values
        );

        IRResult result;
        if (info.return_type.isNever()) {
            context.builder.createUnreachable();
            result.falls_through = false;
            return result;
        }

        if (return_type.kind != IRTypeKind::Void) {
            result.has_value = true;
            result.value = value;
        }

        return result;
    }

}