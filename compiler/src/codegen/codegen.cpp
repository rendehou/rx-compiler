#include "rx/codegen/codegen.hpp"

#include <algorithm>
#include <stdexcept>

namespace rx::codegen {

    // 类型字节对齐
    std::size_t alignTo(std::size_t offset, std::size_t alignment) {
        return (offset + alignment - 1) / alignment * alignment;
    }

    // 安排一段空间，返回栈帧中的位置
    std::size_t reserve(std::size_t& cursor, std::size_t size, std::size_t alignment) {
        cursor = alignTo(cursor, alignment);
        std::size_t offset = cursor;
        cursor += size;
        return offset;
    }

    // 计算结构体里某个字段的偏移
    const std::vector<ir::IRType>& fieldsOf(const ir::IRModule& module, const ir::IRType& type) {
        if (type.kind == ir::IRTypeKind::LiteralStruct) {
            return type.fields;
        }
        for (const ir::IRTypeDef& definition : module.type_defs) {
            if (definition.name == type.name) {
                return definition.fields;
            }
        }
        throw std::runtime_error("Unknown IR struct: " + type.name);
    }

    // 整数与指针类似
    bool isScalar(const ir::IRType& type) {
        return type.kind == ir::IRTypeKind::Integer || type.kind == ir::IRTypeKind::Pointer;
    }

    // s寄存器保存的SSA值，在函数调用后这些值保持不变
    const PhysReg valueRegisters[] = {
        PhysReg::S1, PhysReg::S2, PhysReg::S3, PhysReg::S4,
        PhysReg::S5, PhysReg::S6, PhysReg::S7, PhysReg::S8,
        PhysReg::S9, PhysReg::S10, PhysReg::S11
    };

    // 给参数和SSA安排位置先放s寄存器后栈，Call结果统一放栈，内部调用可以跳过寄存器写入栈
    void allocateValue(FrameLayout& frame, const ir::IRValue& value, std::size_t& cursor, 
         std::size_t& next_register, std::size_t size, std::size_t alignment, bool call_result) {

        ValueLocation location;
        const std::size_t register_count = sizeof(valueRegisters) / sizeof(valueRegisters[0]);

        if (isScalar(value.type) && !call_result && next_register < register_count) {
            location.kind = LocationKind::Register;
            location.reg = valueRegisters[next_register++];
            location.size = size;
            frame.used_registers.push_back(location.reg);
        } else {
            location.kind = LocationKind::Stack;
            
            const std::size_t slot_size = isScalar(value.type) ? 4 : std::max(std::size_t(1), size);
            const std::size_t slot_align = isScalar(value.type) ? 4 : alignment;

            location.offset = static_cast<int>(reserve(cursor, slot_size, slot_align));
            location.size = slot_size;
        }
        frame.values[value.id] = location;
    }

    namespace {

        // 将物理寄存器转换为输出名称
        const char* registerName(PhysReg reg) {
            switch (reg) {
                case PhysReg::Zero: return "zero";
                case PhysReg::RA: return "ra";// 返回值
                case PhysReg::SP: return "sp";// 栈指针

                case PhysReg::T0: return "t0";
                case PhysReg::T1: return "t1";
                case PhysReg::T2: return "t2";
                case PhysReg::T3: return "t3";

                case PhysReg::A0: return "a0";
                case PhysReg::A1: return "a1";
                case PhysReg::A2: return "a2";
                case PhysReg::A3: return "a3";
                case PhysReg::A4: return "a4";
                case PhysReg::A5: return "a5";
                case PhysReg::A6: return "a6";
                case PhysReg::A7: return "a7";

                case PhysReg::S1: return "s1";
                case PhysReg::S2: return "s2";
                case PhysReg::S3: return "s3";
                case PhysReg::S4: return "s4";
                case PhysReg::S5: return "s5";
                case PhysReg::S6: return "s6";
                case PhysReg::S7: return "s7";
                case PhysReg::S8: return "s8";
                case PhysReg::S9: return "s9";
                case PhysReg::S10: return "s10";
                case PhysReg::S11: return "s11";
            }
            throw std::runtime_error("Unknown physical register");
        }

