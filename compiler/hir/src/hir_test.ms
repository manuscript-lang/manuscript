// ms: allow_effect std.fs.read

import (
	exists from "@std/os/fs.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	check_project_hir from "./check_project.ms",
	HIR_NONE,
	HK_CALL,
	HK_FN_VALUE,
	HK_LIST_LIT,
	PURITY_PARTIAL,
	PURITY_TOTAL from "./hir.ms",
	attach_message_fixes, single_suggestion from "./message_fixes.ms",
	order_diagnostics from "./order.ms",
	suggest_closest, suggest_list from "./suggest.ms",
	type_show from "./type_show.ms",
	TY_ANY,
	TY_BYTES,
	TY_INT,
	TY_NEVER,
	TY_STRING,
	TY_UINT8,
	type_pool_new from "./types.ms",
	check_workspace from "./workspace.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

test "checks valid program and tracks purity in ModuleSummary" {
	src := """
		export fn id(x Int) Int => x
		export fn add(a Int, b Int) Int => a + b
		fn main() Int => add(id(10), 32)
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.funcs.length(), 3)?
	expect_equal(hir.summary.exports.length(), 2)?
	expect_true(hir.summary.exports[0].purity == PURITY_TOTAL)?
	expect_true(hir.summary.exports[1].purity == PURITY_PARTIAL)?
}

test "rejects mutation of immutable binding and type mismatch" {
	src := """
		fn bad() Int {
			x := 1
			x = 2
			return true
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 2)?
}

test "checks the capacity hint of a collection constructor" {
	good := check_ast(
		parse(
			0,
			"fn f(n Int) Void {\n\tout := List[Int](reserve: n + 1)\n\tprint(out.length())\n}\n",
		)
	)
	expect_equal(good.diags.length(), 0)?

	bad := check_ast(
		parse(
			0,
			"fn f() Void {\n\tout := List[Int](reserve: \"x\")\n\tprint(out.length())\n}\n",
		)
	)
	expect_equal(bad.diags.length(), 1)?
}

test "a constant takes only constants and a cycle is reported" {
	call := check_ast(parse(0, "fn make() Int => 1\nbig := make()\n"))
	expect_equal(call.diags.length(), 1)?
	expect_true(call.diags[0].message.contains("a constant takes literals"))?

	cycle := check_ast(parse(0, "A Int := B + 1\nB Int := A + 1\n"))
	expect_equal(cycle.diags.length(), 1)?
	expect_true(cycle.diags[0].message.contains("constant A depends on itself"))?

	fine := check_ast(parse(0, "N := 3\nM := N * 2 + 1\nS := [N, M]\nT := \"a\"\n"))
	expect_equal(fine.diags.length(), 0)?
}

test "a function returning a value ends every path with a return" {
	bad := check_ast(parse(0, "fn missing() Int { ... }\n"))
	expect_equal(bad.diags.length(), 1)?
	expect_true(
		bad.diags[0].message.contains(
			"reachable fallthrough in function returning Int"
		)
	)?

	partial := check_ast(parse(0, "fn pick(a Int) Int {\n\tif a > 0 { return 1 }\n}\n"))
	expect_equal(partial.diags.length(), 1)?

	fine := check_ast(
		parse(
			0,
			"fn pick(a Int) Int {\n\tif a > 0 { return 1 } else { return 2 }\n}\nfn spin() Int {\n\twhile true { print(1) }\n}\nfn arms(a Int) Int {\n\tmatch a { \n\t\t1 => return 1\n\t\t_ => return 2\n\t}\n}\n",
		)
	)
	expect_equal(fine.diags.length(), 0)?
}

test "TypePool interns compound types deterministically" {
	var pool = type_pool_new()
	l1 := pool.list(TY_INT)
	l2 := pool.list(TY_INT)
	expect_equal(l1, l2)?
	expect_equal(pool.display(l1), "List[Int]")?

	opt := pool.opt(TY_STRING)
	expect_equal(pool.display(opt), "String?")?
}

test "check_workspace validates cross-module exports and body rules" {
	a_src := """
		export fn helper() Int => 1
		fn secret() Int => 2
	"""
	b_src := """
		import helper, secret from "./a.ms"
		fn main() Int {
			x := helper()
			x = 3
			break
			return x
		}
	"""
	var spec_map = Map[String, UInt32]()
	spec_map.add("./a.ms", 0)

	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "a.ms",
				source: a_src.clone(),
				ast: parse(0, a_src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			),
			Module(
				id: 1,
				path: "b.ms",
				source: b_src.clone(),
				ast: parse(1, b_src),
				deps: [0],
				spec_to_dep: spec_map,
				is_stdlib: false,
			),
		],
		topo_order: [0, 1],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	rep := check_workspace(graph)?
	expect_equal(rep.module_count, 2)?
	expect_equal(rep.diags.length(), 3)?
}

