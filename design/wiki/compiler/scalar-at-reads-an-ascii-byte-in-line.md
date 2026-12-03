# `scalar_at` reads an ASCII byte in line

ms1 called `msrt_string_scalar_at` for every `text.scalar_at(i)`; C reads the byte in line when it is ASCII and calls the runtime only otherwise. `exprparse`'s tokenizer spent about 2.5G of 13G instructions in that call.

- `MOP_STR_SCALAR_AT` in `emit_llvm.ms` checks `offset <u length`, reads the byte (inline strings keep bytes in their two words, others behind the pointer) and answers it when below 0x80. Anything else (a continuation or multibyte byte, an offset out of range, a default) calls the runtime as before.
- A 5 MB scan: 0.020 s to 0.0098 s. Cranelift (Debug) still calls the runtime.
