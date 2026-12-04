import (
	expect_equal, expect_true from "@std/test/test.ms",

	display_source_file from "./display.ms",
	lower_hir, lower_hir_with_own from "./lower.ms",
	MOP_DROP, MOP_LIST_FREE_RAW from "./mir.ms",
	print_mir from "./print.ms",
	verify_mir from "./verify.ms",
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
		display_source_file("/repo/src/stdlib/math/math.ms"),
		"@std/math/math.ms",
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

		fn ListHolder.label() String => return self.name

		type OptHolder {
			opt Res?
			name String
		}

		fn OptHolder.label() String => return self.name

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
