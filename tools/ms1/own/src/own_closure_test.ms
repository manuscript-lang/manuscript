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

test "escaping mutating method value is rejected" {
	src := """
		type Counter {
			n Int
		}

		fn var Counter.inc() Int {
			self.n += 1
			return self.n
		}

		fn bad_native() fn() String? {
			var xs = ["hello"]
			return xs.pop
		}

		fn bad_user() fn() Int {
			var c = Counter(0)
			return c.inc
		}

		fn bad_via_binding() fn() String? {
			var xs = ["hello"]
			f := xs.pop
			return f
		}

		fn bad_in_list() List[fn() String?] {
			var xs = ["hello"]
			return [xs.pop]
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 4)?
	expect_true(msgs[0].contains("this method value changes `xs`"))?
	expect_true(msgs[1].contains("this method value changes `c`"))?
	expect_true(msgs[2].contains("this method value changes `xs`"))?
	expect_true(msgs[3].contains("this method value changes `xs`"))?
}

test "escaping bound method value moves its receiver" {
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

		fn bad_uaf() fn() &String? {
			xs := ["alpha"]
			f := xs.first
			print(xs.length())
			return f
		}

		fn bad_iface_uaf() fn() String {
			g Greeter := Person(name: "world")
			f := g.greet
			print(g.greet())
			return f
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(msgs[0].contains("`xs` is moved here but used again"))?
	expect_true(msgs[1].contains("`g` is moved here but used again"))?
}

test "closure binding borrows its captures including scalars" {
	src := """
		fn count_after_append() Int {
			var xs = [1, 2, 3]
			size := () => xs.length()
			xs.append(4)
			return size()
		}

		fn read_after_assign() Int {
			var n = 1
			read := () => n
			n = 5
			return read()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains("cannot change `xs` while `size` captures it (closure")
	)?
	expect_true(
		msgs[1].contains(
			"cannot reassign `n` while `read` captures it (closure"
		)
	)?
}

test "calling a mutating closure conflicts with another reading closure" {
	src := """
		fn direct() Void {
			var xs = ["hello"]
			grow := () => {
				xs.append("x")
			}
			size := () => xs.length()
			grow()
			print(f"{size()}")
		}

		fn transitive() Void {
			var xs = ["hello"]
			grow := () => {
				xs.append("x")
			}
			again := () => {
				grow()
			}
			size := () => xs.length()
			again()
			print(f"{size()}")
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains("cannot change `xs` while `size` captures it (closure")
	)?
	expect_true(
		msgs[1].contains("cannot change `xs` while `size` captures it (closure")
	)?
}

test "overlapping closure and bound method call arguments are rejected" {
	src := """
		fn run_with(cb fn() Void, xs List[String]) Void {
			s := xs[0]
			cb()
			print(s)
		}

		fn run_pop(cb fn() String?, xs List[String]) Void {
			s := xs[0]
			void cb()
			print(s)
		}

		fn bad_closure_arg() Void {
			var xs = ["hello"]
			cb := fn() Void {
				void xs.pop()
			}
			run_with(cb, xs)
		}

		fn bad_bound_method_arg() Void {
			var xs = ["hello"]
			run_pop(xs.pop, xs)
		}

		fn bad_bound_method_alias() Void {
			var xs = ["hello"]
			f := xs.pop
			run_pop(f, xs)
		}

		fn bad_call_closure_with_captured() Void {
			var xs = ["hello"]
			cb := fn(other List[String]) Void {
				s := other[0]
				void xs.pop()
				print(s)
			}
			cb(xs)
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 4)?
	expect_true(
		msgs[0].contains(
			"argument `cb` of `run_with` is moved or changed in place but overlaps argument `xs`"
		)
	)?
	expect_true(
		msgs[1].contains(
			"argument `xs.pop` of `run_pop` is moved or changed in place but overlaps argument `xs`"
		)
	)?
	expect_true(
		msgs[2].contains(
			"argument `f` of `run_pop` is moved or changed in place but overlaps argument `xs`"
		)
	)?
	expect_true(
		msgs[3].contains(
			"the called value `cb` of `cb` is moved or changed in place but overlaps argument `xs`"
		)
	)?
}

test "bound method receiver mutated inside callback closure is rejected" {
	src := """
		type Bag {
			items Map[String, Int]
		}

		fn Bag.any(cb fn(String, Int) Bool) Bool {
			return cb("a", 1)
		}

		fn main() Int {
			var values = Bag(items: {"b": 2, "a": 1})
			var seen List[String] = []
			any_of := values.any
			found := any_of(
				(key, value) => {
					seen.append(key)
					values.items.remove("a")
					return value == 1
				}
			)
			if found { return 1 }
			return 0
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains(
			"cannot change `values` while `any_of` borrows it (method value"
		)
	)?
	expect_true(
		msgs[1].contains(
			"cannot change `values` while `any_of` borrows it (method value"
		)
	)?
}

test "promise reads its captures and rejects capture mutations" {
	src := """
		type Promise[U] {
			id Int
		}

		fn promise[U](entry fn() U!) Promise[U] {
			return Promise[U](id: 1)
		}

		fn Promise[U].wait() Int {
			return self.id
		}

		fn changes_inside() Void {
			var xs = ["hello"]
			p := promise(() => {
				xs.append("z")
				return ok(1)
			})
			print(p.wait())
		}

		fn changes_outside() Void {
			var xs = ["hello"]
			p := promise(() => ok(xs[0].length()))
			xs.append("b")
			print(p.wait())
		}

		fn later() fn() Promise[Int] {
			xs := [1, 2, 3]
			return () => promise(() => ok(xs.length()))
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 3)?
	expect_true(msgs[0].contains("this closure is kept by the runtime (a promise)"))?
	expect_true(msgs[1].contains("cannot change `xs` while `p` captures it (closure"))?
	expect_true(
		msgs[2].contains(
			"this closure outlives the statement but captures `xs`, which is borrowed, not owned"
		)
	)?
}

test "escaping closure capturing stale var is rejected" {
	src := """
		fn make() fn(Int) Int {
			var offset = 1
			factory := fn() fn(Int) Int {
				return inner => {
					return inner + offset
				}
			}
			nested := factory()
			offset = 100
			return nested
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"this closure outlives the statement but captures the `var` `offset`"
		)
	)?
}

test "escaping closure capturing borrowed local view is rejected" {
	src := """
		fn closure_captures_local_view() fn() Int {
			xs := ["hello"]
			v := xs.first()
			if v != null {
				return () => v.length()
			}
			return () => 0
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"this closure outlives the statement but captures `v`, which is borrowed, not owned"
		)
	)?
}

test "scoped promise with default args may capture borrowed params while returned promise rejects" {
	src := """
		type Promise[T] {
			id Int
		}

		fn promise_opts[U](entry fn() U!, tag Int = 0) Promise[U] {
			void entry
			void tag
			return Promise[U](id: 0)
		}

		fn scoped(results String) Int {
			p := promise_opts(() => ok(results.length()), tag: 1)
			return p.id
		}

		fn escaping(results String) Promise[Int] {
			return promise_opts(() => ok(results.length()), tag: 1)
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"this closure outlives the statement but captures `results`, which is borrowed, not owned"
		)
	)?
}