test "check_project_hir merges multi-module structs, methods, consts, and fns" {
	math_src := """
		export SCALE Int := 10
		export type Vec2 {
			x Int
			y Int
		}
		fn Vec2.dot(other Vec2) Int => self.x * other.x + self.y * other.y
	"""
	main_src := """
		import SCALE, Vec2 from "./math.ms"
		fn main() Int {
			a := Vec2(3, 4)
			b := Vec2(5, 6)
			return a.dot(b) + SCALE
		}
	"""
	var spec_map = Map[String, UInt32]()
	spec_map.add("./math.ms", 0)

	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "math.ms",
				source: math_src.clone(),
				ast: parse(0, math_src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			),
			Module(
				id: 1,
				path: "main.ms",
				source: main_src.clone(),
				ast: parse(1, main_src),
				deps: [0],
				spec_to_dep: spec_map,
				is_stdlib: false,
			),
		],
		topo_order: [0, 1],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.structs.length(), 1)?
	expect_equal(hir.funcs.filter(f => not f.synthetic).length(), 2)?
}

test "marks stdlib schema data types and repr word counts without comment scraping" {
	src := """
		export extern type Decimal

		export extern type Handle
	"""
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "dec.ms",
				source: src.clone(),
				ast: parse(0, src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: true,
			)
		],
		topo_order: [0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	expect_equal(hir.structs.length(), 2)?
	expect_true(hir.structs[0].is_data)?
	expect_equal(hir.structs[0].field_names.length(), 3)?
	expect_true(not hir.structs[1].is_data)?
}

