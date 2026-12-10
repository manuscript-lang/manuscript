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

test "promise-returning function may capture non-move fn param in escaping closure" {
	src := """
		type Promise[U] {
			id Int
		}

		fn start(move work fn(Int) Void) Int {
			work(1)
			return 1
		}

		fn promise[U](entry fn() U) Promise[U] {
			id := start(n => {
				_v := entry()
			})
			return Promise[U](id: id)
		}

		fn main() Int {
			p := promise(() => 42)
			return p.id
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 0)?
}

test "non-promise function still requires move for fn param captured in escaping closure" {
	src := """
		fn wrap(entry fn() Int) fn() Int {
			return () => entry()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"the body keeps `entry`, so the signature must say so: write `move entry fn(...) Type`"
		)
	)?
}

test "synthetic close wrapper temp does not trigger var_takes on __self field" {
	src := """
		type Handle {
			id Int
		}

		fn move Handle.close() Void! {
			return ok()
		}

		fn take_cb(move f fn() Int) Int {
			return f()
		}

		fn run(move h Handle) Int {
			return take_cb(() => h.id)
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 0)?
}

test "user var binding still rejects taking field of borrowed parameter" {
	src := """
		type Bag {
			items List[Int]
		}

		fn bad(bag Bag) Int {
			var copy = bag.items
			copy.append(1)
			return copy.length()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(msgs[0].contains("`var copy` cannot take `bag.items`"))?
}
