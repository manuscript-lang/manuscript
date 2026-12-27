// LLVM IR emitter using @std/text/writer.ms and libms_llvm_shim.a.
import (
	TextWriter from "@std/text/writer.ms",

	MirBinOp, MirCmpOp, MirFunc, MirInst, MirModule, MirTerm, MirTy,
	MirUnaryOp from "./mir.ms",
)

fn llvm_ty(ty &MirTy) String {
	return match ty {
		MVoid => "void"
		MBool => "i1"
		MFloat => "double"
		MStr | MPtr | MList | MStruct(_) => "ptr"
		_ => "i64"
	}
}

fn llvm_escape(s &String) String {
	raw := s.view_bytes()
	var out = ""

	for i in 0..raw.length() {
		b := raw[i]

		if b >= b' ' and b < 127 and b != b'"' and b != b'\\' {
			out += s.slice(i, i + 1)
		} else {
			hi := hex_nibble((b >> 4) & 15)
			lo := hex_nibble(b & 15)
			out += f"\\{hi}{lo}"
		}
	}

	return out
}

fn hex_nibble(v UInt8) String {
	digits := "0123456789ABCDEF"
	return digits.slice(v.to_uint64(), v.to_uint64() + 1)
}

export fn emit_llvm_ir(m &MirModule, triple &String) String {
	var w = TextWriter(step: "  ")
	if not triple.is_empty() {
		w.line(f"target triple = \"{triple}\"")
	}
	w.line()

	// Runtime declarations matching libms_rt.a / libms_base.a
	w.line("declare ptr @msrt_alloc(i64)")
	w.line("declare ptr @msrt_realloc(ptr, i64)")
	w.line("declare void @msrt_free(ptr)")
	w.line("declare void @msrt_io_write_stdout_end(ptr, ptr)")
	w.line("declare void @msrt_int_to_string(i64, ptr)")
	w.line("declare void @msrt_uint_to_string(i64, ptr)")
	w.line("declare void @msrt_bool_to_string(i8, ptr)")
	w.line("declare void @msrt_float_to_string(double, ptr)")
	w.line("declare void @msrt_string_concat(ptr, ptr, ptr)")
	w.line("declare i8 @msrt_string_eq(ptr, ptr)")
	w.line("declare void @msrt_string_free(ptr)")
	w.line("declare void @ms_host_args(i64, ptr)")
	w.line("declare i32 @msrt_start(ptr, ptr, i32, ptr)")
	w.line("declare void @msrt_fault_posted() noreturn")

	// User extern declarations
	for ext in m.externs {
		ps := ext.param_tys.map(t => llvm_ty(t)).join(", ")
		w.line(f"declare {llvm_ty(ext.ret)} @\"{ext.name}\"({ps})")
	}

	w.line()

	// Static newline string for print()
	static_tag UInt64 := 2
	inline_tag UInt64 := 1
	nl_tagged := (static_tag << 62) | 1
	w.line("@.nl_bytes = private unnamed_addr constant [1 x i8] c\"\\0A\"")
	w.line(
		f"@.nl_str = private constant \{ ptr, i64 \} \{ ptr @.nl_bytes, i64 {nl_tagged} \}"
	)

	// Static string literals
	for i in 0..m.strings.length() {
		s := m.strings[i]
		n := s.length()
		tagged := (static_tag << 62) | n

		if n == 0 {
			empty_tag := inline_tag << 62
			w.line(
				f"@.str.{i} = private constant \{ ptr, i64 \} \{ ptr null, i64 {empty_tag} \}"
			)
		} else {
			esc := llvm_escape(s)
			w.line(f"@.strb.{i} = private unnamed_addr constant [{n} x i8] c\"{esc}\"")
			w.line(
				f"@.str.{i} = private constant \{ ptr, i64 \} \{ ptr @.strb.{i}, i64 {tagged} \}"
			)
		}
	}

	w.line()

	// Build function return-type lookup for calls
	var fn_rets = Map[String, MirTy]()
	fn_rets.reserve(m.funcs.length() + m.externs.length())
	for f in m.funcs { fn_rets.add(f.name.clone(), f.ret.clone()) }
	for e in m.externs { fn_rets.add(e.name.clone(), e.ret.clone()) }

	var has_entry = false

	for f in m.funcs {
		if f.is_entry { has_entry = true }
		emit_llvm_func(w, f, fn_rets, m)
	}

	if has_entry {
		w.line("define i32 @main(i32 %argc, ptr %argv) {")
		w.line("entry:")
		w.line(
			"  %r = call i32 @msrt_start(ptr @ms_entry, ptr null, i32 %argc, ptr %argv)"
		)
		w.line("  ret i32 %r")
		w.line("}")
		w.line()
	}

	return w.finish()
}

