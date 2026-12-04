#include "rx/ir/generator.hpp"
#include <stdexcept>
#include <cstdint>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace rx::ir{

    bool isPlaceExpression(const ast::Expr& expr);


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

    // 第二遍：顶层函数和impl方法的函数体均只生成一次。
    void IRGenerator::generateFunctions(const ast::Program& program) {
        for (const auto& item : program.items) {
            if (auto function = std::dynamic_pointer_cast<ast::FunctionItem>(item)) {
                generateFunction(*function, functions_.at(function->node_id));
            }
            else if (auto impl = std::dynamic_pointer_cast<ast::ImplItem>(item)) {
                for (const auto& member : impl->items) {
                    if (!member) continue;
                    const auto* function =
                        std::get_if<std::shared_ptr<ast::FunctionItem>>(&member->value);
                    if (function && *function) {
                        generateFunction(**function, functions_.at((*function)->node_id));
                    }
                }
            }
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


    IRResult IRGenerator::generateStatement(
        const ast::Statement& statement,
        FunctionContext& context
    ) {
        switch (statement.category) {
            case ast::NodeKind::EmptyStatement:
                return IRResult();
            case ast::NodeKind::LetStatement:
                return generateLet(static_cast<const ast::LetStatement&>(statement), context);
            case ast::NodeKind::ExpressionStatement: {
                const ast::ExpressionStatement& expression =
                    static_cast<const ast::ExpressionStatement&>(statement);
                if (!expression.expression) throw std::runtime_error("generateStatement");
                IRResult result = generateExpr(*expression.expression, context);
                if (result.falls_through) return IRResult(); // 分号丢弃表达式值
                return result;
            }
            default:
                throw std::runtime_error("generateStatement");
        }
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
                return generateCast(static_cast<const ast::CastExpr&>(expr), context);
            case ast::NodeKind::AssignmentExpr:
                return generateAssignment(static_cast<const ast::AssignmentExpr&>(expr), context);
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

        bool address_from_deref = false;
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
                    address_from_deref = borrow_next;
                    break;
                }
                case semantic::AdjustmentKind::BorrowShared:
                case semantic::AdjustmentKind::BorrowMutable:
                    // 如果不是Deref留下的地址，借用值自身的存储位置。
                    if (!address_from_deref) {
                        IRValue address = context.builder.createAlloca(lowerType(step.source_type));
                        context.builder.createStore(value, address);
                        value = address;
                    }
                    address_from_deref = false;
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
        if (plan && plan->steps.size() == 1 &&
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


    // 第一遍：声明函数签名，分配语义FunctionSymbolId到IR FunctionId的映射。
    void IRGenerator::collectFunctionDeclaration(const ast::FunctionItem& function) {
        const semantic::FunctionInfo& info = info_.symbols.getFunctionByNode(function.node_id);

        IRFunction ir_function;
        ir_function.name = info.name;
        if (info.owner_struct_id != semantic::InvalidStructId) {
            const semantic::StructInfo& owner = info_.symbols.getStruct(info.owner_struct_id);
            ir_function.name = owner.name + "__" + info.name;
        }
        ir_function.return_type = lowerType(info.return_type);
        for (std::size_t i = 0; i < info.parameter_types.size(); ++i) {
            IRValue parameter;
            parameter.kind = IRValueKind::Parameter;
            parameter.id = i;
            parameter.type = lowerType(info.parameter_types[i]);
            ir_function.parameters.push_back(parameter);
        }
        FunctionId id = module_.functions.size();
        functions_[function.node_id] = id;
        symbol_functions_[info.id] = id;
        module_.functions.push_back(ir_function);
    }

    void IRGenerator::collectDeclarations(const ast::Program& program) {
        functions_.clear();
        symbol_functions_.clear();
        module_ = IRModule();

        for (const auto& item : program.items) {
            auto structure = std::dynamic_pointer_cast<ast::StructItem>(item);
            if (!structure) continue;
            const semantic::StructInfo& info = info_.symbols.getStructByNode(structure->node_id);
            IRTypeDef definition;
            definition.name = info.name;
            for (const semantic::StructFieldInfo& field : info.fields) {
                definition.fields.push_back(lowerType(field.type));
            }
            module_.type_defs.push_back(definition);
        }

        for (const auto& item : program.items) {
            if (auto function = std::dynamic_pointer_cast<ast::FunctionItem>(item)) {
                collectFunctionDeclaration(*function);
            }
            else if (auto impl = std::dynamic_pointer_cast<ast::ImplItem>(item)) {
                for (const auto& member : impl->items) {
                    if (!member) continue;
                    const auto* function =
                        std::get_if<std::shared_ptr<ast::FunctionItem>>(&member->value);
                    if (function && *function) collectFunctionDeclaration(**function);
                }
            }
        }

        // 只声明已确定的I/O ABI；Vec和Box需要另行设计Runtime。
        const char* runtime_names[] = {"get_i32", "print_i32", "println_i32"};
        for (std::size_t i = 0; i < 3; ++i) {
            IRFunction function;
            function.is_declaration = true;
            function.name = runtime_names[i];
            function.return_type = lowerType(i == 0
                ? semantic::Type::makeI32() : semantic::Type::makeUnit());
            if (i > 0) {
                IRValue parameter;
                parameter.kind = IRValueKind::Parameter;
                parameter.type = lowerType(semantic::Type::makeI32());
                function.parameters.push_back(parameter);
            }
            module_.functions.push_back(function);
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
        // 由Checker已解析好的PathResolution决定变量还是常量。
        const semantic::PathResolution& path = info_.symbols.getPathResolution(expr.node_id);
        if (path.kind == semantic::PathResolutionKind::Binding) {
            const IRPlace& place = context.locals.at(path.binding_id);
            if (place.type.kind == IRTypeKind::Void) return IRResult();
            return emitRead(place, context);
        }
        if (path.kind == semantic::PathResolutionKind::Constant ||
            path.kind == semantic::PathResolutionKind::AssociatedConstant) {
            const semantic::ConstantInfo& info = info_.symbols.getConstant(path.constant_id);
            if (!info.has_value) throw std::runtime_error("generatePath constant");
            if (info.type.isUnit()) return IRResult();
            if (!info.type.isInteger() && !info.type.isBool())
                throw std::runtime_error("generatePath constant type");
            IRResult result;
            result.has_value = true;
            result.value.kind = IRValueKind::IntegerConstant;
            result.value.type = lowerType(info.type);
            result.value.integer = info.type.isBool() ? (info.value.bool_value ? 1 : 0) :
                (info.type.isSignedInteger() ? info.value.signed_value :
                     static_cast<std::int64_t>(info.value.unsigned_value));
            return result;
        }
        throw std::runtime_error("generatePath");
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

        // Unit本身不占存储空间；初始化表达式仍需要执行副作用。
        if (type.kind == IRTypeKind::Void) {
            if (statement.initializer) {
                IRResult initializer = generateExpr(*statement.initializer, context);
                if (!initializer.falls_through) return initializer;
            }
            IRPlace unit_place;
            unit_place.type = type;
            context.locals[binding_id] = unit_place;
            return IRResult();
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
        const semantic::UnaryInfo& operation = info_.operations.getUnary(expr.node_id);
        if (operation.op == ast::UnaryOperator::BorrowShared ||
            operation.op == ast::UnaryOperator::BorrowMutable) {
            // 显式借用返回原始存储位置，不能先load后借用临时副本。
            PlaceResult place = emitPlace(*expr.operand, context);
            IRResult result;
            result.falls_through = place.falls_through;
            if (!place.falls_through) return result;
            if (!place.has_place) throw std::runtime_error("generateUnary borrow");
            result.has_value = true;
            result.value = place.place.address;
            return result;
        }
        if (operation.op == ast::UnaryOperator::Dereference) {
            PlaceResult place = emitPlace(expr, context);
            IRResult result;
            result.falls_through = place.falls_through;
            if (!place.falls_through) return result;
            if (!place.has_place) throw std::runtime_error("generateUnary deref");
            if (place.place.type.kind == IRTypeKind::Void) return IRResult();
            return emitRead(place.place, context);
        }

        IRResult operand = generateAdjustedExpr(*expr.operand, expr.node_id,
            semantic::AdjustmentRole::UnaryOperand, 0, context);
        if (!operand.falls_through) return operand;
        if (!operand.has_value) throw std::runtime_error("generateUnary operand");

        IRValue mask;
        mask.kind = IRValueKind::IntegerConstant;
        mask.type = operand.value.type;
        IRResult result;
        result.has_value = true;
        switch (operation.op) {
            case ast::UnaryOperator::Negate:
                mask.integer = 0;
                result.value = context.builder.createBinary(IROpcode::Sub, mask, operand.value);
                break;
            case ast::UnaryOperator::Not:
                mask.integer = operand.value.type.bits == 1 ? 1 : -1;
                result.value = context.builder.createBinary(IROpcode::Xor, operand.value, mask);
                break;
            default:
                throw std::runtime_error("generateUnary");
        }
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
        if (operation.equality_kind == semantic::EqualityKind::DerivedPartialEq)
            throw std::runtime_error("DerivedPartialEq lowering not implemented");

        // 先生成左操作数
        IRResult left = generateExpr(*expr.left, context);

        if (!left.falls_through) {
            return left;
        }

        if (!left.has_value) {
            throw std::runtime_error("generateBinary");
        }

        // 逻辑与、逻辑或需要短路求值
        if (operation.is_short_circuit) {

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


    // If在各个前驱块生成结果后，用Phi合并SSA值。
    IRResult IRGenerator::generateIf(
        const ast::IfExpr& expr,
        FunctionContext& context
    ) {
        const semantic::IfInfo& info = info_.control_flow.getIf(expr.node_id);
        IRResult condition = generateExpr(*expr.condition, context);
        if (!condition.falls_through) return condition;
        if (!condition.has_value) throw std::runtime_error("generateIf condition");

        BlockId then_block = context.builder.createBlock("if.then");
        BlockId else_block = context.builder.createBlock("if.else");
        BlockId merge_block = context.builder.createBlock("if.merge");
        context.builder.createCondBr(condition.value, then_block, else_block);

        IRType result_type = lowerType(info.result_type);
        std::vector<IRPhiIncoming> incoming;
        bool then_reaches = false;
        bool else_reaches = false;

        context.builder.setInsertPoint(then_block);
        IRResult then_result = generateBlock(*expr.then_block, context);
        if (then_result.falls_through) {
            then_reaches = true;
            if (result_type.kind != IRTypeKind::Void) {
                if (!then_result.has_value) throw std::runtime_error("generateIf then value");
                then_result.value = applyAdjustment(*expr.then_block->tail, then_result.value,
                    expr.node_id, semantic::AdjustmentRole::IfThenValue, 0, context);
                incoming.push_back(IRPhiIncoming{then_result.value, context.builder.currentBlock()});
            }
            context.builder.createBr(merge_block);
        }

        context.builder.setInsertPoint(else_block);
        IRResult else_result;
        if (expr.else_branch) else_result = generateExpr(*expr.else_branch, context);
        if (else_result.falls_through) {
            else_reaches = true;
            if (result_type.kind != IRTypeKind::Void) {
                if (!expr.else_branch || !else_result.has_value)
                    throw std::runtime_error("generateIf else value");
                else_result.value = applyAdjustment(*expr.else_branch, else_result.value,
                    expr.node_id, semantic::AdjustmentRole::IfElseValue, 0, context);
                incoming.push_back(IRPhiIncoming{else_result.value, context.builder.currentBlock()});
            }
            context.builder.createBr(merge_block);
        }

        context.builder.setInsertPoint(merge_block);
        IRResult result;
        if (!then_reaches && !else_reaches) {
            context.builder.createUnreachable();
            result.falls_through = false;
            return result;
        }
        if (result_type.kind != IRTypeKind::Void) {
            result.has_value = true;
            result.value = context.builder.createPhi(result_type, incoming);
        }
        return result;
    }

    IRResult IRGenerator::generateWhile(
        const ast::WhileExpr& expr,
        FunctionContext& context
    ) {
        const semantic::LoopInfo& info = info_.control_flow.getLoopByNode(expr.node_id);
        BlockId condition_block = context.builder.createBlock("while.cond");
        BlockId body_block = context.builder.createBlock("while.body");
        BlockId end_block = context.builder.createBlock("while.end");
        context.builder.createBr(condition_block);

        context.builder.setInsertPoint(condition_block);
        IRResult condition = generateExpr(*expr.condition, context);
        if (!condition.falls_through) {
            context.builder.setInsertPoint(end_block);
            context.builder.createUnreachable();
            return condition;
        }
        if (!condition.has_value) throw std::runtime_error("generateWhile condition");
        context.builder.createCondBr(condition.value, body_block, end_block);

        LoopFrame frame;
        frame.loop_id = info.id;
        frame.break_target = end_block;
        frame.continue_target = condition_block;
        context.loops.push_back(frame);
        context.builder.setInsertPoint(body_block);
        IRResult body = generateBlock(*expr.body, context);
        if (body.falls_through && !context.builder.isTerminated())
            context.builder.createBr(condition_block);
        context.loops.pop_back();

        context.builder.setInsertPoint(end_block);
        return IRResult();
    }

    IRResult IRGenerator::generateLoop(
        const ast::LoopExpr& expr,
        FunctionContext& context
    ) {
        const semantic::LoopInfo& info = info_.control_flow.getLoopByNode(expr.node_id);
        BlockId body_block = context.builder.createBlock("loop.body");
        BlockId end_block = context.builder.createBlock("loop.end");
        LoopFrame frame;
        frame.loop_id = info.id;
        frame.break_target = end_block;
        frame.continue_target = body_block;
        IRType result_type = lowerType(info.result_type);
        if (info.can_complete_normally && result_type.kind != IRTypeKind::Void) {
            frame.has_result_slot = true;
            frame.result_slot.type = result_type;
            frame.result_slot.address = context.builder.createAlloca(result_type);
        }
        context.loops.push_back(frame);
        context.builder.createBr(body_block);
        context.builder.setInsertPoint(body_block);
        IRResult body = generateBlock(*expr.body, context);
        if (body.falls_through && !context.builder.isTerminated())
            context.builder.createBr(body_block);
        context.loops.pop_back();

        context.builder.setInsertPoint(end_block);
        IRResult result;
        if (!info.can_complete_normally) {
            context.builder.createUnreachable();
            result.falls_through = false;
        }
        else if (frame.has_result_slot) {
            result = emitRead(frame.result_slot, context);
        }
        return result;
    }

    IRResult IRGenerator::generateBreak(
        const ast::BreakExpr& expr,
        FunctionContext& context
    ) {
        const semantic::BreakInfo& info = info_.control_flow.getBreak(expr.node_id);
        LoopFrame frame;
        bool found = false;
        for (std::size_t i = context.loops.size(); i > 0; --i) {
            if (context.loops[i - 1].loop_id == info.target_loop) {
                frame = context.loops[i - 1]; found = true; break;
            }
        }
        if (!found) throw std::runtime_error("generateBreak target");
        if (expr.value) {
            IRResult value = generateAdjustedExpr(*expr.value, expr.node_id,
                semantic::AdjustmentRole::BreakValue, 0, context);
            if (!value.falls_through) return value;
            if (frame.has_result_slot) {
                if (!value.has_value) throw std::runtime_error("generateBreak value");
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
        const semantic::ContinueInfo& info = info_.control_flow.getContinue(expr.node_id);
        for (std::size_t i = context.loops.size(); i > 0; --i) {
            if (context.loops[i - 1].loop_id == info.target_loop) {
                context.builder.createBr(context.loops[i - 1].continue_target);
                IRResult result; result.falls_through = false; return result;
            }
        }
        throw std::runtime_error("generateContinue target");
    }

    // 目标函数和调用方式均由CallInfo提供，不在IR重新进行候选方法查找。
    IRResult IRGenerator::emitResolvedCall(
        const semantic::CallResolution& info,
        const std::vector<IRValue>& arguments,
        FunctionContext& context
    ) {
        if (info.kind == semantic::CallKind::Builtin) {
            switch (info.builtin) {
                case semantic::BuiltinKind::GetI32:
                case semantic::BuiltinKind::PrintI32:
                case semantic::BuiltinKind::PrintlnI32: {
                    IRValue callee;
                    callee.kind = IRValueKind::Global;
                    callee.type.kind = IRTypeKind::Pointer;
                    callee.name = info.builtin == semantic::BuiltinKind::GetI32 ?
                        "get_i32" : (info.builtin == semantic::BuiltinKind::PrintI32 ?
                            "print_i32" : "println_i32");
                    IRType type = lowerType(info.return_type);
                    IRValue returned = context.builder.createCall(callee, type, arguments);
                    IRResult result;
                    if (type.kind != IRTypeKind::Void) {
                        result.has_value = true;
                        result.value = returned;
                    }
                    return result;
                }
                case semantic::BuiltinKind::ArrayLen: {
                    semantic::Type type = info.receiver_type;
                    if (type.isReference() && type.inner) type = *type.inner;
                    if (!type.isArray()) throw std::runtime_error("ArrayLen receiver");
                    IRResult result;
                    result.has_value = true;
                    result.value.kind = IRValueKind::IntegerConstant;
                    result.value.type = lowerType(semantic::Type::makeUSize());
                    result.value.integer = static_cast<std::int64_t>(type.array_length);
                    return result;
                }
                case semantic::BuiltinKind::Clone: {
                    if (arguments.empty()) throw std::runtime_error("Clone receiver");
                    semantic::Type type = info.receiver_type;
                    IRValue source = arguments[0];
                    if (type.isReference() && type.inner) {
                        type = *type.inner;
                        source = context.builder.createLoad(lowerType(type), source);
                    }
                    return emitClone(source, type, context);
                }
                default:
                    throw std::runtime_error("Builtin runtime ABI not implemented");
            }
        }
        if (info.function_id == semantic::InvalidFunctionSymbolId)
            throw std::runtime_error("Missing call target");
        FunctionId id = symbol_functions_.at(info.function_id);
        const IRFunction& function = module_.functions.at(id);
        IRValue callee;
        callee.kind = IRValueKind::Global;
        callee.type.kind = IRTypeKind::Pointer;
        callee.name = function.name;
        IRValue returned = context.builder.createCall(callee, function.return_type, arguments);
        IRResult result;
        if (info.return_type.isNever()) {
            context.builder.createUnreachable();
            result.falls_through = false;
            return result;
        }
        if (function.return_type.kind != IRTypeKind::Void) {
            result.has_value = true;
            result.value = returned;
        }
        return result;
    }

    IRResult IRGenerator::generateCall(
        const ast::CallExpr& expr,
        FunctionContext& context
    ) {
        const semantic::CallResolution& info = info_.calls.get(expr.node_id);
        std::vector<IRValue> arguments;
        for (std::size_t i = 0; i < expr.arguments.size(); ++i) {
            IRResult value = generateAdjustedExpr(*expr.arguments[i], expr.node_id,
                semantic::AdjustmentRole::CallArgument, i, context);
            if (!value.falls_through) return value;
            if (value.has_value) arguments.push_back(value.value);
            else if (i >= info.arguments.size() || !info.arguments[i].parameter_type.isUnit())
                throw std::runtime_error("generateCall argument");
        }
        return emitResolvedCall(info, arguments, context);
    }

    IRResult IRGenerator::generateMethodCall(
        const ast::MethodCallExpr& expr,
        FunctionContext& context
    ) {
        const semantic::CallResolution& info = info_.calls.get(expr.node_id);
        std::vector<IRValue> arguments;
        IRResult receiver = generateAdjustedExpr(*expr.receiver, expr.node_id,
            semantic::AdjustmentRole::MethodReceiver, 0, context);
        if (!receiver.falls_through) return receiver;
        if (!receiver.has_value) throw std::runtime_error("generateMethodCall receiver");
        arguments.push_back(receiver.value);
        for (std::size_t i = 0; i < expr.arguments.size(); ++i) {
            IRResult value = generateAdjustedExpr(*expr.arguments[i], expr.node_id,
                semantic::AdjustmentRole::CallArgument, i, context);
            if (!value.falls_through) return value;
            if (value.has_value) arguments.push_back(value.value);
            else if (i >= info.arguments.size() || !info.arguments[i].parameter_type.isUnit())
                throw std::runtime_error("generateMethodCall argument");
        }
        return emitResolvedCall(info, arguments, context);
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



    // 将结构体/数组基表达式变成目标对象地址；解引用步骤完全来自SemanticInfo。
    PlaceResult IRGenerator::emitAccessBase(
        const ast::Expr& expression,
        ast::NodeId owner,
        semantic::AdjustmentRole role,
        FunctionContext& context
    ) {
        const semantic::AdjustmentPlan* plan = info_.adjustments.findPlan(owner, role);
        if (!plan || plan->steps.empty()) {
            if (isPlaceExpression(expression)) return emitPlace(expression, context);
            IRResult base = generateExpr(expression, context);
            PlaceResult result;
            result.falls_through = base.falls_through;
            if (!base.falls_through) return result;
            if (!base.has_value) throw std::runtime_error("emitAccessBase");
            const semantic::Type& type = info_.expressions.get(expression.node_id).type;
            IRValue address = context.builder.createAlloca(lowerType(type));
            context.builder.createStore(base.value, address);
            result.place.address = address;
            result.place.type = lowerType(type);
            result.has_place = true;
            return result;
        }

        IRResult base = generateExpr(expression, context);
        PlaceResult result;
        result.falls_through = base.falls_through;
        if (!base.falls_through) return result;
        if (!base.has_value) throw std::runtime_error("emitAccessBase");
        IRValue address = base.value;
        for (std::size_t i = 0; i < plan->steps.size(); ++i) {
            const semantic::AdjustmentStep& step = plan->steps[i];
            if (step.kind != semantic::AdjustmentKind::Deref)
                throw std::runtime_error("emitAccessBase adjustment");
            if (i + 1 < plan->steps.size()) {
                address = context.builder.createLoad(lowerType(step.target_type), address);
            }
        }
        result.place.address = address;
        result.place.type = lowerType(plan->target_type);
        result.has_place = true;
        return result;
    }

    PlaceResult IRGenerator::emitPlace(
        const ast::Expr& expr,
        FunctionContext& context
    ) {
        PlaceResult result;

        if (expr.category == ast::NodeKind::PathExpr) {
            const semantic::PathResolution& resolution =
                info_.symbols.getPathResolution(expr.node_id);
            if (resolution.kind != semantic::PathResolutionKind::Binding)
                throw std::runtime_error("emitPlace path");
            result.place = context.locals.at(resolution.binding_id);
            result.has_place = true;
            return result;
        }

        if (expr.category == ast::NodeKind::UnaryExpr) {
            const ast::UnaryExpr& unary = static_cast<const ast::UnaryExpr&>(expr);
            if (unary.op != ast::UnaryOperator::Dereference)
                throw std::runtime_error("emitPlace unary");
            IRResult pointer = generateExpr(*unary.operand, context);
            result.falls_through = pointer.falls_through;
            if (!pointer.falls_through) return result;
            if (!pointer.has_value || pointer.value.type.kind != IRTypeKind::Pointer)
                throw std::runtime_error("emitPlace deref");
            result.place.address = pointer.value;
            result.place.type = lowerType(info_.places.getDereference(expr.node_id).target_type);
            result.has_place = true;
            return result;
        }

        if (expr.category == ast::NodeKind::FieldAccessExpr) {
            const ast::FieldAccessExpr& field = static_cast<const ast::FieldAccessExpr&>(expr);
            const semantic::FieldAccessInfo& info = info_.places.getFieldAccess(expr.node_id);
            PlaceResult base = emitAccessBase(*field.base, expr.node_id,
                semantic::AdjustmentRole::FieldBase, context);
            if (!base.falls_through) return base;
            if (!base.has_place) throw std::runtime_error("emitPlace field");

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;
            IRValue field_index = zero;
            field_index.integer = static_cast<std::int64_t>(info.field_index);
            result.place.address = context.builder.createGEP(lowerType(info.base_type),
                base.place.address, {zero, field_index});
            result.place.type = lowerType(info.field_type);
            result.has_place = true;
            return result;
        }

        if (expr.category == ast::NodeKind::IndexExpr) {
            const ast::IndexExpr& index_expr = static_cast<const ast::IndexExpr&>(expr);
            const semantic::IndexInfo& info = info_.places.getIndex(expr.node_id);
            if (info.kind == semantic::IndexBaseKind::Vec)
                throw std::runtime_error("emitPlace Vec runtime not implemented");
            PlaceResult base = emitAccessBase(*index_expr.base, expr.node_id,
                semantic::AdjustmentRole::IndexBase, context);
            if (!base.falls_through) return base;
            if (!base.has_place) throw std::runtime_error("emitPlace index");

            IRResult index = generateAdjustedExpr(*index_expr.index, expr.node_id,
                semantic::AdjustmentRole::IndexValue, 0, context);
            result.falls_through = index.falls_through;
            if (!index.falls_through) return result;
            if (!index.has_value) throw std::runtime_error("emitPlace index");
            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;
            result.place.address = context.builder.createGEP(lowerType(info.container_type),
                base.place.address, {zero, index.value});
            result.place.type = lowerType(info.element_type);
            result.has_place = true;
            return result;
        }
        throw std::runtime_error("emitPlace");
    }

    // Aggregates直接使用Checker记录的元素类型、长度和结构体字段编号。
    IRResult IRGenerator::generateArrayList(
        const ast::ArrayListExpr& expr,
        FunctionContext& context
    ) {
        const semantic::ArrayInfo& info = info_.aggregates.getArray(expr.node_id);
        IRType array_type = lowerType(info_.expressions.get(expr.node_id).type);
        if (info.length != expr.elements.size() || array_type.kind != IRTypeKind::Array)
            throw std::runtime_error("generateArrayList");
        IRResult result;
        result.has_value = true;
        if (info.length == 0) {
            result.value.kind = IRValueKind::ZeroInitializer;
            result.value.type = array_type;
            return result;
        }
        IRValue address = context.builder.createAlloca(array_type);
        for (std::size_t i = 0; i < expr.elements.size(); ++i) {
            IRResult element = generateAdjustedExpr(*expr.elements[i], expr.node_id,
                semantic::AdjustmentRole::ArrayElement, i, context);
            if (!element.falls_through) return element;
            if (!element.has_value) throw std::runtime_error("generateArrayList element");

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;
            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(i);
            IRValue slot = context.builder.createGEP(array_type, address, {zero, index});
            context.builder.createStore(element.value, slot);
        }
        result.value = context.builder.createLoad(array_type, address);
        return result;
    }

    IRResult IRGenerator::generateArrayRepeat(
        const ast::ArrayRepeatExpr& expr,
        FunctionContext& context
    ) {
        const semantic::ArrayInfo& info = info_.aggregates.getArray(expr.node_id);
        IRType array_type = lowerType(info_.expressions.get(expr.node_id).type);
        if (!info.is_repeat || array_type.kind != IRTypeKind::Array)
            throw std::runtime_error("generateArrayRepeat");
        IRResult element = generateAdjustedExpr(*expr.element, expr.node_id,
            semantic::AdjustmentRole::ArrayRepeatElement, 0, context);
        if (!element.falls_through) return element;
        IRResult result;
        result.has_value = true;
        if (info.length == 0) {
            result.value.kind = IRValueKind::ZeroInitializer;
            result.value.type = array_type;
            return result;
        }
        if (!element.has_value) throw std::runtime_error("generateArrayRepeat element");
        IRValue address = context.builder.createAlloca(array_type);
        IRValue zero;
        zero.kind = IRValueKind::IntegerConstant;
        zero.type.kind = IRTypeKind::Integer;
        zero.type.bits = 32;
        zero.integer = 0;
        for (std::uint64_t i = 0; i < info.length; ++i) {
            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(i);
            IRValue slot = context.builder.createGEP(array_type, address, {zero, index});
            context.builder.createStore(element.value, slot);
        }
        result.value = context.builder.createLoad(array_type, address);
        return result;
    }

    IRResult IRGenerator::generateStructInit(
        const ast::StructInitExpr& expr,
        FunctionContext& context
    ) {
        const semantic::StructInitInfo& info = info_.aggregates.getStructInit(expr.node_id);
        const semantic::StructInfo& structure = info_.symbols.getStruct(info.struct_id);
        IRType struct_type = lowerType(semantic::Type::makeStruct(structure.name));
        if (info.fields.size() != expr.fields.size())
            throw std::runtime_error("generateStructInit fields");
        IRValue address = context.builder.createAlloca(struct_type);
        for (std::size_t i = 0; i < info.fields.size(); ++i) {
            const semantic::StructInitFieldInfo& field = info.fields[i];
            if (!expr.fields[i] || !expr.fields[i]->value ||
                expr.fields[i]->value->node_id != field.value_node)
                throw std::runtime_error("generateStructInit mapping");
            IRResult value = generateAdjustedExpr(*expr.fields[i]->value, expr.node_id,
                semantic::AdjustmentRole::StructFieldValue, field.field_index, context);
            if (!value.falls_through) return value;
            if (!value.has_value) throw std::runtime_error("generateStructInit value");

            IRValue zero;
            zero.kind = IRValueKind::IntegerConstant;
            zero.type.kind = IRTypeKind::Integer;
            zero.type.bits = 32;
            zero.integer = 0;
            IRValue index = zero;
            index.integer = static_cast<std::int64_t>(field.field_index);
            IRValue slot = context.builder.createGEP(struct_type, address, {zero, index});
            context.builder.createStore(value.value, slot);
        }
        IRResult result;
        result.has_value = true;
        result.value = context.builder.createLoad(struct_type, address);
        return result;
    }

    // RV32布局的存储尺寸与对齐，仅供IR布局使用，不再检查语义合法性。
    std::size_t IRGenerator::alignOf(const semantic::Type& type) {
        if (type.isBool()) return 1;
        if (type.isInteger() || type.isReference() || type.isBox() || type.isVec()) return 4;
        if (type.isUnit()) return 1;
        if (type.isArray() && type.inner) return alignOf(*type.inner);
        if (type.isStruct()) {
            const semantic::StructInfo& info = info_.symbols.getStruct(
                info_.symbols.getStructIdByName(type.struct_name));
            std::size_t maximum = 1;
            for (const semantic::StructFieldInfo& field : info.fields)
                maximum = std::max(maximum, alignOf(field.type));
            return maximum;
        }
        throw std::runtime_error("alignOf");
    }

    std::size_t IRGenerator::sizeOf(const semantic::Type& type) {
        if (type.isBool()) return 1;
        if (type.isUnit()) return 0;
        if (type.isInteger() || type.isReference() || type.isBox() || type.isVec()) return 4;
        if (type.isArray() && type.inner)
            return static_cast<std::size_t>(type.array_length) * sizeOf(*type.inner);
        if (type.isStruct()) {
            const semantic::StructInfo& info = info_.symbols.getStruct(
                info_.symbols.getStructIdByName(type.struct_name));
            std::size_t offset = 0;
            for (const semantic::StructFieldInfo& field : info.fields) {
                std::size_t alignment = alignOf(field.type);
                offset = (offset + alignment - 1) / alignment * alignment;
                offset += sizeOf(field.type);
            }
            std::size_t alignment = alignOf(type);
            return (offset + alignment - 1) / alignment * alignment;
        }
        throw std::runtime_error("sizeOf");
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

            const semantic::StructInfo& resolved_struct = info_.symbols.getStruct(
                info_.symbols.getStructIdByName(type.struct_name)
            );
            const semantic::StructInfo* struct_info = &resolved_struct;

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