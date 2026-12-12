import (
	expect_equal, expect_false, expect_true from "@std/test/test.ms",

	optimize_mir from "./opt.ms",
	check_ast from "@hir/check.ms",
	lower_hir from "@mir/lower.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_BYTES,
	MIR_TY_INT,
	MIR_TY_INT8,
	MIR_TY_LIST_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT64,
	MIR_TY_VOID,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BRIF,
	MOP_BYTES_VIEW,
	MOP_CALL,
	MOP_CMP_EQ,
	MOP_CMP_LT,
	MOP_DIV_CHK,
	MOP_ENUM_FIELD,
	MOP_ENUM_TAG,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_ICONST,
	MOP_IS_NOT_NULL,
	MOP_JMP,
	MOP_LIST_NEW,
	MOP_LIST_REPEAT,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MUL_CHK,
	MOP_NOT,
	MOP_NULLABLE_UNWRAP,
	MOP_OR,
	MOP_RES_IS_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_LINE_AT,
	MOP_STR_REPEAT,
	MOP_STR_SCALAR_AT,
	MOP_STR_VIEW,
	MOP_SUB_CHK,
	MirFunc,
	MirModule,
	MirStruct,
	mir_func_new,
	mir_scope_of from "@mir/mir.ms",
	verify_mir from "@mir/verify.ms",
	parse from "@syntax/parser.ms",
	span_none from "@syntax/span.ms",
)

fn has_op(f &MirFunc, target_op UInt8) Bool {
	for blk in f.blocks {
		for id in blk.insts {
			if f.ops[id.to_int()] == target_op { return true }
		}
	}
	return false
}

fn find_func(m &MirModule, name &String) Int {
	for i in 0..m.funcs.length().to_int_wrapping() {
		if m.funcs[i].name == name { return i }
	}
	return -1
}

