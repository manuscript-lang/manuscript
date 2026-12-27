// ms: allow_effect ffi

// Cranelift native object emitter via libms_cranelift_shim.a (fast Debug builds).
import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	CL_BAND, CL_BNOT, CL_BOR, CL_BXOR, CL_EQ, CL_EXPORT, CL_EXT_NONE, CL_F64, CL_FADD,
	CL_FDIV, CL_FMUL, CL_FNEG, CL_FSUB, CL_I32, CL_I64, CL_I8, CL_IADD, CL_IMPORT,
	CL_IMUL, CL_INEG, CL_ISHL, CL_ISUB, CL_LOCAL, CL_NE, CL_NOTRAP, CL_SDIV, CL_SGE,
	CL_SGT, CL_SLE, CL_SLT, CL_SREM, CL_SSHR, CL_UGE, CL_UGT, CL_ULE, CL_ULT, CL_USHR,
	ms_cl_binary, ms_cl_block_new, ms_cl_block_param, ms_cl_brif, ms_cl_call,
	ms_cl_data_addr, ms_cl_declare_data, ms_cl_declare_func, ms_cl_define_data,
	ms_cl_enter, ms_cl_entry, ms_cl_error, ms_cl_f64const, ms_cl_finish, ms_cl_fn_begin,
	ms_cl_fn_end, ms_cl_fn_error, ms_cl_fn_free, ms_cl_fn_new, ms_cl_free,
	ms_cl_func_addr, ms_cl_icmp, ms_cl_iconst, ms_cl_jump, ms_cl_last_error, ms_cl_load,
	ms_cl_load_mem, ms_cl_new, ms_cl_ret, ms_cl_seal_all, ms_cl_select, ms_cl_sig_new,
	ms_cl_sig_param, ms_cl_sig_ret, ms_cl_stack_addr, ms_cl_stack_slot, ms_cl_store,
	ms_cl_switch, ms_cl_trap, ms_cl_unary, ms_cl_wait from "./cl_ffi.ms",
	MirBinOp, MirCmpOp, MirInst, MirModule, MirTerm, MirTy, MirUnaryOp from "./mir.ms",
)

fn cl_ty(ty &MirTy) UInt32 {
	return match ty {
		MBool => CL_I8
		MFloat => CL_F64
		_ => CL_I64
	}
}

fn declare_rt(c UInt64, name &String, params &List[UInt32], ret UInt32?) UInt32 {
	sig := ms_cl_sig_new(c)
	for p in params { ms_cl_sig_param(c, sig, p, CL_EXT_NONE) }
	if ret != null { ms_cl_sig_ret(c, sig, ret, CL_EXT_NONE) }
	return ms_cl_declare_func(c, name, sig, CL_IMPORT)
}

