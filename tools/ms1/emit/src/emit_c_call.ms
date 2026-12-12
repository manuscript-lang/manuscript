// The LLVM side of a call to C that passes or returns a C struct by value: the
// declaration and the call follow `c_classify` (`@mir/c_call.ms`); this file only maps
// its parts to LLVM. A struct is copied between its Manuscript value and C layout in a
// stack area, and the parts are loaded from (or stored to) that area.
import (
	EmitCtx, llvm_ty_ctx from "./shape.ms",
	CArg,
	CSig,
	C_EXT_SIGN,
	C_EXT_ZERO,
	C_PART_F32,
	C_PART_F64,
	C_PART_I16,
	C_PART_I32,
	C_PART_I8,
	C_PASS_ADDRESS,
	C_PASS_PARTS,
	C_PASS_SRET,
	c_area_bytes,
	c_classify,
	c_ext,
	c_layout,
	c_operand_order,
	is_c_struct,
	is_nullable_word_struct from "@mir/c_call.ms",
	MIR_TY_BOOL, MIR_TY_STRUCT_BASE, MIR_TY_VOID, MirFunc, MirModule from "@mir/mir.ms",
)

fn part_ty(kind Int) String {
	if kind == C_PART_I8 { return "i8" }
	if kind == C_PART_I16 { return "i16" }
	if kind == C_PART_I32 { return "i32" }
	if kind == C_PART_F32 { return "float" }
	if kind == C_PART_F64 { return "double" }

	return "i64"
}

fn ext_attr(ty UInt32) String {
	ext := c_ext(ty)
	if ext == C_EXT_ZERO { return " zeroext" }
	if ext == C_EXT_SIGN { return " signext" }

	return ""
}

// A C pointer (`Ptr[T]`/`ConstPtr[T]`, an `extern type`): one word, held in a one-field
// struct.
fn is_word_struct(module &MirModule, ty UInt32) Bool {
	if (
		ty < MIR_TY_STRUCT_BASE or is_c_struct(module, ty)
		or is_nullable_word_struct(module, ty)
	) {
		return false
	}

	at := (ty - MIR_TY_STRUCT_BASE).to_int()
	return at < module.structs.length().to_int_wrapping() and module.structs[at].is_word
}

// The LLVM type of a scalar C operand: Bool crosses as `i8`, a C pointer (or `?`) as
// `i64`.
fn plain_ty(ctx &EmitCtx, module &MirModule, ty UInt32) String {
	if ty == MIR_TY_BOOL { return "i8" }
	if is_word_struct(module, ty) or is_nullable_word_struct(module, ty) {
		return "i64"
	}

	return llvm_ty_ctx(ctx, module, ty)
}

// Converts a nullable word struct (`{ i1, { i64 } }`) in `val` to an `i64` C pointer
// (`0` = null).
fn emit_opt_ptr_to_i64(lty, val, tag &String, var lines &List[String]) String {
	lines.append(f"  %opt_t{tag} = extractvalue {lty} {val}, 0")
	lines.append(f"  %opt_w{tag} = extractvalue {lty} {val}, 1, 0")
	lines.append(f"  %opt_i{tag} = select i1 %opt_t{tag}, i64 %opt_w{tag}, i64 0")
	return f"%opt_i{tag}"
}

// Converts an `i64` C pointer (`0` = null) in `raw` to a nullable word struct
// `{ i1, { i64 } }` in `dest`.
fn emit_i64_to_opt_ptr(lty, raw, dest, tag &String, var lines &List[String]) Void {
	lines.append(f"  %op_nz{tag} = icmp ne i64 {raw}, 0")
	lines.append(
		f"  %op_s0{tag} = insertvalue {lty} zeroinitializer, i1 %op_nz{tag}, 0"
	)
	lines.append(f"  {dest} = insertvalue {lty} %op_s0{tag}, i64 {raw}, 1, 0")
}

// One scalar of a C struct value: the `extractvalue` indices that reach it in the
// Manuscript value, and its LLVM type there.
type Leaf {
	path String
	ty UInt32
}

// The leaves of C struct `ty` in field order, as `c_layout` lists their offsets.
fn leaves_of(module &MirModule, ty UInt32, prefix &String, var out &List[Leaf]) Void {
	st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]

	for fi in 0..st.field_types.length().to_int_wrapping() {
		fty := st.field_types[fi]
		path := if prefix == "" { f"{fi}" } else { f"{prefix}, {fi}" }

		if is_c_struct(module, fty) {
			leaves_of(module, fty, path, out)
		} else if is_word_struct(module, fty) {
			out.append(Leaf(f"{path}, 0", fty))
		} else {
			out.append(Leaf(path, fty))
		}
	}
}

