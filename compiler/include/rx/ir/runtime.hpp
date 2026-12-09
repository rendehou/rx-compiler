#pragma once

#include <cstdint>
#include <string>
#include "rx/ir/ir.hpp"

namespace rx::ir {

// Small IR construction utilities. Not the target program's C Runtime.
class IRHelper {
public:
    static IRType integerType(unsigned bits) {
        IRType type;
        type.kind = IRTypeKind::Integer;
        type.bits = bits;
        return type;
    }

    static IRType pointerType() {
        IRType type;
        type.kind = IRTypeKind::Pointer;
        return type;
    }

    static IRType voidType() {
        IRType type;
        type.kind = IRTypeKind::Void;
        return type;
    }

    static IRType vecHeaderType() {
        IRType type;
        type.kind = IRTypeKind::LiteralStruct;
        type.fields = {pointerType(), integerType(32), integerType(32)};
        return type;
    }

    static IRValue runtimeFunction(const std::string& name) {
        IRValue value;
        value.kind = IRValueKind::Global;
        value.type = pointerType();
        value.name = name;
        return value;
    }

    static std::size_t alignTo(std::size_t value, std::size_t alignment) {
        return ((value + alignment - 1) / alignment) * alignment;
    }
};

} // namespace rx::ir
