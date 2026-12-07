// Checker tests for generic enums, receivers, and method values.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	check_project_hir from "./check_project.ms",
	HK_FN_VALUE, HK_LOCAL_DEF from "./hir.ms",
	type_show from "./type_show.ms",
	TY_ERROR, TY_INT, TY_STRING from "./types.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

test "generic struct instances record base id and type args for function inference" {
	src := """
		type Box[T] {
			value T
		}

		fn unwrap[T](b Box[T]) T => b.value

		fn main() Int {
			b := Box(value: "hello")
			s := unwrap(b)
			return s.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	// Verify Box[String] records generic_base == Box and type_args == [TY_STRING].
	box_inst := hir.structs.find(st => st.generic_base != null)
	expect_true(box_inst != null)?
	if box_inst != null {
		expect_equal(box_inst.type_args, [TY_STRING])?
	}

	// Verify unwrap was instantiated with T = String (not uninstantiated base).
	mono_unwrap := hir.funcs.find(f => f.name.contains("unwrap__M"))
	expect_true(mono_unwrap != null)?
	if mono_unwrap != null {
		expect_equal(mono_unwrap.ret_type, TY_STRING)?
	}
}

test "real Error record and typed Result[T, E] preserve error types" {
	src := """
		fn fail_default() Int! {
			return error(Error("boom", kind: "ENOENT"))
		}

		fn fail_custom() Result[Int, String] {
			return error("custom")
		}

		fn fail_shorthand() Int!String {
			return error("short")
		}

		fn read_err() String {
			r := fail_default()
			match r {
				ok(n) => return f"{n}"
				error(e) => return e.message
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
	expect_true(hir.error_struct_ty != 0)?

	fd := hir.funcs.find(f => f.name == "fail_default")
	fc := hir.funcs.find(f => f.name == "fail_custom")
	fs := hir.funcs.find(f => f.name == "fail_shorthand")
	expect_true(fd != null and fc != null and fs != null)?

	if fd != null and fc != null and fs != null {
		expect_equal(type_show(hir, fd.ret_type), "Int!")?
		expect_equal(type_show(hir, fc.ret_type), "Result[Int, String]")?
		expect_equal(type_show(hir, fs.ret_type), "Result[Int, String]")?
	}
}

test "checks List.join on non-String, chunks/windows, truncate/drain bounds, and Float.abs/sign" {
	src := """
		fn demo() String {
			nums := [1, 2, 3, 4]
			joined := nums.join("-")
			ch := nums.chunks(2)
			win := nums.windows(2)
			var mut = [1, 2, 3]
			mut.truncate(2)
			drained := mut.drain(0, 1)
			x := -0.0
			a := x.abs()
			s := x.sign()
			return f"{joined}:{ch.length()}:{win.length()}:{drained.length()}:{a}:{s}"
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
	expect_true(hir.funcs.any(f => f.name == "msrt_panic"))?
}

test "checks Bytes negative indexing, Map index fault, BytesBuilder.set, and Result.get fault" {
	src := """
		fn demo(r Int!) UInt8 {
			b := "abc".to_bytes()
			last := b[-1]
			m := {1: 10}
			v := m[1]
			var out = BytesBuilder()
			out.append(1)
			out.set(0, 9)
			n := r.get()
			return if n + v > 0 { last } else { 0 }
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
	expect_true(hir.funcs.any(f => f.name == "msrt_panic"))?
}

test "generic record constructor infers through nested type shapes and checks arguments once" {
	src := """
		type Bag[T] {
			items List[T]
			mapper fn(Int) Int
		}

		fn demo() Int {
			b := Bag([1, 2, 3], x => x + 1)
			return b.items.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
	expect_equal(hir.funcs.length(), 2)?
}

test "a Never call ends fallthrough in a value-returning function" {
	src := """
		extern fn die() Never

		fn ok_never(flag Bool) Int {
			if flag {
				return 1
			}
			die()
		}

		fn still_bad(flag Bool) Int {
			if flag {
				return 1
			}
		}
	"""
	hir := check_ast(parse(0, src))
	msgs := hir.diags.map(d => d.message.clone())
	expect_equal(msgs.length(), 1)?
	expect_true(msgs[0].contains("reachable fallthrough in function returning Int"))?
}

test "checks match exhaustiveness on nullable, Result, Bool, Int, and interfaces" {
	src := """
		interface Drawable {
			fn draw() Int
		}

		fn opt_miss(x Int?) Int {
			match x {
				null => return 0
			}
			return 1
		}

		fn res_miss(r Int!) Int {
			match r {
				ok(n) => return n
			}
			return 0
		}

		fn bool_miss(b Bool) Int {
			match b {
				true => return 1
			}
			return 0
		}

		fn int_miss(n Int) Int {
			match n {
				1 => return 1
			}
			return 0
		}

		fn bool_ok(b Bool) Int {
			match b {
				true => return 1
				false => return 0
			}
		}
	"""
	hir := check_ast(parse(0, src))
	msgs := hir.diags.map(d => d.message.clone())
	expect_equal(msgs.length(), 4)?
	expect_true(msgs[0].contains("missing cases: some"))?
	expect_true(msgs[1].contains("missing cases: error"))?
	expect_true(msgs[2].contains("non-exhaustive match on Bool"))?
	expect_true(msgs[3].contains("non-exhaustive match on Int"))?
}

// A function used as a value is a node of its own; the checker makes no wrapper.
test "a function used as a value is one node and no extra function" {
	src := """
		fn double(x Int) Int => x * 2
		fn apply(f fn(Int) Int, x Int) Int => f(x)
		fn main() Int => apply(double, 3) + apply(double, 4)
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.funcs.length(), 3)?

	nodes := (1..hir.tags.length()).filter(n => hir.tags[n] == HK_FN_VALUE)
	expect_equal(nodes.length(), 2)?
	expect_equal(hir.funcs[hir.a[nodes[0]].to_int()].name, "double")?
}

test "a plain argument binds the type parameter of an optional parameter" {
	src := """
		fn show[F = Void](label String, extra F? = null) String => label

		fn main() String => show("a", 5)
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a call result that owns a resource and is borrowed gets a closing local" {
	src := """
		type Res {
			n Int
		}

		fn move Res.close() Void {
			void self.n
		}

		fn Res.size() Int => self.n

		fn make() Res => Res(n: 1)

		fn run() Int => make().size()
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	run := hir.funcs.filter(f => f.name == "run")[0]
	expect_true(run.local_names.any(n => n.starts_with("__recv_")))?
	expect_true(hir.scope_closes.length() >= 1)?
}

test "a temporary resource receiver in a block is closed exactly once" {
	src := """
		type Res {
			n Int
		}

		fn move Res.close() Void {
			void self.n
		}

		fn Res.size() Int => self.n

		fn make() Res => Res(n: 1)

		fn run() Void {
			x := make().size()
			void x
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.scope_closes.length(), 1)?
}

test "a lambda parameter with no context is reported at its name" {
	src := """
		fn main() Void {
			f := x => x
			g := fn(a) Int => 1
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 2)?
	expect_equal(hir.diags[0].code, "MS3080")?
	expect_equal(hir.diags[0].span.start.to_int(), src.index_of("x =>") or -1)?
	expect_equal(hir.diags[1].span.start.to_int(), src.index_of("a) Int") or -1)?
}

test "a generic call types its lambdas from the other arguments and the expected result" {
	src := """
		fn apply[T, U](value T, transform fn(T) U) U => transform(value)
		fn maybe[T](value T, transform (fn(T) T)?) T => value
		fn main() Void {
			a := apply(value: 1, transform: x => x + 1)
			b fn(Int) Int := apply(value: 1, transform: x => y => x + y)
			c := maybe(value: 2, transform: x => x * 2)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a Never initializer fits any declared type" {
	src := """
		fn stop() Never => stop()
		fn main() Void {
			_x Int := stop()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a call that leaves type arguments unbound is reported with its lambda parameters" {
	src := """
		fn compose[A, B, C](f fn(A) B, g fn(B) C) fn(A) C => x => g(f(x))
		fn main() Void {
			e := compose(x => x + 1, y => f"{y}")
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 3)?
	expect_true(hir.diags[0].message.starts_with("cannot infer type arguments A, B, C"))?
}

test "a method value takes explicit type arguments" {
	src := """
		type Marker {
			id Int
		}
		fn Marker.generic[T](_value T) Int => self.id
		fn main() Int {
			m := Marker(3)
			g := m.generic[Int]
			return g(1)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a method value of a user generic receiver keeps the receiver's copy" {
	src := """
		type Box[T] {
			value T
		}
		fn Box[T].get() T => self.value
		fn main() Int {
			g := Box(3).get
			return g()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a method written over a receiver pattern serves the instances that fit it" {
	src := """
		type Box[T] {
			value T
		}
		fn Box[fn(Int) T].apply(x Int) T {
			return self.value(x)
		}
		fn render(value Int) String => f"{value}"
		fn main() String {
			return Box(render).apply(3)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a receiver pattern does not serve an instance it does not match" {
	src := """
		type Box[T] {
			value T
		}
		fn Box[fn(Int) T].apply(x Int) T {
			return self.value(x)
		}
		fn main() Int {
			return Box(3).apply(3)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_true(hir.diags.length() >= 1)?
}

test "a nullable pattern reads a nullable's value and its null" {
	src := """
		fn f(o Int?) Int {
			match o {
				n => return n
				null => return 0
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a qualified arm over a nullable says a nullable has no qualified cases" {
	src := """
		fn f(o Int?) Int {
			match o {
				Optional.some(n) => return n
				Optional.null => return 0
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 2)?
	expect_true(hir.diags[0].message.contains("a nullable has no qualified cases"))?
	expect_true(hir.diags[1].message.contains("a nullable has no qualified cases"))?
}

test "a qualified arm over a nullable that binds nothing reports only the qualifier" {
	src := """
		fn f(o Int?) Int {
			match o {
				Optional.some(_) => return 1
				null => return 0
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 1)?
}

test "two instances of a generic enum are different types" {
	src := """
		enum Opt[T] {
			Has(v T)
			None
		}
		fn show(o Opt[String]) Int {
			return match o {
				Opt.Has(v) => v.length()
				Opt.None => 0
			}
		}
		fn main() Int {
			return show(Opt.Has(3))
		}
	"""
	hir := check_ast(parse(0, src))
	expect_true(hir.diags.length() >= 1)?
}

test "a generic enum case that nothing fixes reports its missing type arguments" {
	src := """
		enum Opt[T] {
			Has(v T)
			None
		}
		fn main() Int {
			x := Opt.None
			return 0
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 1)?
}

test "a map literal takes the value type it is written for" {
	src := """
		export fn main() Int {
			m Map[String, Int?] := {"a": 1, "b": null}
			l List[Int?] := [1, null]
			return l.length() + m.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "a pattern that names another instance of the matched enum is reported" {
	src := """
		enum Choice[T] {
			Found(value T)
			Missing
		}
		fn f(c Choice[Int]) Int {
			match c {
				Choice[String].Found(v) => return 1
				Choice[String].Missing => return 0
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 2)?
}

test "an if whose branches are an unfixed case and an instance takes the instance" {
	src := """
		enum Opt[T] {
			Has(v T)
			None
		}
		fn main() Int {
			x := if true { Opt.None } else { Opt.Has(1) }
			return match x {
				Opt.Has(v) => v
				Opt.None => 0
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "a case written with its type arguments names the instance" {
	src := """
		enum Opt[T] {
			Has(v T)
			None
		}
		fn show(o Opt[String]) Int => 0
		fn main() Int {
			return show(Opt[Int].None)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_true(hir.diags.length() >= 1)?
}

test "a local binding nothing reads is reported" {
	src := """
		fn lap(x Int) Int => x + 1

		fn f(flag Bool) Int {
			unused := [1, 2]
			_ignored := 3
			read := 4
			var fed = 0
			fed = lap(fed)
			if flag {
				return read
			}
			return 0
		}
	"""
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "a.ms",
				source: src.clone(),
				ast: parse(0, src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			)
		],
		topo_order: [0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	msgs := hir.diags.map(d => d.message.clone())
	expect_equal(msgs.length(), 2)?
	expect_true(msgs[0].starts_with("local binding unused is never read; remove it"))?
	expect_true(
		msgs[1].starts_with(
			"local binding fed is never read: it is only read to compute its own next value"
		)
	)?
}

test "a null with no target, and a callback of the wrong shape, leave a type unknown" {
	src := """
		fn source(value Int) String => "text"

		fn apply[T](callback fn(T) Int) Void => return

		fn g[T](x T) Int => 0

		fn f() Void {
			x := null
			apply(source)
			void g()
		}
	"""
	hir := check_ast(parse(0, src))
	msgs := hir.diags.map(d => d.message.clone())
	expect_equal(msgs.length(), 3)?
	expect_true(msgs[0].starts_with("cannot infer the type of null"))?
	expect_true(msgs[1].starts_with("cannot infer type argument T for apply"))?
	expect_true(msgs[2].starts_with("cannot infer type argument T for g"))?
}

test "a binding in an inner block that reuses an outer name is reported" {
	src := """
		fn f(x Int, ys List[Int], zs List[Int]) Int {
			if x > 0 {
				x := 2
				return x
			}
			for zs in ys {
				return zs
			}
			for y in ys {
				return y
			}
			for y in ys {
				return y
			}
			return 0
		}
	"""
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "a.ms",
				source: src.clone(),
				ast: parse(0, src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			)
		],
		topo_order: [0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	msgs := hir.diags.map(d => d.message.clone())
	expect_equal(msgs.length(), 2)?
	expect_true(msgs[0].starts_with("binding x shadows an outer binding"))?
	expect_true(msgs[1].starts_with("binding zs shadows an outer binding"))?
}

test "a BytesBuilder is its own type, named as such in a mismatch" {
	hir := check_ast(parse(0, """
		fn demo() Int {
			var out = BytesBuilder()
			n Int := out
			return n
		}
	"""))
	expect_equal(hir.diags.length(), 1)?
	expect_true(hir.diags[0].message.contains("BytesBuilder"))?
}

test "BytesBuilder.build() returns Bytes" {
	hir := check_ast(parse(0, """
		fn demo() Int {
			var out = BytesBuilder()
			out.append(1)
			built := out.build()
			n Int := built
			return n
		}
	"""))
	expect_equal(hir.diags.length(), 1)?
	expect_true(hir.diags[0].message.contains("found Bytes"))?
	expect_true(not hir.diags[0].message.contains("BytesBuilder"))?
}

test "generic struct methods with own type parameters are not checked unbound" {
	src := """
		type Box[T] {
			value T
		}

		fn Box[T].fold[U](init U, f fn(U, T) U) U {
			acc := f(init, self.value)
			return acc
		}

		fn main() Int {
			b := Box(value: 5)
			return b.fold(10, fn(a, x Int) Int => a + x)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	var saw_int_local = false

	for id in 1..hir.tags.length() {
		if hir.tags[id] != HK_LOCAL_DEF { continue }

		ty := hir.tys[hir.b[id].to_int()]
		expect_true(ty != TY_ERROR)?
		if ty == TY_INT { saw_int_local = true }
	}

	expect_true(saw_int_local)?

	// Project-mode checking (used by LSP hover) must likewise produce no <error>
	// locals.
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "a.ms",
				source: src.clone(),
				ast: parse(0, src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			)
		],
		topo_order: [0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	phir := check_project_hir(graph)
	expect_equal(phir.diags.map(d => d.message.clone()), [])?

	var saw_proj_int = false

	for id in 1..phir.tags.length() {
		if phir.tags[id] != HK_LOCAL_DEF { continue }

		ty := phir.tys[phir.b[id].to_int()]
		expect_true(ty != TY_ERROR)?
		if ty == TY_INT { saw_proj_int = true }
	}

	expect_true(saw_proj_int)?
}