// The memory type of a leaf in C layout.
fn mem_ty(ctx &EmitCtx, module &MirModule, ty UInt32) String {
	if ty == MIR_TY_BOOL { return "i8" }
	if is_word_struct(module, ty) or is_nullable_word_struct(module, ty) {
		return "i64"
	}

	return llvm_ty_ctx(ctx, module, ty)
}

// Stores struct value `value` of type `ty` into C layout at `area`.
fn store_c(
	ctx &EmitCtx, module &MirModule, ty UInt32, value, area, tag &String,
	var lines &List[String]
) Void {
	sty := llvm_ty_ctx(ctx, module, ty)
	layout := c_layout(module, ty)
	var leaves List[Leaf] = []
	leaves_of(module, ty, "", leaves)

	for at in 0..leaves.length().to_int_wrapping() {
		leaf := leaves[at]
		mty := mem_ty(ctx, module, leaf.ty)
		lines.append(f"  %cs{tag}_{at} = extractvalue {sty} {value}, {leaf.path}")

		var stored = f"%cs{tag}_{at}"

		if leaf.ty == MIR_TY_BOOL {
			lines.append(f"  %csb{tag}_{at} = zext i1 %cs{tag}_{at} to i8")
			stored = f"%csb{tag}_{at}"
		} else if is_nullable_word_struct(module, leaf.ty) {
			stored = emit_opt_ptr_to_i64(
				llvm_ty_ctx(ctx, module, leaf.ty), f"%cs{tag}_{at}", f"_{tag}_{at}",
				lines
			)
		}

		lines.append(
			f"  %csp{tag}_{at} = getelementptr i8, ptr {area}, i64 {layout.offsets[at]}"
		)
		lines.append(f"  store {mty} {stored}, ptr %csp{tag}_{at}, align 1")
	}
}

// Loads a struct of type `ty` from C layout at `area` into `%v{id}`.
fn load_c(
	ctx &EmitCtx, module &MirModule, ty UInt32, area &String, id UInt32,
	var lines &List[String]
) Void {
	sty := llvm_ty_ctx(ctx, module, ty)
	layout := c_layout(module, ty)
	var leaves List[Leaf] = []
	leaves_of(module, ty, "", leaves)

	var acc = "zeroinitializer"

	for at in 0..leaves.length().to_int_wrapping() {
		leaf := leaves[at]
		mty := mem_ty(ctx, module, leaf.ty)
		lines.append(
			f"  %clp{id}_{at} = getelementptr i8, ptr {area}, i64 {layout.offsets[at]}"
		)
		lines.append(f"  %cl{id}_{at} = load {mty}, ptr %clp{id}_{at}, align 1")

		var loaded = f"%cl{id}_{at}"
		var lty = mty

		if leaf.ty == MIR_TY_BOOL {
			lines.append(f"  %clb{id}_{at} = icmp ne i8 %cl{id}_{at}, 0")
			loaded = f"%clb{id}_{at}"
			lty = "i1"
		} else if is_nullable_word_struct(module, leaf.ty) {
			lty = llvm_ty_ctx(ctx, module, leaf.ty)
			loaded = f"%clo{id}_{at}"
			emit_i64_to_opt_ptr(lty, f"%cl{id}_{at}", loaded, f"_{id}_{at}", lines)
		}

		name := if at + 1 == leaves.length().to_int_wrapping() { f"%v{id}" } else { f"%ci{id}_{at}" }
		lines.append(f"  {name} = insertvalue {sty} {acc}, {lty} {loaded}, {leaf.path}")
		acc = name
	}

	if leaves.is_empty() {
		lines.append(f"  %v{id} = insertvalue {sty} zeroinitializer, i8 0, 0")
	}
}

// Unaligned C load (`MOP_C_LOAD`) of a scalar, nullable pointer, or C struct at `addr`
// into `%v{id}`.
export fn emit_c_load(
	ctx &EmitCtx, module &MirModule, ty, addr, id UInt32, var lines &List[String]
) Void {
	lines.append(f"  %ca{id} = inttoptr i64 %v{addr} to ptr")

	if is_c_struct(module, ty) {
		load_c(ctx, module, ty, f"%ca{id}", id, lines)
		return
	}

	if is_nullable_word_struct(module, ty) {
		lines.append(f"  %cnr{id} = load i64, ptr %ca{id}, align 1")
		emit_i64_to_opt_ptr(
			llvm_ty_ctx(ctx, module, ty), f"%cnr{id}", f"%v{id}", f"ld{id}", lines
		)
		return
	}

	lines.append(
		f"  %v{id} = load {llvm_ty_ctx(ctx, module, ty)}, ptr %ca{id}, align 1"
	)
}

