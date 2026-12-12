import (
	expect_equal, expect_true from "@std/test/test.ms",

	lower_hir, lower_hir_with_own from "./lower.ms",
	MIR_TY_RESULT_BASE,
	MIR_TY_STRING,
	MOP_CALL,
	MOP_DROP,
	MOP_ICONST,
	MOP_LIST_FREE_RAW,
	MOP_LOCAL_ADDR,
	MOP_RES_UNWRAP_ERR from "./mir.ms",
	print_mir from "./print.ms",
	verify_mir from "./verify.ms",
	display_source_file from "@abi/source_path.ms",
	check_ast from "@hir/check.ms",
	check_ownership from "@own/check.ms",
	parse from "@syntax/parser.ms",
)

test "lowers HIR to verified MIR and prints canonical text" {
	src := """
		fn add(a Int, b Int) Int => a + b

		fn main() Int {
			var acc = 0
			var i = 0
			while i < 5 {
				acc += add(i, 1)
				i += 1
			}
			return acc
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	errs := verify_mir(mir)
	expect_equal(errs.length(), 0)?

	text := print_mir(mir)
	expect_true(text.contains("add.chk"))?
	expect_true(text.contains("call @add"))?
}

test "lowers for-range, break, continue, value if, and extern fn" {
	src := """
		extern fn labs(x Int) Int

		fn main() Int {
			var acc = 0
			for i in 0..10 {
				if i == 3 { continue }
				if i == 8 { break }
				acc += if i % 2 == 0 { i * 10 } else { i }
			}
			return labs(-acc)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	mir := lower_hir(hir)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_true(mir.funcs[0].is_extern)?
}

test "display_source_file preserves @std paths and strips user directories" {
	expect_equal(display_source_file("@std/math/math.ms"), "@std/math/math.ms")?
	expect_equal(
		display_source_file("/repo/src/stdlib/math/math.ms"), "@std/math/math.ms"
	)?
	expect_equal(display_source_file("C:\\repo\\src\\stdlib\\core.ms"), "@std/core.ms")?
	expect_equal(display_source_file("/tmp/user/main.ms"), "main.ms")?
}

test "lowers partial field move closes, field drop flags, and field drops cleanly" {
	src := """
		type Door {
			id Int
		}

		fn move Door.close() Void! {
			void self.id
			return ok(void)
		}

		type Yard {
			a Door
			b Door
		}

		type Manor {
			y Yard
			c Door
			name String
		}

		fn keep_door(move d Door) Void {
			void d.id
		}

		fn nested_and_maybe(flag Bool) Void {
			e := Manor(Yard(Door(1), Door(2)), Door(3), "manor")
			if flag {
				keep_door(e.c)
			}
			keep_door(e.y.b)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	text := print_mir(mir)
	expect_true(text.contains("field.get"))?
	expect_true(text.contains("drop"))?
}

test "drop glue frees List[Res] raw buffer and skips moved Res? without double-free" {
	src := """
		interface Work {
			fn label() String
		}

		type Res {
			tag String
		}

		fn move Res.close() Void {
			void self.tag
		}

		type ListHolder {
			items List[Res]
			name String
		}

		fn ListHolder.label() String => return self.name.clone()

		type OptHolder {
			opt Res?
			name String
		}

		fn OptHolder.label() String => return self.name.clone()

		fn make_boxes() String {
			w1 Work := ListHolder([Res("a")], "list")
			w2 Work := OptHolder(Res("b"), "opt")
			return w1.label() + w2.label()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	var saw_struct_close = 0
	var saw_list_free_raw = false

	for f in mir.funcs {
		if f.name.starts_with("__struct_close_") {
			saw_struct_close += 1
			for op in f.ops {
				expect_true(op != MOP_DROP)?
			}
		}

		if f.name.starts_with("__idrop_") {
			for op in f.ops {
				if op == MOP_LIST_FREE_RAW { saw_list_free_raw = true }
			}
		}
	}

	expect_true(saw_struct_close >= 2)?
	expect_true(saw_list_free_raw)?
}

test "borrowed list and map resource views do not emit close calls" {
	src := """
		type Handle {
			id Int
		}

		fn move Handle.close() Void {
			void self.id
		}

		fn from_list(xs List[Handle]) Int {
			h := xs[0]
			return h.id
		}

		fn from_map(m Map[String, Handle], key String) Int {
			found := m.get(key)
			if found != null { return found.id }
			return 0
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	close_id := (
		mir.funcs.find_index(f => f.name == "Handle__close") or 18446744073709551615
	).to_int_wrapping()
	expect_true(close_id >= 0)?

	for fname in ["from_list", "from_map"] {
		fi := (mir.funcs.find_index(f => f.name == fname) or 18446744073709551615).to_int_wrapping()
		expect_true(fi >= 0)?

		f := mir.funcs[fi]
		for i in 0..f.ops.length().to_int_wrapping() {
			if f.ops[i] == MOP_CALL {
				expect_true(f.a[i].to_int() != close_id)?
			}
		}
	}
}

test "composite resource temporaries close struct fields and list elements at statement end" {
	src := """
		type Door {
			name String
		}

		fn move Door.close() Void {
			void self.name
		}

		fn Door.label() String => self.name.clone()

		type Pair {
			a Door
			b Door
		}

		fn make_pair() Pair => Pair(Door("pa"), Door("pb"))

		fn make_doors() List[Door] => [Door("l1"), Door("l2")]

		fn run() String {
			first := make_pair().a.label()
			second := make_doors()[1].label()
			return first + second
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	close_id := (
		mir.funcs.find_index(f => f.name == "Door__close") or 18446744073709551615
	).to_int_wrapping()
	run_id := (mir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(close_id >= 0 and run_id >= 0)?

	rf := mir.funcs[run_id]
	var close_calls = 0
	var list_free_raws = 0

	for i in 0..rf.ops.length().to_int_wrapping() {
		if rf.ops[i] == MOP_CALL and rf.a[i].to_int() == close_id {
			close_calls += 1
		}
		if rf.ops[i] == MOP_ICONST {
			expect_true(rf.a[i].to_int() < rf.ints.length().to_int_wrapping())?
		}

		if rf.ops[i] == MOP_LIST_FREE_RAW {
			list_free_raws += 1
			expect_equal(rf.ops[rf.a[i].to_int()], MOP_LOCAL_ADDR)?
		}
	}

	// Pair temp closes fields b and a (2 calls) + List[Door] temp loop closes elements
	// (1 call).
	expect_true(close_calls >= 3)?
	expect_true(list_free_raws >= 1)?
}

test "map resource temporaries use valid iconst indices" {
	src := """
		type Door {
			name String
		}

		fn move Door.close() Void {
			void self.name
		}

		fn make_map() Map[String, Door] => {"a": Door("one")}

		fn run() Int => make_map().length()
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	run_id := (mir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_id >= 0)?

	rf := mir.funcs[run_id]
	for i in 0..rf.ops.length().to_int_wrapping() {
		if rf.ops[i] == MOP_ICONST {
			expect_true(rf.a[i].to_int() < rf.ints.length().to_int_wrapping())?
		}
	}
}

test "borrowed List of interface for-loop does not free list raw" {
	src := """
		interface Greeter {
			fn tag() Int
		}

		type Item {
			id Int
		}

		fn Item.tag() Int => self.id

		fn sum_tags(items List[Greeter]) Int {
			var total = 0
			for g in items {
				total += g.tag()
			}
			return total
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	fn_id := (mir.funcs.find_index(f => f.name == "sum_tags") or 18446744073709551615).to_int_wrapping()
	expect_true(fn_id >= 0)?

	rf := mir.funcs[fn_id]
	var free_raws = 0
	for i in 0..rf.ops.length().to_int_wrapping() {
		if rf.ops[i] == MOP_LIST_FREE_RAW { free_raws += 1 }
	}
	expect_equal(free_raws, 0)?
}

test "owned for-loop frees remaining elements on try error exit" {
	src := """
		fn check(s String) Int! => ok(s.length())

		fn sum_all(move items List[String]) Int! {
			var total = 0
			for s in items {
				total += check(s)?
			}
			return ok(total)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	fn_id := (mir.funcs.find_index(f => f.name == "sum_all") or 18446744073709551615).to_int_wrapping()
	expect_true(fn_id >= 0)?

	rf := mir.funcs[fn_id]
	var free_raws = 0
	for i in 0..rf.ops.length().to_int_wrapping() {
		if rf.ops[i] == MOP_LIST_FREE_RAW { free_raws += 1 }
	}
	expect_true(free_raws >= 2)?
}

test "borrowed-ok Result temporary and local drop only the Err payload in MIR" {
	src := """
		type Box {
			names List[String]
		}

		fn hold Box.pick(i Int) &String! {
			if i >= self.names.length() { return error(Error("oob")) }
			return ok(self.names[i])
		}

		fn run(b Box) Bool {
			a := b.pick(7).is_error()
			r := b.pick(0)
			return a or r.is_error()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [], [src])
	expect_equal(own.diags.length(), 0)?

	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	fn_id := (mir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(fn_id >= 0)?

	rf := mir.funcs[fn_id]
	var err_unwraps = 0
	var err_drops = 0
	var res_or_str_drops = 0

	for i in 0..rf.ops.length().to_int_wrapping() {
		if rf.ops[i] == MOP_RES_UNWRAP_ERR { err_unwraps += 1 }

		if rf.ops[i] == MOP_DROP {
			if rf.tys[i] >= MIR_TY_RESULT_BASE or rf.tys[i] == MIR_TY_STRING {
				res_or_str_drops += 1
			} else {
				err_drops += 1
			}
		}
	}

	expect_equal(err_unwraps, 2)?
	expect_equal(err_drops, 2)?
	expect_equal(res_or_str_drops, 0)?
}
