// Packed SoA MIR -> LLVM IR text emitter (Release backend).
// Emits checked overflow/division traps (exit 134), nominal struct types,
// static MsString literals, `extern fn` declarations, and `msrt_start` bootstrap.
import (
	MS_EXIT_ABORT from "@abi/abi.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_STRING,
	MIR_TY_VOID,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BRIF,
	MOP_CALL,
	MOP_CMP_EQ,
	MOP_CMP_GT,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_CMP_NE,
	MOP_DIV_CHK,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_ICONST,
	MOP_JMP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MOD_CHK,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_OR,
	MOP_PRINT_INT,
	MOP_PRINT_STR,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_SUB_CHK,
	MirFunc,
	MirModule from "@mir/mir.ms",
)

STATIC_STR_TAG Int := -9223372036854775807 - 1
STRUCT_TY_BASE UInt32 := 100

fn llvm_ty(module MirModule, ty UInt32) String {
	if ty == MIR_TY_VOID { return "void" }
	if ty == MIR_TY_BOOL { return "i1" }
	if ty == MIR_TY_STRING { return "%MsString" }
	if ty >= STRUCT_TY_BASE {
		return f"%struct.{module.structs[(ty - STRUCT_TY_BASE).to_int()].name}"
	}

	return "i64"
}

fn hex_digit(n Int) String => "0123456789ABCDEF".slice(n, n + 1)

fn llvm_escape_bytes(text String) String {
	raw := text.view_bytes()
	var parts = List[String]()

	for i in 0..raw.length() {
		b := raw.get(i).to_int()

		if b >= 32 and b <= 126 and b != 34 and b != 92 {
			parts.append(text.slice(i, i + 1))
		} else {
			parts.append(f"\\{hex_digit(b / 16)}{hex_digit(b % 16)}")
		}
	}

	return parts.join("")
}

fn emit_checked_binop(intrinsic String, id, a, b UInt32, var lines List[String]) Void {
	lines.append(f"  %ov{id} = call \{ i64, i1 \} @{intrinsic}(i64 %v{a}, i64 %v{b})")
	lines.append(f"  %v{id} = extractvalue \{ i64, i1 \} %ov{id}, 0")
	lines.append(f"  %of{id} = extractvalue \{ i64, i1 \} %ov{id}, 1")
	lines.append(f"  br i1 %of{id}, label %trap{id}, label %ok{id}")
	lines.append(f"trap{id}:")
	lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
	lines.append("  unreachable")
	lines.append(f"ok{id}:")
}