// Unaligned C store (`MOP_C_STORE`) of a scalar, Bool, nullable pointer, or C struct at
// `addr`.
export fn emit_c_store(
	ctx &EmitCtx, module &MirModule, vty, addr, val, id UInt32, var lines &List[String]
) Void {
	lines.append(f"  %ca{id} = inttoptr i64 %v{addr} to ptr")

	if is_c_struct(module, vty) {
		store_c(ctx, module, vty, f"%v{val}", f"%ca{id}", f"st{id}", lines)
		return
	}

	if is_nullable_word_struct(module, vty) {
		raw := emit_opt_ptr_to_i64(
			llvm_ty_ctx(ctx, module, vty), f"%v{val}", f"st{id}", lines
		)
		lines.append(f"  store i64 {raw}, ptr %ca{id}, align 1")
		return
	}

	if vty == MIR_TY_BOOL {
		lines.append(f"  %cb{id} = zext i1 %v{val} to i8")
		lines.append(f"  store i8 %cb{id}, ptr %ca{id}, align 1")
		return
	}

	lines.append(
		f"  store {llvm_ty_ctx(ctx, module, vty)} %v{val}, ptr %ca{id}, align 1"
	)
}

// The alignment of a struct's stack copy or result area: at least a word.
fn stack_align(arg &CArg) Int => if arg.align > 8 { arg.align } else { 8 }

// The parameter types a struct argument passes as.
fn struct_param_tys(arg &CArg) List[String] {
	if arg.pass == C_PASS_ADDRESS { return ["ptr"] }
	return arg.parts.map(kind => part_ty(kind))
}

// One unused filler per register `sig` leaves free (`c_operand_order`), with `value`
// after each type.
fn fillers(sig &CSig, value &String) List[String] {
	var out = (0..sig.free_ints).map(unused => f"i64{value}")
	out.extend((0..sig.free_floats).map(unused => f"double{value}"))
	return out
}

// The LLVM type a C struct result in registers comes back as.
fn parts_ret_ty(arg &CArg) String {
	if arg.parts.length() == 1 { return part_ty(arg.parts[0]) }
	return f"\{ {arg.parts.map(k => part_ty(k)).join(", ")} \}"
}

// The `declare` line of extern `f` when it passes or returns a C struct by value.
export fn c_declare(
	ctx &EmitCtx, module &MirModule, f &MirFunc, symbol &String
) String {
	sig := c_classify(module, f, module.c_abi)
	var ptys List[String] = []
	var rty = "void"

	if sig.ret.pass == C_PASS_SRET {
		ptys.append(f"ptr sret([{sig.ret.size} x i8]) align {stack_align(sig.ret)}")
	} else if sig.ret.pass == C_PASS_PARTS {
		rty = parts_ret_ty(sig.ret)
	} else if f.ret_type != MIR_TY_VOID {
		rty = plain_ty(ctx, module, f.ret_type)
	}

	for p in c_operand_order(sig) {
		if p < 0 {
			ptys.extend(fillers(sig, ""))
			continue
		}

		pty := f.local_types[p]

		if is_c_struct(module, pty) {
			ptys.extend(struct_param_tys(sig.params[p]))
		} else {
			ptys.append(f"{plain_ty(ctx, module, pty)}{ext_attr(pty)}")
		}
	}

	return f"declare {rty} @{symbol}({ptys.join(", ")})"
}

// The arguments that pass struct `arg_id` as classified, copying it into C layout
// first.
fn struct_args(
	ctx &EmitCtx, module &MirModule, pty UInt32, arg &CArg, arg_id UInt32, tag &String,
	var lines &List[String]
) List[String] {
	area := f"%ca{tag}"
	bytes := c_area_bytes(arg)
	lines.append(f"  {area} = alloca [{bytes} x i8], align 16")
	lines.append(f"  store [{bytes} x i8] zeroinitializer, ptr {area}, align 16")
	store_c(ctx, module, pty, f"%v{arg_id}", area, tag, lines)
	if arg.pass == C_PASS_ADDRESS { return [f"ptr {area}"] }

	var out List[String] = []

	for k in 0..arg.parts.length().to_int_wrapping() {
		pt := part_ty(arg.parts[k])
		lines.append(
			f"  %cpp{tag}_{k} = getelementptr i8, ptr {area}, i64 {arg.part_offsets[k]}"
		)
		lines.append(f"  %cp{tag}_{k} = load {pt}, ptr %cpp{tag}_{k}, align 1")
		out.append(f"{pt} %cp{tag}_{k}")
	}

	return out
}