export fn emit_cranelift_object(library, triple &String, m &MirModule) Bytes! {
	if ms_cl_load(library) != 0 {
		return error(Error(f"cranelift load failed: {ms_cl_last_error()}"))
	}

	c := ms_cl_new(triple, ["opt_level"], ["none"])
	if c == 0 {
		return error(Error(f"cranelift init failed: {ms_cl_last_error()}"))
	}

	// Declare runtime helpers
	rt_alloc := declare_rt(c, "msrt_alloc", [CL_I64], CL_I64)
	rt_realloc := declare_rt(c, "msrt_realloc", [CL_I64, CL_I64], CL_I64)
	rt_print := declare_rt(c, "msrt_io_write_stdout_end", [CL_I64, CL_I64], null)
	rt_i2s := declare_rt(c, "msrt_int_to_string", [CL_I64, CL_I64], null)
	rt_u2s := declare_rt(c, "msrt_uint_to_string", [CL_I64, CL_I64], null)
	rt_b2s := declare_rt(c, "msrt_bool_to_string", [CL_I8, CL_I64], null)
	rt_f2s := declare_rt(c, "msrt_float_to_string", [CL_F64, CL_I64], null)
	rt_concat := declare_rt(c, "msrt_string_concat", [CL_I64, CL_I64, CL_I64], null)
	rt_streq := declare_rt(c, "msrt_string_eq", [CL_I64, CL_I64], CL_I8)
	rt_args := declare_rt(c, "ms_host_args", [CL_I64, CL_I64], null)
	rt_fault := declare_rt(c, "msrt_fault_posted", [], null)
	static_tag UInt64 := 2
	inline_tag UInt64 := 1

	// Static newline string data
	nl_bytes := ms_cl_declare_data(c, ".ms1.nl.bytes", CL_LOCAL, false, false)
	ms_cl_define_data(c, nl_bytes, "\n".view_bytes(), 1, 1, [], [], [], [])

	nl_str := ms_cl_declare_data(c, ".ms1.nl.str", CL_LOCAL, false, false)
	var nlb = BytesBuilder()
	nlb.append_uint64_le(0)
	nlb.append_uint64_le((static_tag << 62) | 1)
	ms_cl_define_data(c, nl_str, nlb.build(), 16, 8, [0], [1], [nl_bytes], [0])

	// Static string literals
	var str_data = List[UInt32](reserve: m.strings.length())

	for i in 0..m.strings.length() {
		s := m.strings[i]
		n := s.length()
		d_str := ms_cl_declare_data(c, f".ms1.str.{i}", CL_LOCAL, false, false)
		var sb = BytesBuilder()

		if n == 0 {
			sb.append_uint64_le(0)
			sb.append_uint64_le(inline_tag << 62)
			ms_cl_define_data(c, d_str, sb.build(), 16, 8, [], [], [], [])
		} else {
			d_bytes := ms_cl_declare_data(c, f".ms1.strb.{i}", CL_LOCAL, false, false)
			ms_cl_define_data(
				c, d_bytes, s.view_bytes(), n.to_uint32() or 0, 1, [], [], [], []
			)
			sb.append_uint64_le(0)
			sb.append_uint64_le((static_tag << 62) | n)
			ms_cl_define_data(c, d_str, sb.build(), 16, 8, [0], [1], [d_bytes], [0])
		}

		str_data.append(d_str)
	}

	// Declare all user & extern functions
	var fn_ids = Map[String, UInt32]()
	var fn_has_ret = Map[String, Bool]()
	fn_ids.reserve(m.externs.length() + m.funcs.length())
	fn_has_ret.reserve(m.externs.length() + m.funcs.length())

	for ext in m.externs {
		pts := ext.param_tys.map(pt => cl_ty(pt))
		var r UInt32? = null
		if ext.ret != MirTy.MVoid { r = cl_ty(ext.ret) }
		fn_ids.add(ext.name.clone(), declare_rt(c, ext.name, pts, r))
		fn_has_ret.add(ext.name.clone(), ext.ret != MirTy.MVoid)
	}

	for f in m.funcs {
		sig := ms_cl_sig_new(c)
		for p in f.params { ms_cl_sig_param(c, sig, cl_ty(p.ty), CL_EXT_NONE) }
		if f.ret != MirTy.MVoid { ms_cl_sig_ret(c, sig, cl_ty(f.ret), CL_EXT_NONE) }

		lk := if f.is_exported or f.is_entry { CL_EXPORT } else { CL_LOCAL }
		fn_ids.add(f.name.clone(), ms_cl_declare_func(c, f.name, sig, lk))
		fn_has_ret.add(f.name.clone(), f.ret != MirTy.MVoid)
	}

	// Emit every function
	fb := ms_cl_fn_new(c)

	for f in m.funcs {
		fid := fn_ids.get(f.name) or 0
		ms_cl_fn_begin(fb, fid)

		var bbs = List[UInt32](reserve: f.blocks.length())
		entry := ms_cl_entry(fb)
		bbs.append(entry)
		for _i in 1..f.blocks.length() { bbs.append(ms_cl_block_new(fb)) }

		var vals = Map[UInt32, UInt32]()
		vals.reserve(f.params.length())
		for i in 0..f.params.length() {
			vals.add(
				i.to_uint32() or 0, ms_cl_block_param(fb, entry, i.to_uint32() or 0)
			)
		}

		for bi in 0..f.blocks.length() {
			ms_cl_enter(fb, bbs[bi])

			bb := f.blocks[bi]

			for inst in bb.insts {
				cv := emit_cl_inst(
					fb, inst, vals, str_data, fn_ids, fn_has_ret, nl_str, rt_alloc,
					rt_realloc, rt_print, rt_i2s, rt_u2s, rt_b2s, rt_f2s, rt_concat,
					rt_streq, rt_args
				)
				vals.add(inst.res, cv)
			}

			emit_cl_term(fb, bb.term, bbs, vals, f.ret, rt_fault)
		}

		ms_cl_seal_all(fb)

		if ms_cl_fn_end(fb) != 0 {
			err := ms_cl_fn_error(fb)
			ms_cl_fn_free(fb)
			ms_cl_free(c)
			return error(Error(f"cranelift emit failed in {f.name}: {err}"))
		}
	}

	entry_fid := fn_ids.get("ms_entry")

	if entry_fid != null {
		rt_start := declare_rt(
			c, "msrt_start", [CL_I64, CL_I64, CL_I32, CL_I64], CL_I32
		)
		msig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, msig, CL_I32, CL_EXT_NONE)
		ms_cl_sig_param(c, msig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, msig, CL_I32, CL_EXT_NONE)

		main_fid := ms_cl_declare_func(c, "main", msig, CL_EXPORT)
		ms_cl_fn_begin(fb, main_fid)

		mbb := ms_cl_entry(fb)
		ms_cl_enter(fb, mbb)

		faddr := ms_cl_func_addr(fb, entry_fid)
		z := ms_cl_iconst(fb, CL_I64, 0)
		argc := ms_cl_block_param(fb, mbb, 0)
		argv := ms_cl_block_param(fb, mbb, 1)
		rc := ms_cl_call(fb, rt_start, [faddr, z, argc, argv], 1)
		ms_cl_ret(fb, rc)
		ms_cl_seal_all(fb)

		if ms_cl_fn_end(fb) != 0 {
			err := ms_cl_fn_error(fb)
			ms_cl_fn_free(fb)
			ms_cl_free(c)
			return error(Error(f"cranelift emit failed in main: {err}"))
		}
	}

	ms_cl_fn_free(fb)

	if ms_cl_wait(c) != 0 {
		err := ms_cl_error(c)
		ms_cl_free(c)
		return error(Error(f"cranelift compile failed: {err}"))
	}

	obj := ms_cl_finish(c)
	ms_cl_free(c)
	if obj.is_empty() { return error(Error("cranelift produced empty object")) }

	return ok(obj)
}

