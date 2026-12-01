// Packed SoA MIR -> LLVM IR text emitter (Release backend). Emits explicit checked
// overflow/division traps matching Manuscript fault exit status (134).
import (
	MS_EXIT_ABORT from "@abi/abi.ms",
	MIR_NONE,
	MIR_TY_BOOL,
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
	MOP_ICONST,
	MOP_JMP,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MOD_CHK,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_OR,
	MOP_RET,
	MOP_SUB_CHK,
	MirFunc,
	MirModule from "@mir/mir.ms",
)

fn llvm_ty(ty UInt32) String {
	if ty == MIR_TY_VOID { return "void" }
	if ty == MIR_TY_BOOL { return "i1" }

	return "i64"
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

fn emit_inst(module MirModule, f MirFunc, id UInt32, var lines List[String]) Void {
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

	if op == MOP_LOCAL_LOAD {
		lty := llvm_ty(f.local_types[a.to_int()])
		lines.append(f"  %v{id} = load {lty}, ptr %l{a}")
		return
	}

	if op == MOP_LOCAL_STORE {
		lty := llvm_ty(f.local_types[a.to_int()])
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

		inst_op := if op == MOP_DIV_CHK { "sdiv" } else { "srem" }
		lines.append(f"  %v{id} = {inst_op} i64 %v{a}, %v{b}")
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
		var arg_parts = List[String]()

		for k in 0..argc {
			arg_id := f.extra[ex + 1 + k]
			aty := llvm_ty(f.tys[arg_id.to_int()])
			arg_parts.append(f"{aty} %v{arg_id}")
		}

		rty := llvm_ty(ty)

		if ty == MIR_TY_VOID {
			lines.append(f"  call void @ms_fn_{callee.name}({arg_parts.join(", ")})")
		} else {
			lines.append(
				f"  %v{id} = call {rty} @ms_fn_{callee.name}({arg_parts.join(", ")})"
			)
		}

		return
	}

	// Comparisons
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
	op_ty := llvm_ty(f.tys[a.to_int()])
	lines.append(f"  %v{id} = icmp {pred} {op_ty} %v{a}, %v{b}")
}

export fn emit_llvm_ir(module MirModule) String {
	var lines = List[String]()
	lines.append("declare void @exit(i32) noreturn")
	lines.append("declare { i64, i1 } @llvm.sadd.with.overflow.i64(i64, i64)")
	lines.append("declare { i64, i1 } @llvm.ssub.with.overflow.i64(i64, i64)")
	lines.append("declare { i64, i1 } @llvm.smul.with.overflow.i64(i64, i64)")
	lines.append("")

	var has_main = false
	var main_ret UInt32 = MIR_TY_VOID

	for f in module.funcs {
		if f.name == "main" {
			has_main = true
			main_ret = f.ret_type
		}

		params := (0..f.param_count.to_int()).map(
			p => f"{llvm_ty(f.local_types[p])} %p{p}"
		)
		lines.append(
			f"define {llvm_ty(f.ret_type)} @ms_fn_{f.name}({params.join(", ")}) \{"
		)
		lines.append("entry:")
		for l in 0..f.local_types.length() {
			lines.append(f"  %l{l} = alloca {llvm_ty(f.local_types[l])}")
		}
		for p in 0..f.param_count.to_int() {
			lines.append(f"  store {llvm_ty(f.local_types[p])} %p{p}, ptr %l{p}")
		}
		lines.append("  br label %bb0")

		for b_idx in 0..f.blocks.length() {
			blk := f.blocks[b_idx]
			lines.append(f"bb{b_idx}:")
			for id in blk.insts {
				emit_inst(module, f, id, lines)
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
					lines.append(f"  ret {llvm_ty(f.ret_type)} %v{f.a[t]}")
				}
			}
		}

		lines.append("}")
		lines.append("")
	}

	if has_main {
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

	return lines.join("\n")
}
