import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	check_ast from "@hir/check.ms",
	build_line_table from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
)

fn check_diags(src &String) List[String] {
	hir := check_ast(parse(0, src))
	tables := [build_line_table(src)]
	own := check_ownership(hir, tables, [src.clone()])

	return own.diags.map(
		d => {
			at := tables[0].line_col(d.span.start)
			return f"{at.line}:{at.column} {d.message}"
		}
	)
}

test "lent slice, chars, and lines views are tracked across Result unwraps" {
	src := """
		type Page {
			rows List[Int]
		}

		fn keep_slice(xs List[Int]) Page {
			return Page(xs.slice(0, 2).get())
		}

		fn keep_chars(text String) List[String] {
			return text.chars()
		}

		fn keep_lines(text String) List[String] {
			return text.lines()
		}

		fn borrowed_chars(hold text String) &List[String] {
			return text.chars()
		}

		fn mutate_while_sliced() Int {
			var xs = [1, 2, 3, 4]
			ys := xs.slice(0, 2).get_or([])
			xs.append(5)
			return ys.length()
		}
	"""
	diags := check_diags(src)
	expect_equal(diags.length(), 4)?
	expect_true(
		diags[0].contains(
			"`slice` borrows `xs`, which this position would keep"
		)
	)?
	expect_true(
		diags[1].contains(
			"`chars` borrows `text`, which this position would keep"
		)
	)?
	expect_true(
		diags[2].contains(
			"`lines` borrows `text`, which this position would keep"
		)
	)?
	expect_true(diags[3].contains("cannot change `xs` while `ys` borrows it"))?
}

test "escaping closure owns its captures and allows later reassignment" {
	src := """
		fn make_headline() fn() String {
			var subject = "Weekly update"
			headline := () => {
				return subject.clone()
			}
			subject = "Launch announcement"
			return headline
		}
	"""
	diags := check_diags(src)
	expect_equal(diags, [])?
}

test "lambda with borrowed return checks hold parameter mode" {
	src := """
		type Person {
			name String
		}

		fn bad_non_hold(p Person) String {
			f := fn(q Person) &String => q.name
			return f(p).clone()
		}

		fn ok_hold(p Person) String {
			f := fn(hold q Person) &String => q.name
			return f(p).clone()
		}
	"""
	diags := check_diags(src)
	expect_equal(diags.length(), 1)?
	expect_true(
		diags[0].contains(
			"the closure's result is a part of `q`, which is not marked `hold`"
		)
	)?
}

test "loop mutation reports once without duplicate loop-item borrow diagnostic" {
	src := """
		fn use_before_exit() Void {
			var xs = ["a", "b"]
			for x in xs {
				if x == "a" {
					xs.append("z")
					print(x)
					break
				}
			}
		}
	"""
	diags := check_diags(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("while the loop at"))?
}

test "bound method, var entry, and use-after-close spans point at exact names" {
	src := """
		type Gate {
			name String
		}

		fn move Gate.close() Void! {
			return ok()
		}

		fn bad_method() fn() String? {
			var xs = ["hello"]
			return xs.pop
		}

		fn bad_close() Void! {
			gate := Gate("a")
			gate.close()?
			print(gate.name)
		}
	"""
	diags := check_diags(src)
	expect_equal(diags.length(), 2)?
	expect_true(diags[0].starts_with("11:15 this method value changes `xs`"))?
	expect_true(diags[1].contains("`gate` is moved here but used again at 17:11"))?
}