// A scalar argument as C takes it.
fn plain_arg(
	ctx &EmitCtx, module &MirModule, pty, arg_id UInt32, tag &String,
	var lines &List[String]
) String {
	if pty == MIR_TY_BOOL {
		lines.append(f"  %cb{tag} = zext i1 %v{arg_id} to i8")
		return f"i8 zeroext %cb{tag}"
	}

	if is_word_struct(module, pty) {
		lines.append(
			f"  %cw{tag} = extractvalue {llvm_ty_ctx(ctx, module, pty)} %v{arg_id}, 0"
		)
		return f"i64 %cw{tag}"
	}

	if is_nullable_word_struct(module, pty) {
		raw := emit_opt_ptr_to_i64(
			llvm_ty_ctx(ctx, module, pty), f"%v{arg_id}", f"a{tag}", lines
		)
		return f"i64 {raw}"
	}

	return f"{llvm_ty_ctx(ctx, module, pty)}{ext_attr(pty)} %v{arg_id}"
}

// A scalar result into `%v{id}`.
fn plain_result(
	ctx &EmitCtx, module &MirModule, ty UInt32, call &String, id UInt32,
	var lines &List[String]
) Void {
	if ty == MIR_TY_BOOL {
		lines.append(f"  %cr{id} = call i8 {call}")
		lines.append(f"  %v{id} = icmp ne i8 %cr{id}, 0")
		return
	}

	if is_word_struct(module, ty) {
		lines.append(f"  %cr{id} = call i64 {call}")
		lines.append(
			f"  %v{id} = insertvalue {llvm_ty_ctx(ctx, module, ty)} undef, i64 %cr{id}, 0"
		)
		return
	}

	if is_nullable_word_struct(module, ty) {
		lines.append(f"  %cr{id} = call i64 {call}")
		emit_i64_to_opt_ptr(
			llvm_ty_ctx(ctx, module, ty), f"%cr{id}", f"%v{id}", f"r{id}", lines
		)
		return
	}

	lines.append(f"  %v{id} = call {llvm_ty_ctx(ctx, module, ty)} {call}")
}

// The call of extern `callee` with argument ids `args`, result `%v{id}` of type `ty`.
// `target` is what is called: `@name`, or the pointer a `CFn` holds.
export fn emit_c_call(
	ctx &EmitCtx, module &MirModule, callee &MirFunc, target &String,
	args &List[UInt32], id, ty UInt32, var lines &List[String]
) Void {
	sig := c_classify(module, callee, module.c_abi)
	var strs List[String] = []

	if sig.ret.pass == C_PASS_SRET {
		lines.append(f"  %crs{id} = alloca [{c_area_bytes(sig.ret)} x i8], align 16")
		strs.append(
			f"ptr sret([{sig.ret.size} x i8]) align {stack_align(sig.ret)} %crs{id}"
		)
	}

	for p in c_operand_order(sig) {
		if p < 0 {
			strs.extend(fillers(sig, " undef"))
			continue
		}

		pty := callee.local_types[p]
		tag := f"{id}_{p}"

		if is_c_struct(module, pty) {
			strs.extend(
				struct_args(
					ctx, module, pty, sig.params[p], args[p], tag, lines
				)
			)
		} else {
			strs.append(plain_arg(ctx, module, pty, args[p], tag, lines))
		}
	}

	call := f"{target}({strs.join(", ")})"

	if sig.ret.pass == C_PASS_SRET {
		lines.append(f"  call void {call}")
		load_c(ctx, module, ty, f"%crs{id}", id, lines)
		return
	}

	if sig.ret.pass == C_PASS_PARTS {
		rty := parts_ret_ty(sig.ret)
		area := f"%crs{id}"
		lines.append(f"  {area} = alloca [{c_area_bytes(sig.ret)} x i8], align 16")
		lines.append(f"  %crv{id} = call {rty} {call}")

		for k in 0..sig.ret.parts.length().to_int_wrapping() {
			pt := part_ty(sig.ret.parts[k])
			var value = f"%crv{id}"

			if sig.ret.parts.length() > 1 {
				lines.append(f"  %crx{id}_{k} = extractvalue {rty} %crv{id}, {k}")
				value = f"%crx{id}_{k}"
			}

			lines.append(
				f"  %crp{id}_{k} = getelementptr i8, ptr {area}, i64 {sig.ret.part_offsets[k]}"
			)
			lines.append(f"  store {pt} {value}, ptr %crp{id}_{k}, align 1")
		}

		load_c(ctx, module, ty, area, id, lines)
		return
	}

	if ty == MIR_TY_VOID {
		lines.append(f"  call void {call}")
		return
	}

	plain_result(ctx, module, ty, call, id, lines)
}