fn emit_cl_inst(
	fb UInt64, inst &MirInst, vals &Map[UInt32, UInt32], str_data &List[UInt32],
	fn_ids &Map[String, UInt32], fn_has_ret &Map[String, Bool], nl_str, rt_alloc,
	rt_realloc, rt_print, rt_i2s, rt_u2s, rt_b2s, rt_f2s, rt_concat, rt_streq,
	rt_args UInt32
) UInt32 {
	return match inst.op {
		ConstInt(v) => ms_cl_iconst(fb, CL_I64, v)
		ConstBool(v) => ms_cl_iconst(fb, CL_I8, if v { 1 } else { 0 })
		ConstFloat(v) => ms_cl_f64const(fb, v)
		ConstStr(sid) => ms_cl_data_addr(fb, str_data[sid.to_uint64()])
		ConstVoid => 0
		Copy(src) => vals.get(src) or 0
		Bin(op, l, r) => ms_cl_binary(
			fb, cl_bin_op(op, inst.ty == MirTy.MFloat), vals.get(l) or 0,
			vals.get(r) or 0
		)
		Cmp(op, l, r) => ms_cl_icmp(
			fb, cl_cmp_op(op), vals.get(l) or 0, vals.get(r) or 0
		)
		Unary(op, x) => emit_cl_unary(fb, op, inst.ty == MirTy.MFloat, vals.get(x) or 0)
		Slot(_) => {
			sl := ms_cl_stack_slot(fb, 8, 3)
			ms_cl_stack_addr(fb, sl, 0)
		}
		Load(slot) => ms_cl_load_mem(
			fb, cl_ty(inst.ty), CL_NOTRAP, vals.get(slot) or 0, 0
		)
		Store(slot, val) => {
			ms_cl_store(fb, CL_NOTRAP, vals.get(val) or 0, vals.get(slot) or 0, 0)
			0
		}
		StructNew(_, fields) => {
			sz UInt32 := if fields.is_empty() { 8 } else { (fields.length() * 8).to_uint32() or 8 }
			sl := ms_cl_stack_slot(fb, sz, 3)
			addr := ms_cl_stack_addr(fb, sl, 0)

			for i in 0..fields.length() {
				off := (i * 8).to_int_wrapping().to_int32_wrapping()
				ms_cl_store(fb, CL_NOTRAP, vals.get(fields[i]) or 0, addr, off)
			}
			addr
		}
		StructGet(obj, fi) => ms_cl_load_mem(
			fb, cl_ty(inst.ty), CL_NOTRAP, vals.get(obj) or 0,
			(fi.to_uint64() * 8).to_int_wrapping().to_int32_wrapping()
		)
		StructSet(obj, fi, val) => {
			off := (fi.to_uint64() * 8).to_int_wrapping().to_int32_wrapping()
			ms_cl_store(fb, CL_NOTRAP, vals.get(val) or 0, vals.get(obj) or 0, off)
			0
		}
		ListNew(_, items) => {
			sl := ms_cl_stack_slot(fb, 24, 3)
			addr := ms_cl_stack_addr(fb, sl, 0)
			n := items.length().to_int() or 0

			if n == 0 {
				ms_cl_store(fb, CL_NOTRAP, ms_cl_iconst(fb, CL_I64, 0), addr, 0)
			} else {
				buf_rets := ms_cl_call(
					fb, rt_alloc, [ms_cl_iconst(fb, CL_I64, n * 8)], 1
				)
				buf := buf_rets[0]

				for i in 0..items.length() {
					off := (i * 8).to_int_wrapping().to_int32_wrapping()
					ms_cl_store(fb, CL_NOTRAP, vals.get(items[i]) or 0, buf, off)
				}

				ms_cl_store(fb, CL_NOTRAP, buf, addr, 0)
			}

			ms_cl_store(fb, CL_NOTRAP, ms_cl_iconst(fb, CL_I64, n), addr, 8)
			ms_cl_store(fb, CL_NOTRAP, ms_cl_iconst(fb, CL_I64, n), addr, 16)
			addr
		}
		ListLen(lv) => ms_cl_load_mem(fb, CL_I64, CL_NOTRAP, vals.get(lv) or 0, 8)
		ListGet(lv, iv) => {
			dp := ms_cl_load_mem(fb, CL_I64, CL_NOTRAP, vals.get(lv) or 0, 0)
			off := ms_cl_binary(
				fb, CL_IMUL, vals.get(iv) or 0, ms_cl_iconst(fb, CL_I64, 8)
			)
			ep := ms_cl_binary(fb, CL_IADD, dp, off)
			ms_cl_load_mem(fb, CL_I64, CL_NOTRAP, ep, 0)
		}
		ListAppend(lv, item) => {
			lptr := vals.get(lv) or 0
			dp := ms_cl_load_mem(fb, CL_I64, CL_NOTRAP, lptr, 0)
			ln := ms_cl_load_mem(fb, CL_I64, CL_NOTRAP, lptr, 8)
			nl := ms_cl_binary(fb, CL_IADD, ln, ms_cl_iconst(fb, CL_I64, 1))
			nb := ms_cl_binary(fb, CL_IMUL, nl, ms_cl_iconst(fb, CL_I64, 8))
			nd := ms_cl_call(fb, rt_realloc, [dp, nb], 1)[0]
			off := ms_cl_binary(fb, CL_IMUL, ln, ms_cl_iconst(fb, CL_I64, 8))
			ep := ms_cl_binary(fb, CL_IADD, nd, off)
			ms_cl_store(fb, CL_NOTRAP, vals.get(item) or 0, ep, 0)
			ms_cl_store(fb, CL_NOTRAP, nd, lptr, 0)
			ms_cl_store(fb, CL_NOTRAP, nl, lptr, 8)
			ms_cl_store(fb, CL_NOTRAP, nl, lptr, 16)
			0
		}
		StrConcat(l, r) => {
			sl := ms_cl_stack_slot(fb, 16, 3)
			out := ms_cl_stack_addr(fb, sl, 0)
			void ms_cl_call(fb, rt_concat, [vals.get(l) or 0, vals.get(r) or 0, out], 0)
			out
		}
		StrEq(l, r) => {
			rets := ms_cl_call(fb, rt_streq, [vals.get(l) or 0, vals.get(r) or 0], 1)
			ms_cl_icmp(fb, CL_NE, rets[0], ms_cl_iconst(fb, CL_I8, 0))
		}
		StrLen(sv) => {
			tag := ms_cl_load_mem(fb, CL_I64, CL_NOTRAP, vals.get(sv) or 0, 8)
			top := ms_cl_binary(fb, CL_USHR, tag, ms_cl_iconst(fb, CL_I64, 62))
			is_inl := ms_cl_icmp(fb, CL_EQ, top, ms_cl_iconst(fb, CL_I64, 1))
			inl_sh := ms_cl_binary(fb, CL_USHR, tag, ms_cl_iconst(fb, CL_I64, 56))
			inl_len := ms_cl_binary(fb, CL_BAND, inl_sh, ms_cl_iconst(fb, CL_I64, 15))
			big_len := ms_cl_binary(
				fb, CL_BAND, tag, ms_cl_iconst(fb, CL_I64, 2147483647)
			)
			ms_cl_select(fb, is_inl, inl_len, big_len)
		}
		ToStr(val, src_ty) => emit_cl_to_str(
			fb, vals.get(val) or 0, src_ty, rt_i2s, rt_u2s, rt_b2s, rt_f2s
		)
		Print(sv) => {
			nl := ms_cl_data_addr(fb, nl_str)
			void ms_cl_call(fb, rt_print, [vals.get(sv) or 0, nl], 0)
			0
		}
		HostArgs(first) => {
			sl := ms_cl_stack_slot(fb, 24, 3)
			out := ms_cl_stack_addr(fb, sl, 0)
			void ms_cl_call(fb, rt_args, [ms_cl_iconst(fb, CL_I64, first), out], 0)
			out
		}
		Call(nm, args) | ExternCall(nm, args) => {
			fid := fn_ids.get(nm)
			if fid == null { return 0 }

			var cargs = List[UInt32](reserve: args.length())
			for a in args { cargs.append(vals.get(a) or 0) }

			nret UInt32 := if fn_has_ret.get(nm) or false { 1 } else { 0 }
			rets := ms_cl_call(fb, fid, cargs, nret)
			if rets.is_empty() { return 0 }
			rets[0]
		}
		_ => 0
	}
}

