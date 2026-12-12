import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	check_ast from "@hir/check.ms",
	build_line_table from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
)

fn build_many_funcs_src() String {
	bad_move_tpl := """
		fn bad_move___N__(move s String) Int {
			_a := sink(s)
			return s.length()
		}
	"""
	bad_borrow_tpl := """
		fn bad_borrow___N__(s String) &String {
			return s
		}
	"""
	generic_bad_tpl := """
		fn gen_bad___N__[T](x T) &T {
			return x
		}
		fn call_gen___N__(s String) &String => gen_bad___N__(s)
	"""
	closure_tpl := """
		fn closure_fn___N__() Void {
			var xs = ["a"]
			grow := () => {
				xs.append("x")
			}
			again := () => {
				grow()
			}
			size := () => xs.length()
			again()
			_n := size()
		}
	"""
	ok_tpl := """
		fn ok_fn___N__(a String, b Int) Int {
			var xs = [a.clone(), "x"]
			if b > 0 {
				xs.append("y")
			}
			return xs.length()
		}
	"""
	var parts = List[String]()
	parts.append("fn sink(move s String) Int => s.length()")

	for i in 0..48 {
		tag := f"{i}"

		if i % 8 == 0 {
			parts.append(bad_move_tpl.replace("__N__", tag))
		} else if i % 8 == 2 {
			parts.append(bad_borrow_tpl.replace("__N__", tag))
		} else if i % 8 == 4 {
			parts.append(generic_bad_tpl.replace("__N__", tag))
		} else if i % 8 == 6 {
			parts.append(closure_tpl.replace("__N__", tag))
		} else {
			parts.append(ok_tpl.replace("__N__", tag))
		}
	}

	return parts.join("\n")
}

test "parallel check_ownership matches sequential facts, parks, and diagnostic order" {
	src := build_many_funcs_src()
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_true(hir.funcs.length() >= 64)?

	tables := [build_line_table(src)]
	seq := check_ownership(hir, tables, [src.clone()], 1)
	par := check_ownership(hir, tables, [src.clone()], 4)
	expect_equal(par.funcs.length(), seq.funcs.length())?
	expect_equal(par.parks.length(), seq.parks.length())?
	for i in 0..seq.parks.length().to_int_wrapping() {
		expect_equal(par.parks[i], seq.parks[i])?
	}

	for i in 0..seq.funcs.length().to_int_wrapping() {
		sf := seq.funcs[i]
		pf := par.funcs[i]
		expect_equal(pf.fn_id, sf.fn_id)?
		expect_equal(pf.exit_drops.length(), sf.exit_drops.length())?
		expect_equal(pf.overwrite_drops.length(), sf.overwrite_drops.length())?
		expect_equal(pf.needs_drop_flag.length(), sf.needs_drop_flag.length())?
		expect_equal(pf.move_nodes.length(), sf.move_nodes.length())?
		expect_equal(pf.copy_nodes.length(), sf.copy_nodes.length())?
		expect_equal(pf.unwind_drops.length(), sf.unwind_drops.length())?
		expect_equal(pf.temp_nodes.length(), sf.temp_nodes.length())?
		expect_equal(pf.owner_locals.length(), sf.owner_locals.length())?
		for j in 0..sf.exit_drops.length().to_int_wrapping() {
			expect_equal(pf.exit_drops[j], sf.exit_drops[j])?
		}
		for j in 0..sf.needs_drop_flag.length().to_int_wrapping() {
			expect_equal(pf.needs_drop_flag[j], sf.needs_drop_flag[j])?
		}
		for j in 0..sf.owner_locals.length().to_int_wrapping() {
			expect_equal(pf.owner_locals[j], sf.owner_locals[j])?
		}
	}

	expect_true(seq.diags.length() >= 18)?
	expect_equal(par.diags.length(), seq.diags.length())?

	for i in 0..seq.diags.length().to_int_wrapping() {
		expect_equal(par.diags[i].span.file, seq.diags[i].span.file)?
		expect_equal(par.diags[i].span.start, seq.diags[i].span.start)?
		expect_equal(par.diags[i].message, seq.diags[i].message)?
	}
}