test "folds constant arithmetic and prunes dead instructions with opcode zeroing" {
	src := """
		fn f() Int {
			dead := 10 + 20
			return (2 + 3) * 7
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	f := opt.funcs[0]
	var found_35 = false
	for id in f.blocks[0].insts {
		if f.ops[id.to_int()] == MOP_ICONST and f.ints[f.a[id.to_int()].to_int()] == 35 {
			found_35 = true
		}
	}
	expect_true(found_35)?
	expect_false(has_op(f, MOP_ADD_CHK))?
	expect_false(has_op(f, MOP_MUL_CHK))?

	// Verify eliminated dead instructions have zeroed opcodes in f.ops.
	var zeroed_count = 0
	for i in 1..f.ops.length().to_int_wrapping() {
		if f.ops[i] == 0 { zeroed_count += 1 }
	}
	expect_true(zeroed_count > 0)?
}

test "folds constant branch, merges single-pred block, and prunes unreachable block" {
	src := """
		fn f() Int {
			if 1 < 2 {
				return 42
			} else {
				return 99
			}
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	f := opt.funcs[0]
	term := f.blocks[0].term
	expect_equal(f.ops[term.to_int()], MOP_RET)?

	ret_val := f.a[term.to_int()]
	expect_equal(f.ops[ret_val.to_int()], MOP_ICONST)?
	expect_equal(f.ints[f.a[ret_val.to_int()].to_int()], 42)?
}

test "preserves overflowing Int64 addition trap" {
	src := """
		fn boom() Int => 9223372036854775807 + 1
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?
	expect_true(has_op(opt.funcs[0], MOP_ADD_CHK))?
}

test "preserves Int8 overflow trap and UInt64 comparison semantics" {
	var f = mir_func_new("sized_checks", true, 0, [], MIR_TY_BOOL)
	b0 := f.new_block()
	c120 := f.emit(b0, MOP_ICONST, MIR_TY_INT8, f.add_int(120), 0, span_none())
	c10 := f.emit(b0, MOP_ICONST, MIR_TY_INT8, f.add_int(10), 0, span_none())
	void f.emit(b0, MOP_ADD_CHK, MIR_TY_INT8, c120, c10, span_none())

	// UInt64 high-bit value (-1 as signed Int) compared with 0 must not fold as signed.
	u_hi := f.emit(b0, MOP_ICONST, MIR_TY_UINT64, f.add_int(-1), 0, span_none())
	u_zero := f.emit(b0, MOP_ICONST, MIR_TY_UINT64, f.add_int(0), 0, span_none())
	cmp := f.emit(b0, MOP_CMP_LT, MIR_TY_BOOL, u_hi, u_zero, span_none())
	f.terminate(b0, MOP_RET, cmp, 0, span_none())

	mod := MirModule(funcs: [f])
	opt := optimize_mir(mod)?
	expect_equal(verify_mir(opt).length(), 0)?
	expect_true(has_op(opt.funcs[0], MOP_ADD_CHK))?
	expect_true(has_op(opt.funcs[0], MOP_CMP_LT))?
}

test "preserves trapping bytes_view, str_repeat, and list_repeat in DCE" {
	var f = mir_func_new("trapping_ops", true, 1, [MIR_TY_BYTES], MIR_TY_VOID)
	b0 := f.new_block()
	bv := f.emit(b0, MOP_LOCAL_LOAD, MIR_TY_BYTES, 0, 0, span_none())
	neg := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(-1), 0, span_none())
	zero := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	ex := f.push_extra(neg)
	f.push_extra(zero)
	f.emit(b0, MOP_BYTES_VIEW, MIR_TY_BYTES, bv, ex, span_none())

	s := f.emit(b0, MOP_SCONST, MIR_TY_STRING, f.add_string("a"), 0, span_none())
	f.emit(b0, MOP_STR_REPEAT, MIR_TY_STRING, s, neg, span_none())

	lst := f.emit(b0, MOP_LIST_NEW, MIR_TY_LIST_BASE, 0, 0, span_none())
	f.emit(b0, MOP_LIST_REPEAT, MIR_TY_LIST_BASE, lst, neg, span_none())
	f.terminate(b0, MOP_RET, MIR_NONE, 0, span_none())

	mod := MirModule(funcs: [f], list_elems: [MIR_TY_INT])
	opt := optimize_mir(mod)?
	expect_equal(verify_mir(opt).length(), 0)?
	expect_true(has_op(opt.funcs[0], MOP_BYTES_VIEW))?
	expect_true(has_op(opt.funcs[0], MOP_STR_REPEAT))?
	expect_true(has_op(opt.funcs[0], MOP_LIST_REPEAT))?
}

test "preserves trapping str_view, str_scalar_at, and side-effecting str_line_at in DCE" {
	var f = mir_func_new("trapping_str_ops", true, 0, [MIR_TY_INT], MIR_TY_VOID)
	b0 := f.new_block()
	s := f.emit(b0, MOP_SCONST, MIR_TY_STRING, f.add_string("a"), 0, span_none())
	neg := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(-1), 0, span_none())
	zero := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	ex_view := f.push_extra(neg)
	f.push_extra(zero)
	f.emit(b0, MOP_STR_VIEW, MIR_TY_STRING, s, ex_view, span_none())

	ex_scalar := f.push_extra(neg)
	f.push_extra(zero)
	f.push_extra(zero)
	f.emit(b0, MOP_STR_SCALAR_AT, MIR_TY_INT, s, ex_scalar, span_none())

	next_addr := f.emit(b0, MOP_LOCAL_ADDR, MIR_TY_INT, 0, 0, span_none())
	ex_line := f.push_extra(zero)
	f.push_extra(next_addr)
	f.emit(b0, MOP_STR_LINE_AT, MIR_TY_STRING, s, ex_line, span_none())
	f.terminate(b0, MOP_RET, MIR_NONE, 0, span_none())

	mod := MirModule(funcs: [f])
	opt := optimize_mir(mod)?
	expect_equal(verify_mir(opt).length(), 0)?
	expect_true(has_op(opt.funcs[0], MOP_STR_VIEW))?
	expect_true(has_op(opt.funcs[0], MOP_STR_SCALAR_AT))?
	expect_true(has_op(opt.funcs[0], MOP_STR_LINE_AT))?
}

test "simplifies algebraic identities for Int and Bool" {
	src := """
		export fn alg_int(x Int) Int {
			a := (x + 0) - 0
			b := (a * 1) / 1
			c := b + (x * 0)
			return c
		}

		export fn alg_bool(x Int, b Bool) Bool {
			same := x == x
			lt_self := x < x
			dbl := not (not b)
			return (dbl and same) or lt_self
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	fi := opt.funcs[find_func(opt, "alg_int")]
	expect_false(has_op(fi, MOP_ADD_CHK))?
	expect_false(has_op(fi, MOP_SUB_CHK))?
	expect_false(has_op(fi, MOP_MUL_CHK))?
	expect_false(has_op(fi, MOP_DIV_CHK))?

	fb := opt.funcs[find_func(opt, "alg_bool")]
	expect_false(has_op(fb, MOP_CMP_EQ))?
	expect_false(has_op(fb, MOP_CMP_LT))?
	expect_false(has_op(fb, MOP_NOT))?
	expect_false(has_op(fb, MOP_AND))?
	expect_false(has_op(fb, MOP_OR))?
}

test "folds nullable, result, struct, and enum wrapper/aggregate identities" {
	src := """
		type Pair {
			x Int
			y Int
		}

		enum Shape {
			Circle(radius Int)
			Rect(width, height Int)
		}

		export fn fold_agg(a, b Int) Int {
			p := Pair(a, b)
			n Int? := p.x
			var res = 0
			if n != null { res = n }
			s := Shape.Rect(res, p.y)
			match s {
				Shape.Circle(r) => { return r }
				Shape.Rect(w, h) => { return w + h }
			}
		}

		export fn fold_res(v Int) Int {
			r Int! := ok(v)
			if r.is_ok() { return r.get_or(0) }
			return 0
		}
	"""
	checked := check_ast(parse(0, src))
	expect_equal(checked.diags.length(), 0)?

	mir := lower_hir(checked)
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	fa := opt.funcs[find_func(opt, "fold_agg")]
	expect_false(has_op(fa, MOP_FIELD_GET))?
	expect_false(has_op(fa, MOP_IS_NOT_NULL))?
	expect_false(has_op(fa, MOP_NULLABLE_UNWRAP))?
	expect_false(has_op(fa, MOP_ENUM_TAG))?
	expect_false(has_op(fa, MOP_ENUM_FIELD))?

	fr := opt.funcs[find_func(opt, "fold_res")]
	expect_false(has_op(fr, MOP_RES_IS_OK))?
	expect_false(has_op(fr, MOP_RES_UNWRAP_OK))?
	expect_false(has_op(fr, MOP_RES_UNWRAP_ERR))?
}

test "forwards in-block local stores and respects LOCAL_ADDR and FIELD_SET" {
	// Case 1: non-address-taken local store -> load is forwarded.
	var f1 = mir_func_new("fwd_ok", true, 1, [MIR_TY_INT, MIR_TY_INT], MIR_TY_INT)
	b0 := f1.new_block()
	p0 := f1.emit(b0, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, span_none())
	f1.emit(b0, MOP_LOCAL_STORE, MIR_TY_VOID, 1, p0, span_none())

	ld := f1.emit(b0, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, span_none())
	f1.terminate(b0, MOP_RET, ld, 0, span_none())

	// Case 2: address-taken local must NOT be forwarded.
	var f2 = mir_func_new("fwd_addr", true, 1, [MIR_TY_INT, MIR_TY_INT], MIR_TY_INT)
	b2 := f2.new_block()
	p2 := f2.emit(b2, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, span_none())
	f2.emit(b2, MOP_LOCAL_STORE, MIR_TY_VOID, 1, p2, span_none())

	addr := f2.emit(b2, MOP_LOCAL_ADDR, MIR_TY_INT, 1, 0, span_none())

	// Keep addr live via a dummy side-effecting store or print isn't needed;
	// use PTR_STORE-like or call to keep it live: actually call external fn.
	var ext = mir_func_new("touch", false, 1, [MIR_TY_INT], MIR_TY_VOID)
	ext.is_extern = true

	ex_call := f2.push_extra(1)
	f2.push_extra(addr)
	f2.emit(b2, MOP_CALL, MIR_TY_VOID, 2, ex_call, span_none())

	ld2 := f2.emit(b2, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, span_none())
	f2.terminate(b2, MOP_RET, ld2, 0, span_none())

	// Case 3: FIELD_SET invalidates cached whole-struct store.
	var f3 = mir_func_new(
		"fwd_fset", true, 1, [MIR_TY_INT, MIR_TY_STRUCT_BASE], MIR_TY_INT
	)
	b3 := f3.new_block()
	c1 := f3.emit(b3, MOP_ICONST, MIR_TY_INT, f3.add_int(1), 0, span_none())
	c2 := f3.emit(b3, MOP_ICONST, MIR_TY_INT, f3.add_int(2), 0, span_none())
	ex_st := f3.push_extra(1)
	f3.push_extra(c1)

	st_v := f3.emit(b3, MOP_STRUCT_INIT, MIR_TY_STRUCT_BASE, 0, ex_st, span_none())
	f3.emit(b3, MOP_LOCAL_STORE, MIR_TY_VOID, 1, st_v, span_none())

	ex_fs := f3.push_extra(0)
	f3.push_extra(c2)
	f3.emit(b3, MOP_FIELD_SET, MIR_TY_VOID, 1, ex_fs, span_none())

	ld3 := f3.emit(b3, MOP_LOCAL_LOAD, MIR_TY_STRUCT_BASE, 1, 0, span_none())
	fg3 := f3.emit(b3, MOP_FIELD_GET, MIR_TY_INT, ld3, 0, span_none())
	f3.terminate(b3, MOP_RET, fg3, 0, span_none())

	mod := MirModule(
		funcs: [f1, f2, ext, f3], structs: [MirStruct("Box", [MIR_TY_INT])]
	)
	opt := optimize_mir(mod)?
	expect_equal(verify_mir(opt).length(), 0)?

	// f1: local 1 load should be eliminated; only param 0 load remains.
	var f1_loads = 0
	for id in opt.funcs[0].blocks[0].insts {
		if opt.funcs[0].ops[id.to_int()] == MOP_LOCAL_LOAD { f1_loads += 1 }
	}
	expect_equal(f1_loads, 1)?

	// f2: local 1 load must remain because local 1 is address-taken.
	var f2_loc1_load = false
	for id in opt.funcs[1].blocks[0].insts {
		if (
			opt.funcs[1].ops[id.to_int()] == MOP_LOCAL_LOAD
			and opt.funcs[1].a[id.to_int()] == 1
		) {
			f2_loc1_load = true
		}
	}
	expect_true(f2_loc1_load)?

	// f3: FIELD_GET must remain (not folded to c1) because FIELD_SET invalidated local
	// 1.
	expect_true(has_op(opt.funcs[3], MOP_FIELD_GET))?
}

test "collapses same-target BRIF, threads trampolines, and merges single-pred blocks" {
	var f = mir_func_new("cfg_clean", true, 1, [MIR_TY_BOOL], MIR_TY_INT)
	b0 := f.new_block()
	b1 := f.new_block()
	b2 := f.new_block()
	cond := f.emit(b0, MOP_LOCAL_LOAD, MIR_TY_BOOL, 0, 0, span_none())
	ex := f.push_extra(b1)
	f.push_extra(b1)
	f.terminate(b0, MOP_BRIF, cond, ex, span_none())

	// b1 is an empty trampoline to b2.
	f.terminate(b1, MOP_JMP, b2, 0, span_none())

	// b2 returns constant 7.
	c7 := f.emit(b2, MOP_ICONST, MIR_TY_INT, f.add_int(7), 0, span_none())
	f.terminate(b2, MOP_RET, c7, 0, span_none())

	mod := MirModule(funcs: [f])
	opt := optimize_mir(mod)?
	expect_equal(verify_mir(opt).length(), 0)?

	of := opt.funcs[0]
	expect_equal(of.ops[of.blocks[0].term.to_int()], MOP_RET)?
	expect_equal(of.blocks[1].insts.length(), 0)?
	expect_equal(of.blocks[2].insts.length(), 0)?
}

test "inlines single-return, multi-return, and local var-param callees, skips recursive and field var-param callees" {
	src := """
		type Box {
			x Int
		}

		fn add_one(x Int) Int => x + 1

		fn sign_val(x Int) Int {
			if x > 0 { return 1 }
			if x < 0 { return -1 }
			return 0
		}

		fn fact(n Int) Int {
			if n <= 1 { return 1 }
			return n * fact(n - 1)
		}

		fn bump(var x Int) Void {
			x = x + 1
		}

		export fn caller_single() Int => add_one(41)

		export fn caller_multi(x Int) Int => sign_val(x)

		export fn caller_rec(n Int) Int => fact(n)

		export fn caller_var(a Int) Int {
			var v = a
			bump(v)
			return v
		}

		export fn caller_var_field(a Int) Int {
			var b = Box(a)
			bump(b.x)
			return b.x
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// Single-return helper inlined and folded to 42 with no MOP_CALL left.
	cs := opt.funcs[find_func(opt, "caller_single")]
	expect_false(has_op(cs, MOP_CALL))?

	term := cs.blocks[0].term
	expect_equal(cs.ops[term.to_int()], MOP_RET)?

	rv := cs.a[term.to_int()]
	expect_equal(cs.ops[rv.to_int()], MOP_ICONST)?
	expect_equal(cs.ints[cs.a[rv.to_int()].to_int()], 42)?

	// Multi-return helper inlined cleanly (no MOP_CALL left).
	cm := opt.funcs[find_func(opt, "caller_multi")]
	expect_false(has_op(cm, MOP_CALL))?

	// Recursive function is cyclic -> skipped (MOP_CALL remains).
	cr := opt.funcs[find_func(opt, "caller_rec")]
	expect_true(has_op(cr, MOP_CALL))?

	// Local var-param callee aliases the caller local -> inlined (no MOP_CALL left).
	cv := opt.funcs[find_func(opt, "caller_var")]
	expect_false(has_op(cv, MOP_CALL))?

	// Non-local (field) var-param callee -> skipped (MOP_CALL remains).
	cvf := opt.funcs[find_func(opt, "caller_var_field")]
	expect_true(has_op(cvf, MOP_CALL))?
}

test "prunes dead functions while preserving main, exported, closure, and iface roots" {
	src := """
		interface Greeter {
			fn greet() Int
		}

		type Dog {
			age Int
		}

		fn Dog.greet() Int => self.age

		fn dead_helper(x Int) Int => x * 2

		fn used_in_closure(x Int) Int => x + 5

		export fn exported_fn() Int => 10

		fn main() Void {
			f := fn(x Int) Int => used_in_closure(x)
			_r := f(3)
			g Greeter := Dog(4)
			_a := g.greet()
		}
	"""
	checked := check_ast(parse(0, src))
	expect_equal(checked.diags.length(), 0)?

	mir := lower_hir(checked)
	orig_len := mir.funcs.length()
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// Module function table indices stay stable; the one interface slot adds its thunk.
	expect_equal(opt.funcs.length(), orig_len + 1)?

	// Unreachable private helper is pruned.
	dh := find_func(opt, "dead_helper")
	expect_true(dh >= 0)?
	expect_true(opt.funcs[dh].blocks.is_empty())?

	// main and exported_fn are preserved.
	expect_false(opt.funcs[find_func(opt, "main")].blocks.is_empty())?
	expect_false(opt.funcs[find_func(opt, "exported_fn")].blocks.is_empty())?

	// The vtable slot holds a thunk that has the method folded in, so the method itself
	// is dead.
	expect_equal(opt.vtable_thunks.length(), 1)?

	th := find_func(opt, "Dog__greet__iface0")
	expect_true(th >= 0)?
	expect_false(opt.funcs[th].blocks.is_empty())?
	expect_false(opt.funcs[th].ops.contains(MOP_CALL))?

	dg := find_func(opt, "Dog__greet")
	expect_true(dg >= 0)?
	expect_true(opt.funcs[dg].blocks.is_empty())?
}

test "optimizes 20 functions via parallel batching path" {
	var funcs = List[MirFunc]()

	for k in 0..20 {
		var f = mir_func_new(f"fn_{k}", true, 0, [], MIR_TY_INT)
		b0 := f.new_block()
		c1 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(k), 0, span_none())
		c2 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(10), 0, span_none())
		sum := f.emit(b0, MOP_ADD_CHK, MIR_TY_INT, c1, c2, span_none())
		f.terminate(b0, MOP_RET, sum, 0, span_none())
		funcs.append(f)
	}

	mod := MirModule(funcs: funcs)
	opt := optimize_mir(mod)?
	expect_equal(verify_mir(opt).length(), 0)?
	expect_equal(opt.funcs.length(), 20)?

	for k in 0..20 {
		f := opt.funcs[k]
		expect_false(has_op(f, MOP_ADD_CHK))?

		rv := f.a[f.blocks[0].term.to_int()]
		expect_equal(f.ints[f.a[rv.to_int()].to_int()], k + 10)?
	}
}

test "inlines faulting callees with recorded MirScope chains when source_files is non-empty" {
	src := """
		fn probe(x Int) Int => x + 1
		fn mid(x Int) Int => probe(x)
		fn is_pos(x Int) Bool => x > 0
		export fn call_probe(x Int) Int => probe(x)
		export fn call_mid(x Int) Int => mid(x)
		export fn call_pos(x Int) Bool => is_pos(x)
	"""
	var mir = lower_hir(check_ast(parse(0, src)))
	mir.source_files = ["probe.ms"]

	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// Faulting callee (MOP_ADD_CHK) inlines and records a scope for fault traces.
	cp := opt.funcs[find_func(opt, "call_probe")]
	expect_false(has_op(cp, MOP_CALL))?
	expect_equal(cp.scopes.length(), 1)?
	expect_equal(cp.scopes[0].name, "probe")?
	expect_equal(cp.scopes[0].parent.to_int(), 0)?

	var cp_add_scope = 0
	for blk in cp.blocks {
		for id in blk.insts {
			if cp.ops[id.to_int()] == MOP_ADD_CHK {
				cp_add_scope = mir_scope_of(cp, id).to_int()
			}
		}
	}
	expect_equal(cp_add_scope, 1)?

	// Nested faulting callees (call_mid -> mid -> probe) record a parent chain.
	cm := opt.funcs[find_func(opt, "call_mid")]
	expect_false(has_op(cm, MOP_CALL))?
	expect_equal(cm.scopes.length(), 2)?
	expect_equal(cm.scopes[0].name, "mid")?
	expect_equal(cm.scopes[0].parent.to_int(), 0)?
	expect_equal(cm.scopes[1].name, "probe")?
	expect_equal(cm.scopes[1].parent.to_int(), 1)?

	var cm_add_scope = 0
	for blk in cm.blocks {
		for id in blk.insts {
			if cm.ops[id.to_int()] == MOP_ADD_CHK {
				cm_add_scope = mir_scope_of(cm, id).to_int()
			}
		}
	}
	expect_equal(cm_add_scope, 2)?

	// Non-faulting callee (MOP_CMP_GT only) also inlines.
	expect_false(has_op(opt.funcs[find_func(opt, "call_pos")], MOP_CALL))?
}

test "range analysis elides checked addition in bounded loops while keeping unbounded checks" {
	src := """
		export fn sum_1000() Int {
			var t = 0
			for i in 0..1000 {
				t += i
			}
			return t
		}

		export fn add_param(x Int) Int => x + 1
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// Bounded loop counter and accumulator elide all checked additions.
	expect_false(has_op(opt.funcs[find_func(opt, "sum_1000")], MOP_ADD_CHK))?
	expect_true(has_op(opt.funcs[find_func(opt, "sum_1000")], MOP_ADD))?

	// Unbounded parameter addition retains overflow check.
	expect_true(has_op(opt.funcs[find_func(opt, "add_param")], MOP_ADD_CHK))?
}

test "range analysis sees the code a call brings in when the call is inlined" {
	src := """
		fn bump(x Int) Int => x + 1

		export fn bump_all() Int {
			var t = 0
			for i in 0..1000 {
				t = bump(i)
			}
			return t
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// `x + 1` is checked on its own, and proven once `i` is the bounded loop counter.
	expect_false(has_op(opt.funcs[find_func(opt, "bump_all")], MOP_ADD_CHK))?
}

test "range analysis keeps a loop condition's bound in the blocks after a faulting access" {
	src := """
		export fn pairs(xs List[Int]) Int {
			n := xs.length()
			var t = 0
			var i = 0
			while i < n {
				var j = i + 1
				while j < n {
					t = xs[j]
					j += 1
				}
				i += 1
			}
			return t
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// `j < n` bounds `j` below the largest Int, so `j += 1` after the access cannot overflow.
	expect_false(has_op(opt.funcs[find_func(opt, "pairs")], MOP_ADD_CHK))?
}

test "range analysis keeps the check on a sum its loop count does not bound" {
	src := """
		export fn sum_to(n Int) Int {
			var t = 0
			for i in 0..n {
				t += i
			}
			return t
		}

		export fn nested() Int {
			var t = 0
			for i in 0..10 {
				for j in 0..1000000000 {
					t += 1000000000
				}
			}
			return t
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// The count of `sum_to` is a parameter: the sum can overflow. In `nested`, the
	// inner loop adds 10^18 a billion times, which the outer loop's count of 10 does
	// not cover.
	expect_true(has_op(opt.funcs[find_func(opt, "sum_to")], MOP_ADD_CHK))?
	expect_true(has_op(opt.funcs[find_func(opt, "nested")], MOP_ADD_CHK))?
}

test "back-to-front inlining and cross-block range filtering handle many sequential calls" {
	var lines = [
		"fn bump(x Int) Int => x + 1", "export fn chain() Int {", "\tvar t = 0"
	]
	for _k in 0..80 {
		lines.append("\tt = bump(t)")
	}
	lines.append("\treturn t")
	lines.append("}")

	src := lines.join("\n")
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	ch := opt.funcs[find_func(opt, "chain")]
	expect_false(has_op(ch, MOP_CALL))?
	expect_false(has_op(ch, MOP_ADD_CHK))?

	term := ch.blocks[0].term
	expect_equal(ch.ops[term.to_int()], MOP_RET)?

	rv := ch.a[term.to_int()]
	expect_equal(ch.ops[rv.to_int()], MOP_ICONST)?
	expect_equal(ch.ints[ch.a[rv.to_int()].to_int()], 80)?
}

test "prune_dead_funcs drops hooks and helpers of unreachable types" {
	src := """
		type Unused {
			x Int = 42
		}

		fn Unused.to_string() String => "unused"

		interface UnusedIface {
			fn ping() Int
		}

		type Used {
			y Int = 7
		}

		fn Used.to_string() String => "used"

		fn main() Int {
			u := Used()
			return u.y
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// Unused struct's hooks/defaults and UnusedIface's drop/copy helpers are pruned.
	for st in opt.structs {
		if st.name == "Unused" {
			expect_equal(st.text_hook_fn.to_int(), 0)?
			expect_equal(st.json_hook_fn.to_int(), 0)?
			for df in st.field_default_funcs {
				expect_equal(df.to_int(), 0)?
			}
		}
	}

	var unused_iface_drop_live = false
	for f in opt.funcs {
		if f.name.starts_with("__iface_drop_") and not f.blocks.is_empty() {
			unused_iface_drop_live = true
		}
	}
	expect_false(unused_iface_drop_live)?

	// Used struct's default/text hook stays live because `main` constructs `Used`.
	var used_found = false

	for st in opt.structs {
		if st.name == "Used" {
			used_found = true
			expect_true(st.text_hook_fn != 0)?
			expect_false(opt.funcs[st.text_hook_fn.to_int() - 1].blocks.is_empty())?
		}
	}

	expect_true(used_found)?
}