fn emit_cl_term(
	fb UInt64, term &MirTerm, bbs &List[UInt32], vals &Map[UInt32, UInt32],
	ret_ty &MirTy, rt_fault UInt32
) Void {
	match term {
		Br(t) => ms_cl_jump(fb, bbs[t.to_uint64()], [])
		CondBr(c, tb, eb) => ms_cl_brif(
			fb, vals.get(c) or 0, bbs[tb.to_uint64()], [], bbs[eb.to_uint64()], []
		)
		Switch(v, cases, def) => {
			var keys = List[UInt64](reserve: cases.length())
			var tgts = List[UInt32](reserve: cases.length())

			for c in cases {
				keys.append(c.value.to_uint64_wrapping())
				tgts.append(bbs[c.target.to_uint64()])
			}
			ms_cl_switch(fb, vals.get(v) or 0, bbs[def.to_uint64()], keys, tgts)
		}
		Ret(v) => {
			if ret_ty == MirTy.MVoid or v == null {
				ms_cl_ret(fb, [])
			} else {
				ms_cl_ret(fb, [vals.get(v) or 0])
			}
		}
		Fault(_) => {
			void ms_cl_call(fb, rt_fault, [], 0)
			ms_cl_trap(fb, 1)
		}
		Unreachable => ms_cl_trap(fb, 2)
	}
}

