{
    depfiles = "frontend.o: src/interpreter/frontend.cpp include/assembly/assembly.h  include/assembly/forward.h include/riscv/register.h  include/declarations.h include/assembly/layout.h include/config/config.h  include/utility/deleter.h include/interpreter/interpreter.h  include/utility/any.h\
",
    depfiles_format = "gcc",
    values = {
        "/usr/bin/g++",
        {
            "-m64",
            "-fvisibility=hidden",
            "-fvisibility-inlines-hidden",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wpedantic",
            "-O3",
            "-std=c++23",
            "-Iinclude",
            "-isystem",
            "/home/ark_en/.xmake/packages/f/fmt/12.2.0/63ee3836c55c4efba77d98c480b4ecd3/include",
            "-Wswitch-default",
            "-Wno-gnu-zero-variadic-macro-arguments",
            "-DNDEBUG"
        }
    },
    files = {
        "src/interpreter/frontend.cpp"
    }
}