fn emit_inst(
	module MirModule,
	f MirFunc,
	f_idx Int,
	id UInt32,
	var lines List[String],
) Void {
	i := id.to_int()
	op := f.ops[i]
	ty := f.tys[i]
	a := f.a[i]
	b := f.b[i]

	if op == MOP_ICONST {
		lines.append(f"  %v{id} = add i64 0, {f.ints[a.to_int()]}")
		return
	}

	if op == MOP_BCONST {
		lines.append(f"  %v{id} = add i1 0, {a}")
		return
	}

	if op == MOP_SCONST {
		s := f.strings[a.to_int()]
		tagged := STATIC_STR_TAG + s.view_bytes().length()
		lines.append(
			f"  %s0_{id} = insertvalue %MsString undef, ptr @.str.{f_idx}.{a}, 0"
		)
		lines.append(f"  %v{id} = insertvalue %MsString %s0_{id}, i64 {tagged}, 1")
		return
	}

	if op == MOP_STRUCT_INIT {
		st := module.structs[a.to_int()]
		sty := f"%struct.{st.name}"
		ex := b.to_int()
		fc := f.extra[ex].to_int()
		var cur = "undef"
		var fi = 0

		while fi < fc {
			val_id := f.extra[ex + 1 + fi]
			fty := llvm_ty(module, st.field_types[fi])
			dst := if fi + 1 == fc { f"%v{id}" } else { f"%si_{id}_{fi}" }
			lines.append(f"  {dst} = insertvalue {sty} {cur}, {fty} %v{val_id}, {fi}")
			cur = dst
			fi += 1
		}

		if fc == 0 {
			lines.append(f"  %v{id} = alloca {sty}")
		}
		return
	}

	if op == MOP_FIELD_GET {
		sty := llvm_ty(module, f.tys[a.to_int()])
		lines.append(f"  %v{id} = extractvalue {sty} %v{a}, {b}")
		return
	}

	if op == MOP_FIELD_SET {
		sty := llvm_ty(module, f.local_types[a.to_int()])
		ex := b.to_int()
		fidx := f.extra[ex]
		val_id := f.extra[ex + 1]
		fty := llvm_ty(module, f.tys[val_id.to_int()])
		lines.append(
			f"  %fp{id} = getelementptr inbounds {sty}, ptr %l{a}, i32 0, i32 {fidx}"
		)
		lines.append(f"  store {fty} %v{val_id}, ptr %fp{id}")
		return
	}

	if op == MOP_PRINT_STR {
		lines.append(f"  %ps{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %ps{id}")
		lines.append(f"  call void @msrt_io_write_stdout_end(ptr %ps{id}, ptr @.ms_nl)")
		return
	}

	if op == MOP_PRINT_INT {
		lines.append(f"  %pi{id} = alloca %MsString")
		lines.append(f"  call void @msrt_int_to_string(i64 %v{a}, ptr %pi{id})")
		lines.append(f"  call void @msrt_io_write_stdout_end(ptr %pi{id}, ptr @.ms_nl)")
		return
	}

	if op == MOP_LOCAL_LOAD {
		lty := llvm_ty(module, f.local_types[a.to_int()])
		lines.append(f"  %v{id} = load {lty}, ptr %l{a}")
		return
	}

	if op == MOP_LOCAL_ADDR {
		lines.append(f"  %v{id} = getelementptr i8, ptr %l{a}, i64 0")
		return
	}

	if op == MOP_LOCAL_STORE {
		lty := llvm_ty(module, f.local_types[a.to_int()])
		lines.append(f"  store {lty} %v{b}, ptr %l{a}")
		return
	}

	if op == MOP_NEG_CHK {
		lines.append(
			f"  %ov{id} = call \{ i64, i1 \} @llvm.ssub.with.overflow.i64(i64 0, i64 %v{a})"
		)
		lines.append(f"  %v{id} = extractvalue \{ i64, i1 \} %ov{id}, 0")
		lines.append(f"  %of{id} = extractvalue \{ i64, i1 \} %ov{id}, 1")
		lines.append(f"  br i1 %of{id}, label %trap{id}, label %ok{id}")
		lines.append(f"trap{id}:")
		lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
		lines.append("  unreachable")
		lines.append(f"ok{id}:")
		return
	}

	if op == MOP_NOT {
		lines.append(f"  %v{id} = xor i1 %v{a}, true")
		return
	}

	if op == MOP_ADD_CHK {
		emit_checked_binop("llvm.sadd.with.overflow.i64", id, a, b, lines)
		return
	}

	if op == MOP_SUB_CHK {
		emit_checked_binop("llvm.ssub.with.overflow.i64", id, a, b, lines)
		return
	}

	if op == MOP_MUL_CHK {
		emit_checked_binop("llvm.smul.with.overflow.i64", id, a, b, lines)
		return
	}

	if op == MOP_DIV_CHK or op == MOP_MOD_CHK {
		lines.append(f"  %dz{id} = icmp eq i64 %v{b}, 0")
		lines.append(f"  br i1 %dz{id}, label %trap{id}, label %ok{id}")
		lines.append(f"trap{id}:")
		lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
		lines.append("  unreachable")
		lines.append(f"ok{id}:")

		inst := if op == MOP_DIV_CHK { "sdiv" } else { "srem" }
		lines.append(f"  %v{id} = {inst} i64 %v{a}, %v{b}")
		return
	}

	if op == MOP_AND {
		lines.append(f"  %v{id} = and i1 %v{a}, %v{b}")
		return
	}

	if op == MOP_OR {
		lines.append(f"  %v{id} = or i1 %v{a}, %v{b}")
		return
	}

	if op == MOP_CALL {
		callee := module.funcs[a.to_int()]
		ex := b.to_int()
		argc := f.extra[ex].to_int()
		var arg_strs = List[String]()
		var ai = 0

		while ai < argc {
			arg_id := f.extra[ex + 1 + ai]
			is_var := ai < callee.param_is_var.length() and callee.param_is_var[ai]
			aty := if is_var { "ptr" } else { llvm_ty(module, f.tys[arg_id.to_int()]) }
			arg_strs.append(f"{aty} %v{arg_id}")
			ai += 1
		}

		joined := arg_strs.join(", ")
		sym := if callee.is_extern { callee.name.clone() } else { f"ms_fn_{callee.name}" }

		if ty == MIR_TY_VOID {
			lines.append(f"  call void @{sym}({joined})")
		} else {
			lines.append(f"  %v{id} = call {llvm_ty(module, ty)} @{sym}({joined})")
		}

		return
	}

	pred := if op == MOP_CMP_EQ {
		"eq"
	} else if op == MOP_CMP_NE {
		"ne"
	} else if op == MOP_CMP_LT {
		"slt"
	} else if op == MOP_CMP_LE {
		"sle"
	} else if op == MOP_CMP_GT {
		"sgt"
	} else {
		"sge"
	}
	op_ty := llvm_ty(module, f.tys[a.to_int()])
	lines.append(f"  %v{id} = icmp {pred} {op_ty} %v{a}, %v{b}")
}

