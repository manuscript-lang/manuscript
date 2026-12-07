import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	check_ast from "@hir/check.ms",
	build_line_table from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
)

fn check_src(src String) List[String] {
	hir := check_ast(parse(0, src))
	tables := [build_line_table(src)]
	own := check_ownership(hir, tables, [src.clone()])
	return own.diags.map(d => d.message.clone())
}

test "resource use after close uses resource wording" {
	src := """
		type Gate {
			name String
		}

		fn move Gate.close() Void! {
			return ok()
		}

		fn twice() Void! {
			gate := Gate("a")
			gate.close()?
			gate.close()?
		}

		fn read_after() Void! {
			gate := Gate("a")
			gate.close()?
			print(gate.name)
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains("`gate` is moved here but used again") and msgs[
			0
		].contains("a resource has one owner and cannot be cloned")
	)?
	expect_true(
		msgs[1].contains("`gate` is moved here but used again") and msgs[
			1
		].contains("a resource has one owner and cannot be cloned")
	)?
}

test "var parameter cannot be moved out" {
	src := """
		type Gate {
			name String
		}

		fn move Gate.close() Void! {
			return ok()
		}

		fn shut(var gate Gate) Void! {
			return gate.close()
		}

		fn rewrap(var xs List[Int]) Void {
			old := xs
			xs = [old.length()]
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains(
			"cannot move `gate` out of the function: the caller keeps ownership of a var parameter and closes it; a resource cannot be cloned, so change it in place"
		)
	)?
	expect_true(
		msgs[1].contains(
			"cannot move `xs` out of the function: the caller keeps ownership of a var parameter; return `xs.clone()` or change the value in place"
		)
	)?
}

test "closing a plain resource parameter requires move" {
	src := """
		type Res {
			id Int
		}

		fn move Res.close() Void! {
			print(f"close {self.id}")
		}

		fn consume(res Res) Void! {
			res.close()?
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains(
			"cannot pass `res` as a `move` receiver: it is not declared `move`"
		)
	)?
	expect_true(
		msgs[1].contains(
			"the body keeps `res`, so the signature must say so: write `move res Type`, or keep `.clone()` of it"
		)
	)?
}

test "function parameter move and hold signature rules" {
	src := """
		fn bad_identity(f fn() Int) fn() Int {
			return f
		}

		fn bad_wrap(f fn() Int) fn() Int {
			return () => f()
		}

		fn bad_hold(hold f fn() Int) Int {
			return f()
		}

		fn good_identity(move f fn() Int) fn() Int {
			return f
		}

		fn good_sync(f fn() Int) Int {
			g := f
			return g()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 3)?
	expect_true(
		msgs[0].contains(
			"the body keeps `f`, so the signature must say so: write `move f fn(...) Type`"
		)
	)?
	expect_true(
		msgs[1].contains(
			"the body keeps `f`, so the signature must say so: write `move f fn(...) Type`"
		)
	)?
	expect_true(
		msgs[2].contains(
			"`&fn` does not exist, so `f` takes no `hold`; write `f fn(...) Type` (or `move` if the body keeps it)"
		)
	)?
}

