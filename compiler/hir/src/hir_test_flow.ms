// Checker tests for narrowing, Never, matches, and resource closing.
import (
	expect_equal, expect_false, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	check_project_hir from "./check_project.ms",
	HIR_NONE, HK_CALL, HK_LIST_LIT, HK_LOCAL_ADDR, HK_WRITEBACK from "./hir.ms",
	type_show from "./type_show.ms",
	TY_ANY, TY_BYTES, TY_NEVER, TY_UINT8 from "./types.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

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
				and not hir.funcs[hir.a[n].to_int()].synthetic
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

test "lazy default preserves var local and var field pointer semantics" {
	src := """
		type Box {
			values List[Int]
		}

		fn stopped(var values List[Int], extra Int = values.length()) Int {
			return extra
		}

		fn call_local() Int {
			var values = [1, 2]
			return stopped(values)
		}

		fn call_field() Int {
			var box = Box([1, 2, 3])
			return stopped(box.values)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	// Bare var local must NOT create a value-typed `__values` temp.
	local_fn := hir.funcs.find(f => f.name == "call_local")
	expect_true(local_fn != null)?
	if local_fn != null {
		expect_false(local_fn.local_names.contains("__values"))?
	}

	// Non-local var place (`box.values`) creates a pointer temp
	// (`local_is_ptr == true`,
	// `local_mut == true`) and passes it via `HK_LOCAL_ADDR`.
	field_fn := hir.funcs.find(f => f.name == "call_field")
	expect_true(field_fn != null)?

	if field_fn != null {
		tmp_idx := field_fn.local_names.find_index(n => n == "__values") or -1
		expect_true(tmp_idx >= 0)?
		expect_true(field_fn.local_is_ptr[tmp_idx])?
		expect_true(field_fn.local_mut[tmp_idx])?

		var saw_addr = false
		for n in 1..hir.tags.length() {
			if (
				hir.tags[n] == HK_LOCAL_ADDR
				and hir.lhs(n.to_uint32() or 0).to_int() == tmp_idx
			) {
				saw_addr = true
			}
		}
		expect_true(saw_addr)?
	}
}

test "an if var entry is put back by a write-back node, not an anonymous pointer store" {
	hir := check_ast(parse(0, """
		fn bump(var m Map[String, Int]) Void {
			if var v = m["a"]? {
				v += 1
			}
		}

		fn bump_list(var l List[Int]) Void {
			if var x = l[0]? {
				x += 1
			}
		}
	"""))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(
		(1..hir.tags.length()).filter(n => hir.tags[n] == HK_WRITEBACK).length(),
		2,
	)?
}