        // 数组和结构体不能直接放进一个物理寄存器
        bool isAggregateType(const ir::IRType& type) {
            return type.kind == ir::IRTypeKind::Array ||
                type.kind == ir::IRTypeKind::NamedStruct ||
                type.kind == ir::IRTypeKind::LiteralStruct;
        }

    }

    CodeGenerator::CodeGenerator(const ir::IRModule& module) : module_(module) {}

    // 计算类型占用的空间，结构体还要算对齐
    std::size_t CodeGenerator::sizeOf(const ir::IRType& type) const {
        switch (type.kind) {
            case ir::IRTypeKind::Void:
                return 0;

            case ir::IRTypeKind::Integer:
                return (type.bits + 7) / 8;

            case ir::IRTypeKind::Pointer:
                return 4; // RV32的指针占4字节

            case ir::IRTypeKind::Array:
                return sizeOf(*type.element) * type.length;

            case ir::IRTypeKind::NamedStruct:
            case ir::IRTypeKind::LiteralStruct: {
                const std::vector<ir::IRType>& fields = fieldsOf(module_, type);
                std::size_t offset = 0;
                for (const ir::IRType& field : fields) {
                    offset = alignTo(offset, alignOf(field));
                    offset += sizeOf(field);
                }
                return alignTo(offset, alignOf(type));
            }
        }
        return 0;
    }

    // 计算对齐要求，结构体以对齐要求最大的字段为准
    std::size_t CodeGenerator::alignOf(const ir::IRType& type) const {
        switch (type.kind) {
            case ir::IRTypeKind::Void:
                return 1;

            case ir::IRTypeKind::Integer: {
                std::size_t bytes = (type.bits + 7) / 8;
                if (bytes <= 1) return 1;
                if (bytes <= 2) return 2;
                if (bytes <= 4) return 4;
                return 8;
            }

            case ir::IRTypeKind::Pointer:
                return 4;

            case ir::IRTypeKind::Array:
                return alignOf(*type.element);

            case ir::IRTypeKind::NamedStruct:
            case ir::IRTypeKind::LiteralStruct: {
                const std::vector<ir::IRType>& fields = fieldsOf(module_, type);
                std::size_t result = 1;
                for (const ir::IRType& field : fields) {
                    result = std::max(result, alignOf(field));
                }
                return result;
            }
        }
        return 1;
    }

    // 从第一个字段开始排布，找到目标字段在结构体中的位置
    std::size_t CodeGenerator::fieldOffset(const ir::IRType& type, std::size_t index) const {
        const std::vector<ir::IRType>& fields = fieldsOf(module_, type);
        std::size_t offset = 0;
        for (std::size_t i = 0; i <= index; ++i) {
            offset = alignTo(offset, alignOf(fields[i]));
            if (i == index) return offset;
            offset += sizeOf(fields[i]);
        }
        return offset;
    }

    // 只有声明、没有函数体的是外部函数，调用时要使用标准ABI
    bool CodeGenerator::isExternalFunction(const std::string& name) const {
        for (const ir::IRFunction& function : module_.functions) {
            if (function.name == name) return function.is_declaration;
        }
        return true;
    }