test "escaping var entry views are rejected" {
	src := """
		type Box {
			name String
		}

		fn bad_return_var_entry() Box {
			var xs = [Box(name: "hello")]
			var b = xs[0]
			return b
		}

		fn bad_list_var_entry() List[Box] {
			var xs = [Box(name: "hello")]
			var b = xs[0]
			return [b]
		}

		fn bad_closure_var_entry() fn() String {
			var xs = [Box(name: "hello")]
			var b = xs[0]
			return fn() String {
				return b.name.clone()
			}
		}

		fn bad_return_if_var_probe() Box {
			var xs = [Box(name: "hello")]
			if var b = xs[0]? {
				return b
			}
			return Box(name: "none")
		}

		fn bad_closure_if_var_probe() fn() String {
			var xs = [Box(name: "hello")]
			if var b = xs[0]? {
				return fn() String {
					return b.name.clone()
				}
			}
			return fn() String {
				return "none"
			}
		}

		fn bad_return_if_var_map_get() Box {
			var m = {"k": Box(name: "hello")}
			if var b = m.get("k") {
				return b
			}
			return Box(name: "none")
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 4)?
	expect_true(msgs[0].contains("`b` is a view of another value, not an owner"))?
	expect_true(msgs[1].contains("captures `b`, which is borrowed, not owned"))?
	expect_true(msgs[2].contains("captures `b`, which is borrowed, not owned"))?
	expect_true(msgs[3].contains("`b` is a view of another value, not an owner"))?
}

test "string and bytes view aliasing, assignment, store, and return" {
	src := """
		type Label {
			name String
		}

		fn view_source_changed() Int {
			var text = "hello world"
			word := text.view(0, 5)
			text = "other"
			return word.length()
		}

		fn view_assigned() Int {
			var label = Label("  hello  ")
			var text = "  world  "
			label.name = label.name.trim()
			text = text.trim()
			return label.name.length() + text.length()
		}

		fn view_stored() Int {
			text := "hello world"
			var words = List[String]()
			words.append(text.view(0, 5))
			return words.length()
		}

		fn return_view() String {
			text := "hello world"
			return text.view(1, 5)
		}

		fn return_temp_view(source String) String {
			for line in source.lines() {
				if line.starts_with("//") {
					return line.slice(2, line.length()).trim()
				}
			}
			return ""
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 6)?
	expect_true(msgs[0].contains("cannot reassign `text` while `word` borrows it"))?
	expect_true(
		msgs[1].contains(
			"`trim` borrows `label.name`, which this position would keep"
		)
	)?
	expect_true(
		msgs[2].contains(
			"`trim` borrows `text`, which this position would keep"
		)
	)?
	expect_true(
		msgs[3].contains(
			"`view` borrows `text`, which this position would keep"
		)
	)?
	expect_true(
		msgs[4].contains(
			"cannot return a view of `text`: a returned `String` is owned and a view only borrows `text`"
		)
	)?
	expect_true(
		msgs[5].contains(
			"`line.slice(..).trim(..)` borrows a temporary value that is gone when this function returns"
		)
	)?
}

test "loop cannot mutate or reassign iterated list" {
	src := """
		fn grow() Int {
			var xs = ["a", "b"]
			for x in xs {
				xs.append(x.clone())
			}
			return xs.length()
		}

		fn replace() Void {
			var xs = ["aa", "bb"]
			for x in xs {
				xs = ["z"]
				print(x)
			}
		}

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
	expect_equal(msgs.length(), 3)?
	expect_true(msgs[0].contains("cannot change `xs` while the loop at"))?
	expect_true(msgs[1].contains("cannot reassign `xs` while the loop at"))?
	expect_true(msgs[2].contains("cannot change `xs` while the loop at"))?
}

test "var cannot take borrowed param or view and rejects ref assignment" {
	src := """
		fn r(hold s String) &String {
			return s
		}

		fn take_param(ps List[String]) Void {
			var mine = ps
			mine.append("x")
		}

		fn take_view() Void {
			xs := ["a", "b"]
			v := xs[0]
			var mine = v
			print(mine)
		}

		fn assign_ref() Void {
			base := "base"
			var x = "own"
			x = r(base)
			print(x)
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 3)?
	expect_true(msgs[0].contains("`var mine` cannot take `ps`: the caller keeps it"))?
	expect_true(msgs[1].contains("`var mine` cannot take `v`: it is borrowed"))?
	expect_true(
		msgs[2].contains(
			"`r` returns a reference into `base`, which this position would keep"
		)
	)?
}

test "a copyable scalar read from a map owns its value" {
	src := """
		fn bump(var counts Map[String, Int], key String) String {
			slot := counts.get(key) or 0
			counts[key.clone()] = slot + 1
			return f"{key}_{slot}"
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 0)?
}