fn emit_llvm_func(
	var w &TextWriter, f &MirFunc, fn_rets &Map[String, MirTy], m &MirModule
) Void {
	link := if f.is_exported or f.is_entry { "" } else { "internal " }
	var ps = List[String](reserve: f.params.length())
	for i in 0..f.params.length() {
		ps.append(f"{llvm_ty(f.params[i].ty)} %v{i}")
	}
	w.line(f"define {link}{llvm_ty(f.ret)} @\"{f.name}\"({ps.join(", ")}) nounwind \{")

	var vtypes = Map[UInt32, MirTy]()
	vtypes.reserve(f.params.length())
	for i in 0..f.params.length() {
		vtypes.add(i.to_uint32() or 0, f.params[i].ty.clone())
	}
	for bb in f.blocks {
		for inst in bb.insts {
			vtypes.add(inst.res, inst.ty.clone())
		}
	}

	var tmp_id UInt = 0

	for bb in f.blocks {
		w.line(f"bb{bb.id}:")

		w.indent(
			(var bw) => {
				for inst in bb.insts {
					emit_llvm_inst(bw, inst, vtypes, fn_rets, m, tmp_id)
					tmp_id += 8

				} emit_llvm_term(bw, bb.term, f.ret, vtypes)
			}
		)
	}

	w.line("}")
	w.line()
}

