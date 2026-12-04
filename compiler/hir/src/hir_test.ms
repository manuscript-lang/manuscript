import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	is_intrinsic_type_param, type_param_span from "./check_bounds.ms",
	check_finite_functions from "./check_finite.ms",
	check_project_hir from "./check_project.ms",
	ModuleScope from "./check_state.ms",
	PURITY_PARTIAL, PURITY_TOTAL from "./hir.ms",
	declared_methods, intrinsic_members from "./intrinsic_members.ms",
	attach_message_fixes, single_suggestion from "./message_fixes.ms",
	order_diagnostics from "./order.ms",
	ensure_std_exports, std_export_index_new from "./std_exports.ms",
	suggest_closest, suggest_list from "./suggest.ms",
	TY_INT, TY_STRING, type_pool_new from "./types.ms",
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

	var std_sources = Map[String, String]()
	std_sources["core/intrinsics.ms"] = "interface IntOperations {\n\tfn abs() Int\n}\n"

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
		stdlib_root: "",
		stdlib_sources: std_sources,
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

test "interface operation defaults work through generic bounds, views, and bound method values" {
	src := """
		type Opts {
			n Int = 0
		}

		interface Svc {
			fn run(program String, options Opts = Opts()) Int
		}

		type Cap {
			tag Int
		}

		fn Cap.run(program String, options Opts = Opts()) Int {
			return options.n + 1
		}

		fn generic_run[T Svc](service T) Int {
			return service.run("fake")
		}

		fn demo() Int {
			a := generic_run(Cap(1))
			view Svc := Cap(1)
			b := view.run("x")
			value := view.run
			c := value("x")
			d := value("x", Opts(n: 5))
			return a + b + c + d
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "derived hash works on primitives, structs, enums, optionals, and Hashable generics" {
	src := """
		type P {
			x Int
			name String
		}

		enum Shape {
			Dot(x Int)
			Line(a Int, b Int?)
		}

		fn code[T Hashable](value T) Int {
			return value.hash()
		}

		fn demo() Int {
			a := code(P(1, "a"))
			b := code(Line(1, 2))
			c := code(Dot(1))
			d := "abc".hash() + 7.hash() + code(true)
			return a + b + c + d
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "index assignment on immutable Bytes or String reports MS3000" {
	src := """
		fn demo() Int {
			var data = "abc".to_bytes()
			data[0] = 1
			return 0
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS3000")?
	expect_equal(
		hir.diags[0].message,
		"index assignment requires a List[T] or Map[K, V]; Bytes and String are immutable, build a new value instead",
	)?
}

test "generic function call skips uninstantiated generic struct argument" {
	src := """
		type Box[T] {
			value T
		}

		fn select[T](hold first T, second T) &T {
			return first
		}

		fn demo() Bool {
			provided Int? := 3
			selected := select(Box(null), Box(provided))
			return selected.value == null
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "decimal literals type as Decimal and satisfy Hashable" {
	src := """
		fn code[T Hashable](value T) Int {
			return value.hash()
		}

		fn demo() Int {
			return code(12.50d) + code(12.5d)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "constant out-of-bounds index on list literal reports MS3070" {
	src := """
		fn demo() Int {
			a := [1, 2][-3]
			b := [1, 2][2]
			return a + b
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 2)?
	expect_equal(hir.diags[0].code, "MS3070")?
	expect_equal(
		hir.diags[0].message,
		"index -3 is outside this list literal of 2 element(s) and always faults",
	)?
	expect_equal(hir.diags[1].code, "MS3070")?
	expect_equal(
		hir.diags[1].message,
		"index 2 is outside this list literal of 2 element(s) and always faults",
	)?
}

test "std_exports and intrinsic_members resolve purely without filesystem access" {
	var idx = std_export_index_new()
	ensure_std_exports(idx)
	expect_equal(idx.any_map.get("read_file") or "", "@std/os/fs.ms")?
	expect_equal(idx.type_map.get("Bytes") or "", "@std/bytes.ms")?
	expect_true(idx.type_map.get("read_file") == null)?
	expect_true(idx.modules.contains("@std/core.ms"))?

	var sources = Map[String, String]()
	sources["core/core.ms"] = "export fn Result[T, E].get_or(d T) T => d\n"
	sources["core/intrinsics.ms"] = "interface IntOperations {\n\tfn abs() Int\n}\n"
	sources["collections/ordering.ms"] = "export fn Ordered.max(other Ordered) Ordered => self\n"
	expect_equal(declared_methods(sources, "Result"), ["get_or"])?
	expect_equal(intrinsic_members(sources, "Int"), ["max", "abs"])?
}

test "bounds: type with own equals without hash is not Hashable (MS3021)" {
	src := """
		type Key {
			id Int
		}

		fn Key.equals(other Key) Bool => return true

		fn keys() Map[Key, Int] => return Map[Key, Int]()
	"""
	hir := check_ast(parse(0, src))
	expect_true(hir.diags.length() >= 1)?
	expect_equal(hir.diags[0].code, "MS3021")?
	expect_equal(
		hir.diags[0].message,
		"Key does not satisfy Hashable; give Key the methods Hashable declares, or use a type that implements it",
	)?
}

test "bounds: intrinsic type parameter names and spans are detected" {
	expect_true(is_intrinsic_type_param("Equal"))?
	expect_true(is_intrinsic_type_param("Hashable"))?
	expect_true(is_intrinsic_type_param("Int"))?
	expect_true(not is_intrinsic_type_param("T"))?

	src := "fn f[Equal, T](a Equal) Void => void"
	ast := parse(0, src)
	span := type_param_span(src, ast.name_span(ast.decls[0]).end, 0, 0, "Equal")
	expect_equal(span.start.to_int(), 5)?
	expect_equal(span.end.to_int(), 10)?
}

test "bounds: growing recursive generic function reports MS3040" {
	src := """
		fn grow[T](value T, optional Int = grow(value: [value])) Int {
			return optional
		}
	"""
	ast := parse(0, src)
	report := check_finite_functions([ast], [ModuleScope()], [true])
	expect_equal(report.findings.length(), 1)?
	expect_equal(
		report.findings[0].message,
		"recursive generic applications must preserve their parameters; a type may refer to itself only with the same type arguments (e.g. List[Node[T]] inside Node[T])",
	)?
}

test "bounds: mutually recursive generic type field default and function report MS3040" {
	src := """
		type Growing[T] {
			value T
			next Int = grow([value])
		}

		fn grow[T](value T) Int {
			item := Growing(value: value)
			return 0
		}
	"""
	ast := parse(0, src)
	report := check_finite_functions([ast], [ModuleScope()], [true])
	expect_equal(report.findings.length(), 2)?
}