export fn emit_llvm_ir(module MirModule) String {
	var lines = List[String]()
	lines.append("declare void @exit(i32) noreturn")
	lines.append("declare { i64, i1 } @llvm.sadd.with.overflow.i64(i64, i64)")
	lines.append("declare { i64, i1 } @llvm.ssub.with.overflow.i64(i64, i64)")
	lines.append("declare { i64, i1 } @llvm.smul.with.overflow.i64(i64, i64)")

	if module.uses_runtime {
		lines.append("%MsString = type { ptr, i64 }")
		lines.append("declare i32 @msrt_start(ptr, ptr, i32, ptr)")
		lines.append("declare void @msrt_io_write_stdout_end(ptr, ptr)")
		lines.append("declare void @msrt_int_to_string(i64, ptr)")
		lines.append("@.ms_nl_bytes = private unnamed_addr constant [1 x i8] c\"\\0A\"")

		nl_tag := STATIC_STR_TAG + 1
		lines.append(
			f"@.ms_nl = private unnamed_addr constant %MsString \{ ptr @.ms_nl_bytes, i64 {nl_tag} \}"
		)

		for f_idx in 0..module.funcs.length() {
			f := module.funcs[f_idx]

			for s_idx in 0..f.strings.length() {
				s := f.strings[s_idx]
				n := s.view_bytes().length()
				esc := llvm_escape_bytes(s)
				lines.append(
					f"@.str.{f_idx}.{s_idx} = private unnamed_addr constant [{n} x i8] c\"{esc}\""
				)
			}
		}
	}

	for st in module.structs {
		ftys := st.field_types.map(ft => llvm_ty(module, ft))
		lines.append(f"%struct.{st.name} = type \{ {ftys.join(", ")} \}")
	}

	lines.append("")

	var has_main = false
	var main_ret UInt32 = MIR_TY_VOID

	for f_idx in 0..module.funcs.length() {
		f := module.funcs[f_idx]

		if f.is_extern {
			ptys := (0..f.param_count.to_int()).map(
				p => llvm_ty(module, f.local_types[p])
			)
			lines.append(
				f"declare {llvm_ty(module, f.ret_type)} @{f.name}({ptys.join(", ")})"
			)
			continue
		}

		if f.name == "main" {
			has_main = true
			main_ret = f.ret_type
		}

		params := (0..f.param_count.to_int()).map(
			p => if p < f.param_is_var.length() and f.param_is_var[p] {
				f"ptr %l{p}"
			} else {
				f"{llvm_ty(module, f.local_types[p])} %p{p}"
			}
		)
		lines.append(
			f"define {llvm_ty(module, f.ret_type)} @ms_fn_{f.name}({params.join(", ")}) \{"
		)
		lines.append("entry:")

		for l in 0..f.local_types.length() {
			if l < f.param_is_var.length() and f.param_is_var[l] { continue }

			lines.append(f"  %l{l} = alloca {llvm_ty(module, f.local_types[l])}")
		}

		for p in 0..f.param_count.to_int() {
			if p < f.param_is_var.length() and f.param_is_var[p] { continue }

			lines.append(
				f"  store {llvm_ty(module, f.local_types[p])} %p{p}, ptr %l{p}"
			)
		}

		lines.append("  br label %bb0")

		for b_idx in 0..f.blocks.length() {
			blk := f.blocks[b_idx]
			lines.append(f"bb{b_idx}:")
			for id in blk.insts {
				emit_inst(module, f, f_idx, id, lines)
			}

			t := blk.term.to_int()
			top := f.ops[t]

			if top == MOP_JMP {
				lines.append(f"  br label %bb{f.a[t]}")
			} else if top == MOP_BRIF {
				ex := f.b[t].to_int()
				lines.append(
					f"  br i1 %v{f.a[t]}, label %bb{f.extra[ex]}, label %bb{f.extra[ex + 1]}"
				)
			} else if top == MOP_RET {
				if f.a[t] == MIR_NONE or f.ret_type == MIR_TY_VOID {
					lines.append("  ret void")
				} else {
					lines.append(f"  ret {llvm_ty(module, f.ret_type)} %v{f.a[t]}")
				}
			}
		}

		lines.append("}")
		lines.append("")
	}

	if has_main {
		if module.uses_runtime {
			lines.append("define internal i64 @ms_entry_thunk() {")

			if main_ret == MIR_TY_VOID {
				lines.append("  call void @ms_fn_main()")
				lines.append("  ret i64 0")
			} else {
				lines.append("  %r = call i64 @ms_fn_main()")
				lines.append("  ret i64 %r")
			}

			lines.append("}")
			lines.append("")
			lines.append("define i32 @main(i32 %argc, ptr %argv) {")
			lines.append(
				"  %code = call i32 @msrt_start(ptr @ms_entry_thunk, ptr null, i32 %argc, ptr %argv)"
			)
			lines.append("  ret i32 %code")
			lines.append("}")
		} else {
			lines.append("define i32 @main(i32 %argc, ptr %argv) {")

			if main_ret == MIR_TY_VOID {
				lines.append("  call void @ms_fn_main()")
				lines.append("  ret i32 0")
			} else {
				lines.append("  %r = call i64 @ms_fn_main()")
				lines.append("  %code = trunc i64 %r to i32")
				lines.append("  ret i32 %code")
			}

			lines.append("}")
		}
	}

	return lines.join("\n")
}
