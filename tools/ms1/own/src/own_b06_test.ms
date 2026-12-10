import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	check_ast from "@hir/check.ms",
	build_line_table from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
)

fn check_src(src &String) List[String] {
	hir := check_ast(parse(0, src))
	tables := [build_line_table(src)]
	own := check_ownership(hir, tables, [src.clone()])
	return own.diags.map(d => d.message.clone())
}

test "loop mutation followed by break or return in same block is allowed" {
	src := """
		fn first_b(var xs List[String]) Int {
			for x in xs {
				if x == "b" {
					xs.append("d")
					break
				}
			}
			for x in xs {
				if x == "c" {
					xs = ["z"]
					return xs.length()
				}
			}
			return xs.length()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 0)?
}

test "escaping bound method value on owned local at last use is allowed" {
	src := """
		interface Greeter {
			fn greet() String
		}

		type Person {
			name String
		}

		fn Person.greet() String {
			return "hello " + self.name
		}

		fn make_via_binding() fn() Int {
			xs := ["a", "b"]
			f := xs.length
			return f
		}

		fn make_iface_via_binding() fn() String {
			g Greeter := Person(name: "again")
			f := g.greet
			return f
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 0)?
}

test "regression: inner break still rejects mutating outer iterated list" {
	src := """
		fn inner_break() Void {
			var xs = ["a", "b"]
			for x in xs {
				for j in 0..2 {
					if j == 1 {
						xs.append("z")
						break
					}
				}
			}
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(msgs[0].contains("cannot change `xs` while the loop at"))?
}