    // 先扫描整个函数，分配所需寄存器和栈空间
    void CodeGenerator::buildFrame(const ir::IRFunction& function) {
        frame_ = FrameLayout{};
        std::size_t cursor = 0;
        std::size_t next_register = 0;
        
        for (const ir::IRValue& parameter : function.parameters) {// 参数也是 IRValue
            allocateValue(frame_, parameter, cursor, next_register,
                        sizeOf(parameter.type), alignOf(parameter.type), false);
        }

        // 所有基本块共用同一个栈帧
        std::size_t max_outgoing_size = 0;
        std::size_t max_outgoing_align = 4;
        for (const ir::IRBasicBlock& block : function.blocks) {
            for (const ir::IRInstruction& inst : block.instructions) {
                // 为alloca对象分配地址
                if (inst.opcode == ir::IROpcode::Alloca) {// 返回对象地址
                    const std::size_t size = sizeOf(inst.source_type);
                    const std::size_t alignment = inst.alignment != 0 ? inst.alignment : alignOf(inst.source_type);

                    ValueLocation location;
                    location.kind = LocationKind::Alloca;

                    location.offset = static_cast<int>(reserve(cursor, std::max(std::size_t(1), size), alignment));
                    location.size = size;
                    frame_.values[inst.result.id] = location;
                } else if (inst.has_result) { //其他SSA结果
                    allocateValue(frame_, inst.result, cursor, next_register,
                                sizeOf(inst.result.type), alignOf(inst.result.type),
                                inst.opcode == ir::IROpcode::Call);
                }

                // 为函数内部调用其它函数预留缓冲空间
                if (inst.opcode == ir::IROpcode::Call && !isExternalFunction(inst.callee.name)) {
                    std::size_t args_size = 0;
                    for (const ir::IRValue& argument : inst.operands) {
                        const std::size_t alignment = alignOf(argument.type);
                        max_outgoing_align = std::max(max_outgoing_align, alignment);
                        args_size = alignTo(args_size, alignment);
                        args_size += sizeOf(argument.type);
                    }
                    max_outgoing_size = std::max(max_outgoing_size, args_size);
                }
            }
        }

        // 不同调用不会同时使用这块区域，按最大的一次调用预留空间
        frame_.outgoing_args_size = max_outgoing_size;
        if (max_outgoing_size != 0) {
            frame_.outgoing_args_offset = static_cast<int>(reserve(cursor, max_outgoing_size, max_outgoing_align));
        }

        frame_.incoming_args_offset = static_cast<int>(reserve(cursor, 4, 4));
        frame_.incoming_ret_offset = static_cast<int>(reserve(cursor, 4, 4));

        frame_.ra_offset = static_cast<int>(reserve(cursor, 4, 4));
        for (PhysReg reg : frame_.used_registers) {
            frame_.saved_register_offsets[reg] = static_cast<int>(reserve(cursor, 4, 4));
        }

        frame_.frame_size = static_cast<int>(alignTo(cursor, 16));
    }

    // 计算栈上地址
    void CodeGenerator::stackAddress(PhysReg dst, int offset) {
        const char* reg = registerName(dst);

        if (offset >= -2048 && offset <= 2047) {
            *out_ << "\taddi " << reg << ", sp, " << offset << "\n";
        } else { //超过立即数范围，拆分为两条指令
            *out_ << "\tli " << reg << ", " << offset << "\n";
            *out_ << "\tadd " << reg << ", sp, " << reg << "\n";
        }
    }

    // 从栈帧读取一个字或一个字节
    void CodeGenerator::stackLoad(PhysReg dst, int offset, bool byte) {
        const char* reg = registerName(dst);
        const char* op = byte ? "lbu" : "lw";//位数不同会使用lbu和lw两种不同指令

        if (offset >= -2048 && offset <= 2047) {
            *out_ << "\t" << op << " " << reg << ", " << offset << "(sp)\n";
        } else {
            PhysReg temp = dst == PhysReg::T3 ? PhysReg::T2 : PhysReg::T3;
            const char* temp_name = registerName(temp);

            *out_ << "\tli " << temp_name << ", " << offset << "\n";
            *out_ << "\tadd " << temp_name << ", sp, " << temp_name << "\n";
            *out_ << "\t" << op << " " << reg << ", 0(" << temp_name << ")\n";
        }
    }