fn emit_llvm_inst(
	var w &TextWriter, inst &MirInst, vtypes &Map[UInt32, MirTy],
	fn_rets &Map[String, MirTy], m &MirModule, t0 UInt
) Void {
	r := f"%v{inst.res}"
	rt := llvm_ty(inst.ty)

	match inst.op {
		ConstInt(v) => w.line(f"{r} = add i64 0, {v}")
		ConstBool(v) => {
			b := if v { "1" } else { "0" }
			w.line(f"{r} = add i1 0, {b}")
		}
		ConstFloat(v) => w.line(f"{r} = fadd double 0.0, {v}")
		ConstStr(sid) => w.line(
			f"{r} = getelementptr inbounds i8, ptr @.str.{sid}, i64 0"
		)
		ConstVoid => void
		Copy(src) => {
			if rt == "ptr" {
				w.line(f"{r} = getelementptr inbounds i8, ptr %v{src}, i64 0")
			} else if rt == "double" {
				w.line(f"{r} = fadd double %v{src}, 0.0")
			} else if rt != "void" {
				w.line(f"{r} = add {rt} %v{src}, 0")
			}
		}
		Bin(op, l, rhs) => w.line(f"{r} = {llvm_bin_op(op, rt)} {rt} %v{l}, %v{rhs}")
		Cmp(op, l, rhs) => {
			lty := llvm_ty(vtypes.get(l) or MirTy.MInt)
			w.line(f"{r} = icmp {llvm_cmp_op(op)} {lty} %v{l}, %v{rhs}")
		}
		Unary(op, x) => emit_llvm_unary(w, op, rt, r, x)
		Slot(sty) => w.line(f"{r} = alloca {llvm_ty(sty)}")
		Load(slot) => w.line(f"{r} = load {rt}, ptr %v{slot}")
		Store(slot, val) => {
			vty := llvm_ty(vtypes.get(val) or MirTy.MInt)
			if vty != "void" { w.line(f"store {vty} %v{val}, ptr %v{slot}") }
		}
		StructNew(_, fields) => {
			sz UInt64 := if fields.is_empty() { 8 } else { fields.length() * 8 }
			w.line(f"{r} = alloca [{sz} x i8], align 8")

			for i in 0..fields.length() {
				off := i * 8
				ft := llvm_ty(vtypes.get(fields[i]) or MirTy.MInt)
				w.line(f"%t{t0}_p{i} = getelementptr inbounds i8, ptr {r}, i64 {off}")
				if ft != "void" { w.line(f"store {ft} %v{fields[i]}, ptr %t{t0}_p{i}") }
			}
		}
		StructGet(obj, fi) => {
			off := fi.to_uint64() * 8
			w.line(f"%t{t0}_gp = getelementptr inbounds i8, ptr %v{obj}, i64 {off}")
			w.line(f"{r} = load {rt}, ptr %t{t0}_gp")
		}
		StructSet(obj, fi, val) => {
			off := fi.to_uint64() * 8
			vt := llvm_ty(vtypes.get(val) or MirTy.MInt)
			w.line(f"%t{t0}_sp = getelementptr inbounds i8, ptr %v{obj}, i64 {off}")
			if vt != "void" { w.line(f"store {vt} %v{val}, ptr %t{t0}_sp") }
		}
		ListNew(_, items) => {
			w.line(f"{r} = alloca [24 x i8], align 8")

			n := items.length()

			if n == 0 {
				w.line(f"store ptr null, ptr {r}")
			} else {
				bytes := n * 8
				w.line(f"%t{t0}_buf = call ptr @msrt_alloc(i64 {bytes})")

				for i in 0..n {
					off := i * 8
					w.line(
						f"%t{t0}_el{i} = getelementptr inbounds i8, ptr %t{t0}_buf, i64 {off}"
					)
					w.line(f"store i64 %v{items[i]}, ptr %t{t0}_el{i}")
				}

				w.line(f"store ptr %t{t0}_buf, ptr {r}")
			}

			w.line(f"%t{t0}_lp = getelementptr inbounds i8, ptr {r}, i64 8")
			w.line(f"store i64 {n}, ptr %t{t0}_lp")
			w.line(f"%t{t0}_cp = getelementptr inbounds i8, ptr {r}, i64 16")
			w.line(f"store i64 {n}, ptr %t{t0}_cp")
		}
		ListLen(lv) => {
			w.line(f"%t{t0}_lp = getelementptr inbounds i8, ptr %v{lv}, i64 8")
			w.line(f"{r} = load i64, ptr %t{t0}_lp")
		}
		ListGet(lv, iv) => {
			w.line(f"%t{t0}_dp = load ptr, ptr %v{lv}")
			w.line(f"%t{t0}_ep = getelementptr inbounds i64, ptr %t{t0}_dp, i64 %v{iv}")
			w.line(f"{r} = load i64, ptr %t{t0}_ep")
		}
		ListAppend(lv, item) => {
			w.line(f"%t{t0}_dp = load ptr, ptr %v{lv}")
			w.line(f"%t{t0}_lp = getelementptr inbounds i8, ptr %v{lv}, i64 8")
			w.line(f"%t{t0}_ln = load i64, ptr %t{t0}_lp")
			w.line(f"%t{t0}_nl = add i64 %t{t0}_ln, 1")
			w.line(f"%t{t0}_nb = mul i64 %t{t0}_nl, 8")
			w.line(f"%t{t0}_nd = call ptr @msrt_realloc(ptr %t{t0}_dp, i64 %t{t0}_nb)")
			w.line(
				f"%t{t0}_ep = getelementptr inbounds i64, ptr %t{t0}_nd, i64 %t{t0}_ln"
			)
			w.line(f"store i64 %v{item}, ptr %t{t0}_ep")
			w.line(f"store ptr %t{t0}_nd, ptr %v{lv}")
			w.line(f"store i64 %t{t0}_nl, ptr %t{t0}_lp")
			w.line(f"%t{t0}_cp = getelementptr inbounds i8, ptr %v{lv}, i64 16")
			w.line(f"store i64 %t{t0}_nl, ptr %t{t0}_cp")
		}
		StrConcat(l, rhs) => {
			w.line(f"{r} = alloca [16 x i8], align 8")
			w.line(f"call void @msrt_string_concat(ptr %v{l}, ptr %v{rhs}, ptr {r})")
		}
		StrEq(l, rhs) => {
			w.line(f"%t{t0}_eq = call i8 @msrt_string_eq(ptr %v{l}, ptr %v{rhs})")
			w.line(f"{r} = icmp ne i8 %t{t0}_eq, 0")
		}
		StrLen(sv) => {
			w.line(f"%t{t0}_tp = getelementptr inbounds i8, ptr %v{sv}, i64 8")
			w.line(f"%t{t0}_tag = load i64, ptr %t{t0}_tp")
			w.line(f"%t{t0}_top = lshr i64 %t{t0}_tag, 62")
			w.line(f"%t{t0}_is_inl = icmp eq i64 %t{t0}_top, 1")
			w.line(f"%t{t0}_inl_sh = lshr i64 %t{t0}_tag, 56")
			w.line(f"%t{t0}_inl_len = and i64 %t{t0}_inl_sh, 15")
			w.line(f"%t{t0}_big_len = and i64 %t{t0}_tag, 2147483647")
			w.line(
				f"{r} = select i1 %t{t0}_is_inl, i64 %t{t0}_inl_len, i64 %t{t0}_big_len"
			)
		}
		ToStr(val, src_ty) => emit_llvm_to_str(w, r, t0, val, src_ty)
		Print(sv) => {
			w.line(f"call void @msrt_io_write_stdout_end(ptr %v{sv}, ptr @.nl_str)")
		}
		HostArgs(first) => {
			w.line(f"{r} = alloca [24 x i8], align 8")
			w.line(f"call void @ms_host_args(i64 {first}, ptr {r})")
		}
		Call(nm, args) | ExternCall(nm, args) => {
			var as = List[String](reserve: args.length())

			for a in args {
				at := llvm_ty(vtypes.get(a) or MirTy.MInt)
				as.append(f"{at} %v{a}")
			}

			call_ret := llvm_ty(fn_rets.get(nm) or inst.ty)

			if call_ret == "void" {
				w.line(f"call void @\"{nm}\"({as.join(", ")})")
			} else {
				w.line(f"{r} = call {call_ret} @\"{nm}\"({as.join(", ")})")
			}
		}
		_ => void
	}
}

