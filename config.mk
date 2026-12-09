# The Online Judge invokes these commands through "make test".
# BUILD always builds the C++ compiler. Runtime assembly is optional because
# semantic-only OJ environments may not provide clang-22.
# Rust reference support remains for CODEGEN until the native backend is ready.

BUILD = cmake -S . -B target/cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF && \
    cmake --build target/cmake --target rx_compiler_cli --parallel 2 && \
    if command -v cargo >/dev/null 2>&1; then \
        CARGO_PROFILE_RELEASE_LTO=true cargo build --quiet --locked --release \
            --manifest-path crates/rx/Cargo.toml \
            --target-dir target/reference \
            --target riscv32im-unknown-none-elf; \
    fi && \
    ( : > {runtime}; \
      if command -v clang-22 >/dev/null 2>&1; then \
          clang-22 --target=riscv32-unknown-none-elf -march=rv32im -mabi=ilp32 \
              -O2 -fno-builtin -S compiler/src/ir/runtime.c -o {runtime} || \
          { echo "warning: runtime compilation failed; skipping runtime assembly" >&2; : > {runtime}; }; \
      else \
          echo "warning: clang-22 unavailable; skipping runtime assembly" >&2; \
      fi; \
    )

# The C++ compiler is used for semantic tests.
# Exit 0 to accept {source}, 1 to reject it.
SEMANTIC = target/cmake/rx_compiler_cli {source}

# IR uses the C++ IRGenerator and IRPrinter. CODEGEN still uses Rust reference.
IR = target/cmake/rx_compiler_cli --stage ir {source} -o {output}

CODEGEN = RUST_MIN_STACK=16777216 RX_SOURCE={source} $(REFERENCE_RUSTC) --crate-type=staticlib \
    --emit=asm={output},link={output}.a -C opt-level=2 -C lto=fat \
    -C llvm-args=-riscv-no-aliases crates/rx/src/entry.rs && \
    $(PYTHON) scripts/strip_asm_debug.py {output}

RUN = xmake run -P vendor/REIMU reimu --memory=256M --stack=1M \
    -f {output},{runtime} -o {stdout} -p {profile} 1>&2

# Rust reference helper; remove once all stages use the C++ compiler.
# v0 symbols avoid quoted section names that REIMU does not recognize.
REFERENCE_RUSTC = rustc \
    --edition=2021 \
    --target=riscv32im-unknown-none-elf \
    --crate-name=rx_test \
    -Awarnings -Aarithmetic_overflow \
    -C overflow-checks=off -C panic=abort -C symbol-mangling-version=v0 \
    --extern rx=target/reference/riscv32im-unknown-none-elf/release/librx.rlib \
    -L dependency=target/reference/riscv32im-unknown-none-elf/release/deps