fn cl_bin_op(op MirBinOp, is_f Bool) UInt32 {
	return match op {
		Add => if is_f { CL_FADD } else { CL_IADD }
		Sub => if is_f { CL_FSUB } else { CL_ISUB }
		Mul => if is_f { CL_FMUL } else { CL_IMUL }
		Div => if is_f { CL_FDIV } else { CL_SDIV }
		Rem => CL_SREM
		BitAnd => CL_BAND
		BitOr => CL_BOR
		BitXor => CL_BXOR
		Shl => CL_ISHL
		Shr => CL_SSHR
		Ushr => CL_USHR
	}
}

fn cl_cmp_op(op MirCmpOp) UInt32 {
	return match op {
		Eq => CL_EQ
		Ne => CL_NE
		Lt => CL_SLT
		Le => CL_SLE
		Gt => CL_SGT
		Ge => CL_SGE
		ULt => CL_ULT
		ULe => CL_ULE
		UGt => CL_UGT
		UGe => CL_UGE
	}
}

fn emit_cl_unary(fb UInt64, op MirUnaryOp, is_f Bool, xv UInt32) UInt32 {
	return match op {
		Neg => ms_cl_unary(fb, if is_f { CL_FNEG } else { CL_INEG }, xv)
		Not => ms_cl_binary(fb, CL_BXOR, xv, ms_cl_iconst(fb, CL_I8, 1))
		BitNot => ms_cl_unary(fb, CL_BNOT, xv)
	}
}

fn emit_cl_to_str(
	fb UInt64, v UInt32, src_ty &MirTy, rt_i2s, rt_u2s, rt_b2s, rt_f2s UInt32
) UInt32 {
	sl := ms_cl_stack_slot(fb, 16, 3)
	out := ms_cl_stack_addr(fb, sl, 0)

	match src_ty {
		MUInt => void ms_cl_call(fb, rt_u2s, [v, out], 0)
		MBool => void ms_cl_call(fb, rt_b2s, [v, out], 0)
		MFloat => void ms_cl_call(fb, rt_f2s, [v, out], 0)
		_ => void ms_cl_call(fb, rt_i2s, [v, out], 0)
	}

	return out
}
