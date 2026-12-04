cmake_minimum_required(VERSION 3.18)
project(rx_ir_generator_smoke LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(ir_generator_smoke_test
    ir_generator_smoke_test.cpp
    ../../src/ast/ast.cpp
    ../../src/semantic/checker.cpp
    ../../src/semantic/collector.cpp
    ../../src/semantic/constevaluator.cpp
    ../../src/semantic/declaration.cpp
    ../../src/semantic/scope.cpp
    ../../src/semantic/type.cpp
    ../../src/ir/builder.cpp
    ../../src/ir/generator.cpp
    ../../src/ir/printer.cpp
)
target_include_directories(ir_generator_smoke_test PRIVATE ../../include)
enable_testing()
add_test(NAME ir_generator_smoke_test COMMAND ir_generator_smoke_test)