fn emit_llvm_term(
	var w &TextWriter, term &MirTerm, ret_ty &MirTy, vtypes &Map[UInt32, MirTy]
) Void {
	match term {
		Br(t) => w.line(f"br label %bb{t}")
		CondBr(c, tb, eb) => w.line(f"br i1 %v{c}, label %bb{tb}, label %bb{eb}")
		Switch(v, cases, def) => {
			w.line(f"switch i64 %v{v}, label %bb{def} [")
			for c in cases { w.line(f"  i64 {c.value}, label %bb{c.target}") }
			w.line("]")
		}
		Ret(v) => {
			rt := llvm_ty(ret_ty)

			if rt == "void" or v == null {
				w.line("ret void")
			} else {
				w.line(f"ret {rt} %v{v}")
			}
		}
		Fault(_) => {
			w.line("call void @msrt_fault_posted()")
			w.line("unreachable")
		}
		Unreachable => w.line("unreachable")
	}
}

fn llvm_bin_op(op MirBinOp, rt &String) String {
	return match op {
		Add => if rt == "double" { "fadd" } else { "add" }
		Sub => if rt == "double" { "fsub" } else { "sub" }
		Mul => if rt == "double" { "fmul" } else { "mul" }
		Div => if rt == "double" { "fdiv" } else { "sdiv" }
		Rem => "srem"
		BitAnd => "and"
		BitOr => "or"
		BitXor => "xor"
		Shl => "shl"
		Shr => "ashr"
		Ushr => "lshr"
	}
}

fn llvm_cmp_op(op MirCmpOp) String {
	return match op {
		Eq => "eq"
		Ne => "ne"
		Lt => "slt"
		Le => "sle"
		Gt => "sgt"
		Ge => "sge"
		ULt => "ult"
		ULe => "ule"
		UGt => "ugt"
		UGe => "uge"
	}
}

fn emit_llvm_unary(var w &TextWriter, op MirUnaryOp, rt, r &String, x UInt32) Void {
	match op {
		Neg => if rt == "double" {
			w.line(f"{r} = fneg double %v{x}")
		} else {
			w.line(f"{r} = sub i64 0, %v{x}")
		}
		Not => w.line(f"{r} = xor i1 %v{x}, 1")
		BitNot => w.line(f"{r} = xor i64 %v{x}, -1")
	}
}

fn emit_llvm_to_str(
	var w &TextWriter, r &String, t0 UInt64, val UInt32, src_ty &MirTy
) Void {
	w.line(f"{r} = alloca [16 x i8], align 8")

	match src_ty {
		MUInt => w.line(f"call void @msrt_uint_to_string(i64 %v{val}, ptr {r})")
		MBool => {
			w.line(f"%t{t0}_bz = zext i1 %v{val} to i8")
			w.line(f"call void @msrt_bool_to_string(i8 %t{t0}_bz, ptr {r})")
		}
		MFloat => w.line(f"call void @msrt_float_to_string(double %v{val}, ptr {r})")
		_ => w.line(f"call void @msrt_int_to_string(i64 %v{val}, ptr {r})")
	}
}