    // 向栈帧写入一个字或一个字节，同上
    void CodeGenerator::stackStore(PhysReg src, int offset, bool byte) {
        const char* reg = registerName(src);
        const char* op = byte ? "sb" : "sw";

        if (offset >= -2048 && offset <= 2047) {
            *out_ << "\t" << op << " " << reg << ", " << offset << "(sp)\n";
        } else {
            PhysReg temp = src == PhysReg::T3 ? PhysReg::T2 : PhysReg::T3;
            const char* temp_name = registerName(temp);

            *out_ << "\tli " << temp_name << ", " << offset << "\n";
            *out_ << "\tadd " << temp_name << ", sp, " << temp_name << "\n";
            *out_ << "\t" << op << " " << reg << ", 0(" << temp_name << ")\n";
        }
    }

    // 读取IRValue的值到指定寄存器
    void CodeGenerator::loadValue(const ir::IRValue& value, PhysReg dst) {
        const char* reg = registerName(dst);

        switch (value.kind) {
            case ir::IRValueKind::IntegerConstant:
                *out_ << "\tli " << reg << ", " << value.integer << "\n";
                return;

            case ir::IRValueKind::Null:
            case ir::IRValueKind::ZeroInitializer:
            case ir::IRValueKind::Undef:
                *out_ << "\tli " << reg << ", 0\n";
                return;

            case ir::IRValueKind::Global:
                *out_ << "\tla " << reg << ", " << value.name << "\n";
                return;

            case ir::IRValueKind::Temporary: // 分为三种不同存储方式
            case ir::IRValueKind::Parameter: {
                const ValueLocation& location = frame_.values.at(value.id);

                if (location.kind == LocationKind::Register) {
                    if (location.reg != dst) {
                        *out_ << "\tmv " << reg << ", " << registerName(location.reg) << "\n";
                    }

                } else if (location.kind == LocationKind::Alloca) {
                    // Alloca读取的就是对象地址
                    stackAddress(dst, location.offset);
                } else {
                    // SSA需要通过地址访问
                    if (isAggregateType(value.type)) {
                        throw std::runtime_error(
                            "Aggregate value must be accessed by address"
                        );
                    }

                    stackLoad(dst, location.offset, value.type.kind == ir::IRTypeKind::Integer && value.type.bits <= 8);
                }
                return;
            }
        }
    }

    // 将指定寄存器中的值保存到 IRValue 对应的位置
    void CodeGenerator::saveValue(const ir::IRValue& value, PhysReg src) {
        const char* reg = registerName(src);

        if (value.kind != ir::IRValueKind::Temporary && value.kind != ir::IRValueKind::Parameter) {
            throw std::runtime_error("Invalid destination IRValue");
        }

        const ValueLocation& location = frame_.values.at(value.id);

        if (location.kind == LocationKind::Register) {
            if (location.reg != src) {
                *out_ << "\tmv " << registerName(location.reg)
                    << ", " << reg << "\n";
            }
        } else if (location.kind == LocationKind::Stack) {
            if (isAggregateType(value.type)) {
                throw std::runtime_error(
                    "Aggregate value requires memory copy"
                );
            }

            stackStore(src, location.offset, value.type.kind == ir::IRTypeKind::Integer && value.type.bits <= 8);
        }
    }

    // 获取IRValue对象的地址
    void CodeGenerator::loadValueAddress(
        const ir::IRValue& value,
        PhysReg dst
    ) {
        if (value.kind == ir::IRValueKind::Global) {
            *out_ << "\tla " << registerName(dst)
                << ", " << value.name << "\n";
            return;
        }

        if (value.kind != ir::IRValueKind::Temporary &&  value.kind != ir::IRValueKind::Parameter) {
            throw std::runtime_error("Value has no address");
        }

        const ValueLocation& location = frame_.values.at(value.id);

        if (location.kind == LocationKind::Alloca) {
            stackAddress(dst, location.offset);
        } else if (value.type.kind == ir::IRTypeKind::Pointer) {
            loadValue(value, dst);//指针值本身就是地址
        } else if (location.kind == LocationKind::Stack && isAggregateType(value.type)) {
            stackAddress(dst, location.offset);
        } else {
            throw std::runtime_error("Value is not addressable");
        }
    }
} 
