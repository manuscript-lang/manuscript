// ms: allow_effect ffi

// Manuscript `extern fn` bindings to `src/compiler/llvm/llvm_shim.c`
// (`libms_llvm_shim.a`).
import Bytes from "@std/bytes.ms"

export extern fn ms_llvm_shim_load(path String) Int

export extern fn ms_llvm_shim_compile(
	library,
	triple,
	pipeline String,
	codegen_level Int,
	fast_codegen,
	vectorize,
	verify,
	assembly Bool,
	ir Bytes,
) Bytes

export extern fn ms_llvm_shim_compile_batch(
	library,
	triple,
	pipeline String,
	codegen_level Int,
	fast_codegen,
	vectorize,
	verify Bool,
	irs List[Bytes],
) List[Bytes]

export extern fn ms_llvm_shim_error() String

export fn compile_llvm_ir(
	library,
	triple,
	pipeline String,
	codegen_level Int,
	ir String,
) Bytes! {
	if ms_llvm_shim_load(library) != 0 {
		return error(Error(f"llvm load failed: {ms_llvm_shim_error()}"))
	}

	obj := ms_llvm_shim_compile(
		library,
		triple,
		pipeline,
		codegen_level,
		false,
		codegen_level >= 2,
		false,
		false,
		ir.to_bytes(),
	)
	if obj.is_empty() {
		return error(Error(f"llvm compile failed: {ms_llvm_shim_error()}"))
	}

	return ok(obj)
}

export fn compile_llvm_ir_batch(
	library,
	triple,
	pipeline String,
	codegen_level Int,
	irs List[String],
) List[Bytes]! {
	if irs.is_empty() { return ok([]) }
	if ms_llvm_shim_load(library) != 0 {
		return error(Error(f"llvm load failed: {ms_llvm_shim_error()}"))
	}

	raw := irs.map(s => s.to_bytes())
	objs := ms_llvm_shim_compile_batch(
		library,
		triple,
		pipeline,
		codegen_level,
		false,
		codegen_level >= 2,
		false,
		raw,
	)
	if objs.length() != irs.length() {
		return error(Error(f"llvm batch compile failed: {ms_llvm_shim_error()}"))
	}

	return ok(objs)
}