test "checks var receivers, var params, named args, and defaults" {
	src := """
		type Counter {
			value Int = 10
			step Int = 2
		}
		fn var Counter.tick(mult Int = 1) Void {
			self.value = self.value + self.step * mult
		}
		fn bump(var n Int, by Int = 5) Void {
			n = n + by
		}
		fn main() Int {
			var c = Counter(step: 4)
			c.tick(mult: 2)
			var x = 1
			bump(x)
			return c.value + x
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_true(hir.funcs[0].param_is_var[0])?
	expect_true(hir.funcs[1].param_is_var[0])?

	bad := """
		fn bump(var n Int) Void { n = n + 1 }
		fn main() Void {
			x := 1
			bump(x)
		}
	"""
	bad_hir := check_ast(parse(0, bad))
	expect_true(bad_hir.diags.length() > 0)?
}

test "checks multi-width scalars, casts, nullable, or, and flow narrowing" {
	src := """
		type Box {
			v UInt32
			tag UInt8 = 3
		}
		fn unwrap_or_zero(x Int?) Int {
			if x == null { return 0 }
			return x + 1
		}
		fn main() Int {
			var n UInt32 = 10
			n = n + 2
			b := Box(v: n)
			var opt Int? = null
			a := opt or 5
			if opt != null { return opt }
			return b.v.to_int() + b.tag.to_int() + a + unwrap_or_zero(opt)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks enums, match destructuring, Result T!, ok/error, and ?" {
	src := """
		enum Shape {
			Circle(r Int)
			Rect(w Int, h Int)
			Empty
		}
		fn area(s Shape) Int {
			return match s {
				Shape.Circle(r) => r * r * 3
				Shape.Rect(w, h) => w * h
				Shape.Empty => 0
			}
		}
		fn safe_div(a, b Int) Int! {
			if b == 0 { return error("zero") }
			return a / b
		}
		fn chain(a, b Int) Int! {
			q := safe_div(a, b)?
			return ok(q + 1)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.enums.length(), 1)?
	expect_equal(hir.funcs.length(), 3)?
}

test "checks String ops, f-strings, List[T], indexing, pop, and for-in-list" {
	src := """
		fn sum_list(xs List[Int]) Int {
			var acc = 0
			for x in xs { acc = acc + x }
			return acc
		}
		fn main() Int {
			s := "hi" + "!"
			if s == "hi!" and s.contains("hi") {
				var xs = [1, 2, 3]
				xs.append(4)
				xs[0] = 10
				p := xs.pop() or 0
				msg := f"sum={sum_list(xs)} p={p}"
				print(msg)
			}
			return 0
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.list_elems.length(), 1)?
}

test "checks Map[K, V], Bytes (view_bytes), and List join/clone/append_all" {
	src := """
		fn main() Int {
			var m = Map[String, UInt32]()
			m.add("a", 10)
			m["b"] = 20
			v := m.get("a") or 0
			var parts = ["x", "y"]
			var copy = parts.clone()
			copy.append_all(["z"])
			joined := copy.join("-")
			bs := joined.view_bytes()
			if m.contains("b") and bs.length() > 0 {
				return v.to_int() + bs.get(0).to_int()
			}
			return 0
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.map_keys.length(), 1)?
	expect_equal(hir.map_vals.length(), 1)?
}

test "checks List.map/filter, Range.map, nested lvalues, String split/replace/trim, Int.to_uint32" {
	src := """
		type Block {
			nums List[Int]
			tag Int
		}
		type State {
			blocks List[Block]
			lookup Map[String, UInt32]
		}
		fn var State.push(idx, v Int) Void {
			self.blocks[idx].nums.append(v)
			self.blocks[idx].tag = v
			self.lookup.add("last", v.to_uint32() or 0)
		}
		fn main() Int {
			var s = State([Block([], 0)], Map[String, UInt32]())
			s.push(0, 7)
			xs := [1, 2, 3, 4]
			doubled := xs.map(x => x * 2)
			big := doubled.filter(x => x > 4)
			labels := (0..3).map(i => f"v{i}")
			parts := " a_b , c_d ".trim().replace("_", "").split(",")
			return big.length() + labels.length() + parts.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "monomorphizes generic structs, interfaces, and functions" {
	src := """
		interface Boxed[T] {
			fn get() T
		}
		type Wrapper[T] {
			inner Boxed[T]
		}
		fn Wrapper[T].read() T => self.inner.get()
		type IntVal {
			n Int = 42
		}
		fn IntVal.get() Int => self.n
		fn id[T](x T) T => x
		fn main() Int {
			w := Wrapper[Int](IntVal())
			return id[Int](w.read())
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks floats, string ordering, primitive to_string, and map literals" {
	src := """
		fn main() Int {
			x := 1.5 + 2.25
			y Float32 := 0.5
			ok := x > 3.0 and "a" < "b" and y < 1.0
			s := f"{x} {ok} {42.to_string()} {ok.to_string()} {x.to_string()}"
			m := {"a": 1, "b": 2}
			empty Map[String, Int] := {}
			return m.length() + empty.length() + s.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks destructuring bindings, loops, and map index compound assignment" {
	src := """
		type Pair {
			a Int
			b Int
		}
		fn main() Int {
			p := Pair(10, 20)
			{a: x, b: y} := p
			var [u, v] = [1, 2]
			u += v
			var sum = x + y + u
			for {a, b} in [Pair(3, 4)] {
				sum += a + b
			}
			var m = {"k": 5}
			m["k"] += 2
			return sum + m["k"]
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks first-class closures, captures, and indirect calls" {
	src := """
		fn apply(x Int, f fn(Int) Int) Int => f(x)
		fn double(n Int) Int => n * 2
		fn main() Int {
			base := 10
			add := fn(a, b Int) Int { return a + b + base }
			inc fn(Int) Int := x => x + 1
			r1 := add(1, 2)
			r2 := apply(5, inc)
			r3 := apply(4, double)
			r4 := apply(3, y => y + base)
			return r1 + r2 + r3 + r4
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks RAII resource close, string runtime methods, and numeric casts" {
	src := """
		type Handle {
			id Int
		}
		fn var Handle.close() Void {
			x := self.id
			_ = x
		}
		fn main() Int {
			h := Handle(1)
			s := " hi ".trim_start().trim_end().upper()
			cs := s.chars()
			sv := s.scalar_values()
			a := (-5).abs() + (-3).sign() + 2.compare(5)
			f := a.to_float().abs()
			return cs.length() + sv.length() + (f.truncate_to_int() or 0)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks list collection methods, string helpers, f-string lists, and move receivers" {
	src := """
		type Guard {
			active Bool
		}
		fn move Guard.close() Void {
			self.active = false
		}
		fn main() Int {
			g := Guard(true)
			xs := [3, 1, 2].take(3).drop(0).reversed().concat([4])
			ys := xs.sorted((a, b) => a.compare(b)).distinct()
			has := ys.contains(2)
			s := "AbC".lower().reverse()
			cmp := s.compare("cba")
			out := f"{ys} {has} {s.scalar_length()} {cmp}"
			return out.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "sorts a list held in a field, and a local, with a comparator" {
	src := """
		type Box {
			items List[Int]
		}
		fn order(a, b Int) Int => b - a
		fn main() Void {
			var b = Box(items: [3, 1, 2])
			b.items.sort(order)
			var l = [5, 4, 9]
			l.sort((x, y) => x - y)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "registers extern types, forward list consts, and emits resolution phase for unknown types" {
	src := """
		extern type Decimal
		extern fn make_dec() Decimal

		fn use_forward(d Decimal) Int {
			return TABLE[0] + TABLE[1]
		}

		TABLE List[Int] := [10, 32]
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	bad := """
		fn broken(x DoesNotExist) AlsoMissing {
			return x
		}
	"""
	bad_hir := check_ast(parse(0, bad))
	expect_true(bad_hir.diags.length() >= 2)?
	expect_equal(bad_hir.diags[0].phase, "resolution")?
	expect_equal(bad_hir.diags[1].phase, "resolution")?
}

test "emits resolution phase and suppresses TY_ERROR cascades" {
	src := """
		fn f() Int {
			x := missing_var.length() + 1
			return x
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].phase, "resolution")?
}

test "orders and deduplicates diagnostics deterministically" {
	var ds = [
		Diagnostic("type", Span(1, 20, 25), "later"),
		Diagnostic("resolution", Span(0, 10, 15), "first"),
		Diagnostic("resolution", Span(0, 10, 15), "first"),
		Diagnostic("type", Span(0, 5, 8), "earliest"),
	]
	order_diagnostics(ds)
	expect_equal(ds.length(), 3)?
	expect_equal(ds[0].message, "earliest")?
	expect_equal(ds[1].message, "first")?
	expect_equal(ds[2].message, "later")?
}

test "attaches message fixes for single did-you-mean suggestions except unknown case" {
	expect_equal(single_suggestion("unknown binding foo; did you mean 'bar'?"), "bar")?
	expect_equal(single_suggestion("unknown binding foo; did you mean 'a' or 'b'?"), "")?

	src := "fn f() Int => foo\n"
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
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
	var ds = [
		Diagnostic(
			"resolution",
			Span(0, 14, 14),
			"unknown binding foo; did you mean 'bar'?",
		),
		Diagnostic(
			"resolution",
			Span(0, 14, 14),
			"unknown case foo; did you mean 'bar'?",
		),
	]
	attach_message_fixes(ds, graph)
	expect_true(ds[0].has_fix)?
	expect_equal(ds[0].fix_replacement, "bar")?
	expect_equal(ds[0].fix_span.start, 14)?
	expect_equal(ds[0].fix_span.end, 17)?
	expect_true(not ds[1].has_fix)?
}

test "rejects mismatched list elements, arrow-lambda bare return, undef lvalue, error-receiver args, and conflicting lambda returns" {
	bad_list := """
		fn f() Void {
			xs List[Int?] := ["bad"]
			_ = xs
		}
	"""
	expect_true(check_ast(parse(0, bad_list)).diags.length() >= 1)?

	bad_arrow := """
		fn f() Void {
			cb := fn() Int => return
			_ = cb
		}
	"""
	expect_true(check_ast(parse(0, bad_arrow)).diags.length() >= 1)?

	bad_lval := """
		fn f() Void {
			undef.x = 1
		}
	"""
	lval_hir := check_ast(parse(0, bad_lval))
	expect_equal(lval_hir.diags.length(), 2)?
	expect_equal(lval_hir.diags[0].phase, "resolution")?
	expect_true(lval_hir.diags[1].message.contains("assignment requires a type field"))?

	bad_margs := """
		fn f() Void {
			_ = undef.foo(also_undef)
		}
	"""
	margs_hir := check_ast(parse(0, bad_margs))
	expect_equal(margs_hir.diags.length(), 2)?
	expect_equal(margs_hir.diags[0].phase, "resolution")?
	expect_equal(margs_hir.diags[1].phase, "resolution")?

	bad_lam := """
		fn f(flag Bool) Void {
			cb := () => {
				if flag { return "a" }
				return 1
			}
			_ = cb
		}
	"""
	expect_true(check_ast(parse(0, bad_lam)).diags.length() >= 1)?
}

test "rejects mismatched default parameter and field values in check_project_hir" {
	src := """
		type Config {
			port Int = "bad"
		}
		fn greet(n Int = "bad") Int => n
	"""
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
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
	expect_equal(hir.diags.length(), 2)?
}

test "rejects unknown field assignment and non-assignable const/fn/enum field targets" {
	src := """
		type Point {
			x Int
		}
		enum Color {
			Red
		}
		C Point := Point(1)
		fn helper() Void {
			return
		}
		fn f() Void {
			var p = Point(1)
			p.missing = 2
			C.x = 2
			helper.x = 1
			Color.x = 1
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 6)?
	expect_true(hir.diags[0].message.contains("a constant takes literals"))?
	expect_equal(hir.diags[1].phase, "resolution")?
	expect_true(
		hir.diags.any(
			d => (d.message.contains("assignment requires a type field"))
		)
	)?
}

test "suggest_closest and suggest_list match C suggest.c behavior" {
	cands := ["count", "counter", "print", "apple"]
	expect_equal(suggest_closest("cont", cands) or "", "count")?
	expect_equal(suggest_closest("xy", cands) or "", "")?
	expect_equal(suggest_list(["b", "a", "b", "c"], 2), "a, b, ...")?
}

// The checkout's `src/stdlib`, found from the test's working directory upward.
fn test_stdlib_root() String {
	var prefix = ""

	for _step in 0..8 {
		root := f"{prefix}src/stdlib"
		if exists(f"{root}/core/intrinsics.ms").get_or(
			false
		) { return root }

		prefix = f"{prefix}../"
	}

	return ""
}

test "reports MS2001 intrinsic/prelude reuse, unknown type, this/None habits, primitive members, and MS2003 redundant prelude import with fix" {
	src := """
		import List from "@std/collections/collections.ms"  // keep
		type Map {
			x Int
		}
		fn Int() Void {
			return
		}
		fn bad(a DoesNotExist) Int {
			_ = 1.zzzz
			_ = this
			return None
		}
	"""
	coll_src := "export type List {\n\tx Int\n}\n"
	var spec_map = Map[String, UInt32]()
	spec_map["@std/collections/collections.ms"] = 1

	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
				source: src.clone(),
				ast: parse(0, src),
				deps: [1],
				spec_to_dep: spec_map,
				is_stdlib: false,
			),
			Module(
				id: 1,
				path: "collections.ms",
				source: coll_src.clone(),
				ast: parse(1, coll_src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: true,
			),
		],
		topo_order: [1, 0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: test_stdlib_root(),
	)
	hir := check_project_hir(graph)
	expect_equal(hir.diags.length(), 7)?
	expect_true(hir.diags[0].message.starts_with("redundant prelude import List;"))?
	expect_true(hir.diags[0].has_fix)?
	expect_equal(hir.diags[0].fix_replacement, "")?
	expect_equal(hir.diags[0].fix_span.end, 51)?
	expect_true(
		hir.diags[1].message.starts_with(
			"declaration Map reuses a prelude name;"
		)
	)?
	expect_true(hir.diags[2].message.starts_with("duplicate or intrinsic name Int;"))?
	expect_true(hir.diags[3].message.starts_with("unknown type DoesNotExist;"))?
	expect_true(
		hir.diags[4].message.contains(
			"unknown or ambiguous member zzzz on Int; available:"
		)
	)?
	expect_true(
		hir.diags[5].message.contains(
			"there is no 'this'; inside a method the receiver is 'self'"
		)
	)?
	expect_true(hir.diags[6].message.starts_with("unknown binding None;"))?
	expect_true(hir.diags[6].has_fix)?
	expect_equal(hir.diags[6].fix_replacement, "null")?
}

test "checks narrowing through closures, or-chains and defaults" {
	src := """
		fn keep(exclude (fn(Int) Bool)?) (fn(Int) Bool)? {
			if exclude != null {
				return fn(x Int) Bool { return exclude(x) }
			}
			return null
		}

		fn both(a, b Int?) Int? {
			if a == null or b == null { return null }
			return a + b
		}

		fn order(a String, b String?) Bool {
			if b == null { return true }
			return a < (b or "")
		}

		fn pairs(f fn(String, String, Bool) Bool) Bool {
			return f("a", "b", true)
		}

		fn main() Int {
			ok := pairs(fn(left, right String, flag Bool) Bool { return flag })
			return if ok { 0 } else { 1 }
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks list mutators on field receivers and Bytes slice results" {
	src := """
		type Box[T] {
			items List[T?] = []
		}

		fn var Box[T].take(at Int) T? {
			return self.items.replace(at, null)
		}

		fn tail(b Bytes) Bytes! {
			return b.slice(1, b.length())
		}

		fn main() Int {
			var box = Box[Int]()
			taken := box.take(0)
			rest := tail("abc".to_bytes())
			return if taken == null or rest.is_error() { 1 } else { 0 }
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "checks a default that names a function of the declaring module in another module" {
	lib_src := """
		fn site() String => "lib"
		export fn tag[T](value T, label String = site()) String => label
		export fn plain(label String = site()) String => label
	"""
	main_src := """
		import plain, tag from "./lib.ms"
		fn main() String {
			a := plain()
			return tag(1) + a
		}
	"""
	var spec_map = Map[String, UInt32]()
	spec_map.add("./lib.ms", 0)

	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "lib.ms",
				source: lib_src.clone(),
				ast: parse(0, lib_src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			),
			Module(
				id: 1,
				path: "main.ms",
				source: main_src.clone(),
				ast: parse(1, main_src),
				deps: [0],
				spec_to_dep: spec_map,
				is_stdlib: false,
			),
		],
		topo_order: [0, 1],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	expect_equal(hir.diags.length(), 0)?
}

test "keeps the body of a lambda in a field default" {
	lib_src := """
		export type Cmd {
			name String
			exec fn(Int) Int! = m => ok(0)
		}
		export fn run(c Cmd) Int {
			return c.exec(3) or 9
		}
	"""
	main_src := """
		import Cmd, run from "./lib.ms"
		fn main() Void {
			print(run(Cmd(name: "a")))
		}
	"""
	var spec_map = Map[String, UInt32]()
	spec_map.add("./lib.ms", 0)

	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "lib.ms",
				source: lib_src.clone(),
				ast: parse(0, lib_src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			),
			Module(
				id: 1,
				path: "main.ms",
				source: main_src.clone(),
				ast: parse(1, main_src),
				deps: [0],
				spec_to_dep: spec_map,
				is_stdlib: false,
			),
		],
		topo_order: [0, 1],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	expect_equal(hir.diags.length(), 0)?

	var lambdas = 0

	for f in hir.funcs {
		if not f.name.starts_with("__lam_") { continue }

		lambdas += 1
		expect_true(f.body != HIR_NONE)?
	}

	expect_equal(lambdas, 1)?
}

test "checks List.index_of as a nullable position" {
	src := """
		fn find(words List[String], word String) Int {
			return words.index_of(word) or -1
		}
		fn main() Int {
			a := [4, 5, 6].index_of(5)
			if a == null { return 1 }
			return find(["x", "y"], "y") + a
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "an if with ok or error beside a result takes that result type" {
	src := """
		fn name() String! { return ok("a") }
		fn run(flag Bool) Int! {
			found := if flag { name() } else { ok("b") }
			other := if flag { name() } else { error(Error("none")) }
			if found.is_error() or other.is_error() { return error(Error("failed")) }
			return ok(found.get().length() + other.get().length())
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
}

test "a call of a Never function has type Never and fits any expected type" {
	src := """
		fn stop(message String) Never {
			while true {
				continue
			}
		}
		fn pick(c Bool) Int {
			return if c { 1 } else { stop("no") }
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	var never_calls = 0
	for n in 1..hir.tags.length() {
		if hir.tags[n] == HK_CALL and hir.tys[n] == TY_NEVER { never_calls += 1 }
	}
	expect_equal(never_calls, 1)?
}

test "a Never arm does not decide the type of a match" {
	src := """
		fn stop(message String) Never {
			while true {
				continue
			}
		}
		fn pick(x Int) Int {
			return match x {
				0 => stop("zero")
				_ => x
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "a call inside an f-string keeps the offset it is written at" {
	src := "fn id(x Int) Int => x\nfn main() String => f\"a{id(1)}\"\n"
	hir := check_ast(parse(0, src))
	calls := (1..hir.tags.length()).filter(n => hir.tags[n] == HK_CALL)
	starts := calls.map(n => hir.spans[n].start)
	at := src.index_of("id(1)") or 0
	expect_equal(starts, [at.to_uint32() or 0])?
}

test "== on a type with its own equals calls it" {
	src := """
		type Point { x Int }
		fn Point.equals(other Point) Bool => true
		type Plain { x Int }
		fn same(a, b Point) Bool => a == b
		fn plain(a, b Plain) Bool => a == b
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	var by_name = Map[String, Int]()

	for f in hir.funcs {
		var calls = 0
		for n in 1..hir.tags.length() {
			if (
				hir.tags[n] == HK_CALL
				and hir.spans[n].start >= f.span.start
				and hir.spans[n].end <= f.span.end
			) {
				calls += 1
			}
		}
		by_name.add(f.name.clone(), calls)
	}

	expect_equal(by_name.get("same"), 1)?
	expect_equal(by_name.get("plain"), 0)?
}

test "an empty list or an error literal in an if branch takes the other branch's type" {
	src := """
		type Info {
			n Int
		}

		fn read(path String) Info! => ok(Info(1))

		fn names(flag Bool, xs List[String]) Int {
			picked := if flag { xs.clone() } else { [] }
			return picked.length()
		}

		fn info(flag Bool) Int {
			found := if flag { read("a") } else { error(Error("none")) }
			return if found.is_ok() { found.get().n } else { 0 }
		}

		fn again(flag Bool, text String) Int {
			found := if flag { read("a") } else { ok(Info(text.length())) }
			return found.get().n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "a list sorts by a key function" {
	src := """
		fn order(names List[String]) List[String] {
			return names.sorted_by_key(n => n.clone())
		}

		fn by_length(names List[String]) List[String] {
			return names.sorted_by_key(n => n.length())
		}

		fn indices() List[Int] {
			return (0..3).sorted_by_key(i => 3 - i)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "an empty list handed to a var parameter takes the parameter's type" {
	src := """
		fn walk(n Int, var path List[String]) Int {
			path.append("x")
			return n + path.length()
		}

		fn run() Int {
			return walk(1, [])
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	run := hir.funcs[1]
	at := run.local_names.index_of("__tmp_var") or -1
	expect_true(at >= 0)?
	expect_true(run.local_types[at] != TY_ANY)?
}

test "only a & result is a borrowed result, not a Result, an Optional or a union" {
	src := """
		fn viewed(hold s String) &String => s
		fn failing() Int! => ok(1)
		fn maybe() Int? => null
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	var borrowed = Map[String, Bool]()
	for f in hir.funcs {
		borrowed.add(f.name.clone(), f.ret_borrow)
	}
	expect_equal(borrowed.get("viewed"), true)?
	expect_equal(borrowed.get("failing"), false)?
	expect_equal(borrowed.get("maybe"), false)?
}

test "a match over an enum names every case or ends in a catch-all" {
	head := "enum S {\n\tA\n\tB\n}\n\n"
	missing := check_ast(
		parse(
			0,
			head
			+ "fn f(s S) Int {\n\tmatch s {\n\t\tA => return 1\n\t}\n\treturn 0\n}\n",
		)
	)
	expect_equal(missing.diags.length(), 1)?
	expect_true(missing.diags[0].message.contains("missing cases: B"))?

	every := check_ast(
		parse(
			0,
			head
			+ "fn f(s S) Int {\n\tmatch s {\n\t\tA => return 1\n\t\tB => return 2\n\t}\n\treturn 0\n}\n",
		)
	)
	expect_equal(every.diags.length(), 0)?

	fallback := check_ast(
		parse(
			0,
			head
			+ "fn f(s S) Int {\n\tmatch s {\n\t\tA => return 1\n\t\t_ => return 2\n\t}\n\treturn 0\n}\n",
		)
	)
	expect_equal(fallback.diags.length(), 0)?
}

test "a generic type instance is shown with its arguments" {
	src := """
		type Box[T] {
			value T
		}

		fn keep(b Box[Int]) Int => b.value
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	var shown = List[String]()
	for f in hir.funcs {
		if f.name == "keep" { shown = f.param_types.map(t => type_show(hir, t)) }
	}
	expect_equal(shown, ["Box[Int]"])?
}

test "a constant without a written type has its value checked" {
	src := "X := nope\n"
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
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
	expect_equal(hir.diags.length(), 1)?
	expect_true(hir.diags[0].message.starts_with("unknown binding nope;"))?
}

test "Bytes([]) takes an empty list literal" {
	src := """
		fn empty() Bytes => Bytes([])
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "Bytes([...]) and List[UInt8] coerce list literal elements to UInt8" {
	src := """
		fn make_bytes() Bytes => Bytes([1, 2, 255])
		fn make_u8s() List[UInt8] => [10, 20, 30]
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	var bytes_lits = 0

	for n in 1..hir.tags.length() {
		if hir.tags[n] == HK_LIST_LIT and hir.tys[n] == TY_BYTES {
			bytes_lits += 1

			ex := hir.lhs(n.to_uint32() or 0).to_int()
			cnt := hir.extra[ex].to_int()
			expect_equal(cnt, 3)?
			for k in 0..cnt {
				expect_equal(hir.ty(hir.extra[ex + 1 + k]), TY_UINT8)?
			}
		}
	}

	expect_equal(bytes_lits, 1)?
}

test "recursively closes resource fields in structs and discarded temporaries" {
	src := """
		type Handle {
			id Int
		}

		fn move Handle.close() Void {
			void self.id
		}

		type Pair {
			first Handle
			second Handle
		}

		fn make(id Int) Handle => Handle(id)

		fn run() Void {
			void make(1)
			p := Pair(make(2), make(3))
			void p.first.id
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	// Verify close() is called at least 3 times in run (discarded temp + both Pair
	// fields).
	var close_fid UInt32? = null
	for f in hir.funcs {
		if f.name.ends_with("__close") or f.name == "Handle__close" {
			close_fid = f.id
		}
	}
	expect_true(close_fid != null)?

	var close_calls = 0
	for n in 1..hir.tags.length() {
		if hir.tags[n] == HK_CALL and hir.lhs(n.to_uint32() or 0) == close_fid {
			close_calls += 1
		}
	}
	expect_true(close_calls >= 3)?
}

test "closures that mutate captured var locals borrow them via field_borrows and local_is_ptr" {
	src := """
		fn main() Int {
			var xs = ["hello"]
			grow := () => {
				xs.append("more")
			}
			grow()
			size := () => xs.length()
			return size()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	// First env struct (grow) borrows xs; second env struct (size) does not.
	expect_equal(hir.structs.length(), 2)?
	expect_equal(hir.structs[0].field_borrows, [true])?
	expect_equal(hir.structs[1].field_borrows, [])?

	// grow's lambda marks its captured xs local as local_is_ptr.
	grow_fn := hir.funcs.find(f => f.name == "__lam_1")
	expect_true(grow_fn != null)?
	if grow_fn != null {
		expect_true(grow_fn.local_is_ptr.contains(true))?
	}
}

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

test "checks match exhaustiveness on Optional, Result, Bool, Int, and interfaces" {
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

test "an Optional pattern reads a nullable's value and its null" {
	src := """
		fn f(o Int?) Int {
			match o {
				Optional.some(n) => return n
				Optional.null => return 0
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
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
