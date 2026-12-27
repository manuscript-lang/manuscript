// conform: tags=stdlib-collections,stdlib-testing,testing,tier-stdlib
// conform: phase=test
import (
	TopoResult, Worklist, run_worklist, strongly_connected,
	topo_sort from "@std/collections/graph.ms",
	Interner from "@std/collections/intern.ms",
	Id, Pool from "@std/collections/pool.ms",
	ScopeMap from "@std/collections/scope_map.ms",
	UnionFind, union_find from "@std/collections/union_find.ms",
	expect_equal, expect_error, expect_false, expect_null,
	expect_true from "@std/test/test.ms",
)

type NodeItem {
	label String
	weight Int
}

test "Map.edit and Map.take mutate in place and move values" {
	var groups = Map[String, List[Int]]()
	var init_calls = 0

	groups.edit("a", () => {
		init_calls += 1
		return List[Int]()
	}, (var xs) => xs.append(1))
	groups.edit("a", () => {
		init_calls += 1
		return List[Int]()
	}, (var xs) => xs.append(2))
	groups.edit("b", () => {
		init_calls += 1
		return List[Int]()
	}, (var xs) => xs.append(9))

	expect_equal(init_calls, 2)?
	expect_equal(groups.get("a"), [1, 2])?
	expect_equal(groups.get("b"), [9])?

	taken := groups.take("a")
	expect_equal(taken, [1, 2])?
	expect_false(groups.contains("a"))?
	expect_null(groups.take("missing"))?

	// Empty map take returns null.
	var empty = Map[String, Int]()
	expect_null(empty.take("x"))?
}

test "List.try_map, filter_map, and try_fold" {
	parsed := ["10", "20", "30"].try_map(s => {
		n := s.parse_int()
		if n == null { return error(Error(f"bad int: {s}", kind: "EINVAL")) }
		return ok(n)
	})?
	expect_equal(parsed, [10, 20, 30])?

	failed := ["10", "nope", "30"].try_map(s => {
		n := s.parse_int()
		if n == null { return error(Error(f"bad int: {s}", kind: "EINVAL")) }
		return ok(n)
	})
	void expect_error(failed, "EINVAL")?

	// Empty inputs preserve empty result and initial accumulator.
	empty_strings List[String] := []
	expect_equal(empty_strings.try_map(s => ok(s.length()))?, [])?
	expect_equal(empty_strings.filter_map(s => s.parse_int()), [])?
	expect_equal(empty_strings.try_fold(42, (acc, s) => ok(acc + (s.length().to_int() or 0)))?, 42)?

	kept := ["1", "x", "2", "", "3"].filter_map(s => s.parse_int())
	expect_equal(kept, [1, 2, 3])?

	sum := [2, 4, 6].try_fold(0, (acc, n) => ok(acc + n))?
	expect_equal(sum, 12)?

	stopped := [2, -1, 6].try_fold(0, (acc, n) => {
		if n < 0 { return error(Error("negative", kind: "EINVAL")) }
		return ok(acc + n)
	})
	void expect_error(stopped, "EINVAL")?
}

test "Pool and typed Id" {
	var pool = Pool[NodeItem]()
	expect_true(pool.is_empty())?
	a := pool.add(NodeItem(label: "alpha", weight: 1))
	b := pool.add(NodeItem(label: "beta", weight: 2))
	expect_equal(pool.length(), 2)?
	expect_equal(a.index(), 0)?
	expect_equal(b.index(), 1)?
	expect_equal(pool.at(a).label, "alpha")?
	expect_equal(pool.at(b).weight, 2)?

	pool.set(a, NodeItem(label: "ALPHA", weight: 10))
	expect_equal(pool.at(a).label, "ALPHA")?
	expect_equal(pool.ids(), [a, b])?
	expect_equal(pool.values().length(), 2)?

	var mut_ref = pool.at_mut(b)
	mut_ref.weight = 20
	expect_equal(pool.at(b).weight, 20)?

	pool.edit(a, (var item) => { item.weight += 5 })
	expect_equal(pool.at(a).weight, 15)?

	pool.clear()
	expect_true(pool.is_empty())?
	expect_equal(pool.ids(), [])?
}

test "Interner deduplicates values in O(1)" {
	var names = Interner[String]()
	expect_true(names.is_empty())?
	i0 := names.intern("foo")
	i1 := names.intern("bar")
	i2 := names.intern("foo")

	expect_equal(i0, i2)?
	expect_true(i0 != i1)?
	expect_equal(names.length(), 2)?
	expect_equal(names.get(i0), "foo")?
	expect_equal(names.get(i1), "bar")?
	expect_true(names.contains("bar"))?
	expect_false(names.contains("baz"))?
	expect_equal(names.lookup("bar"), i1)?
	expect_null(names.lookup("baz"))?
	expect_equal(names.values().length(), 2)?
}

test "ScopeMap shadows and restores owned heap values on pop" {
	var env = ScopeMap[String, List[String]]()
	expect_equal(env.depth(), 0)?
	env.pop() // popping at depth 0 is a no-op
	expect_true(env.define("x", ["outer"]))?
	expect_false(env.define("x", ["duplicate"]))?
	expect_equal(env.lookup("x"), ["outer"])?

	env.push()
	expect_equal(env.depth(), 1)?
	expect_false(env.defined_in_current("x"))?
	expect_true(env.define("x", ["mid"]))?
	expect_true(env.defined_in_current("x"))?
	expect_true(env.define("y", ["local"]))?
	expect_equal(env.lookup("x"), ["mid"])?
	expect_equal(env.lookup("y"), ["local"])?

	inner_len := env.with_scope((var s) => {
		s.set("x", ["inner", "two"])
		found := s.lookup("x")
		if found != null { return found.length() }
		return 0
	})
	expect_equal(inner_len, 2)?
	expect_equal(env.lookup("x"), ["mid"])?

	env.pop()
	expect_equal(env.depth(), 0)?
	expect_equal(env.lookup("x"), ["outer"])?
	expect_null(env.lookup("y"))?

	env.clear()
	expect_equal(env.length(), 0)?
}

test "UnionFind merges and queries components" {
	var empty_uf = UnionFind()
	expect_true(empty_uf.is_empty())?

	var uf = union_find(5)
	expect_equal(uf.length(), 5)?
	expect_false(uf.same(0, 4))?
	expect_true(uf.union(0, 1))?
	expect_true(uf.union(1, 2))?
	expect_false(uf.union(0, 2))?
	expect_true(uf.same(0, 2))?
	expect_false(uf.same(2, 3))?

	extra := uf.add()
	expect_equal(extra, 5)?
	expect_true(uf.union(4, extra))?
	expect_true(uf.same(4, 5))?
}

test "Graph topo_sort, strongly_connected, and worklist" {
	// Empty graph
	empty_dag := topo_sort(0, _u => [])
	empty_ok := match empty_dag {
		Order(nodes) => nodes.is_empty()
		Cycle(_) => false
	}
	expect_true(empty_ok)?
	expect_equal(strongly_connected(0, _u => []).length(), 0)?

	// Self-loop cycle: 0 -> 0
	self_loop := topo_sort(1, _u => [0])
	self_len UInt := match self_loop {
		Order(_) => 0
		Cycle(nodes) => nodes.length()
	}
	expect_equal(self_len, 1)?

	// DAG: 0 -> 1, 0 -> 2, 1 -> 3, 2 -> 3
	dag := topo_sort(4, u => match u.to_int() {
		0 => [1, 2]
		1 => [3]
		2 => [3]
		_ => []
	})
	is_order := match dag {
		Order(nodes) => nodes.length() == 4 and nodes[0] == 0 and nodes[3] == 3
		Cycle(_) => false
	}
	expect_true(is_order)?

	// Cyclic: 0 -> 1 -> 2 -> 1
	cyc := topo_sort(3, u => match u.to_int() {
		0 => [1]
		1 => [2]
		2 => [1]
		_ => []
	})
	cyc_len UInt := match cyc {
		Order(_) => 0
		Cycle(nodes) => nodes.length()
	}
	expect_equal(cyc_len, 2)?

	// Deep 600-node chain exercises iterative Tarjan SCC without stack overflow.
	deep_sccs := strongly_connected(600, u => if u + 1 < 600 { [u + 1] } else { [] })
	expect_equal(deep_sccs.length(), 600)?

	// SCCs: {1, 2} forms one SCC, {0} and {3} are singletons
	sccs := strongly_connected(4, u => match u.to_int() {
		0 => [1]
		1 => [2]
		2 => [1, 3]
		_ => []
	})
	expect_equal(sccs.length(), 3)?
	expect_equal(sccs[0], [3])?
	expect_equal(sccs[1].length(), 2)?
	expect_equal(sccs[2], [0])?

	// Fixed-point worklist propagation: 0 -> 1 -> 2
	var values = [1, 0, 0]
	var visits = 0
	run_worklist([0], (u, var wl) => {
		visits += 1
		ui := u.to_uint64()
		if ui + 1 < values.length() and values[ui + 1] < values[ui] + 1 {
			values.set(ui + 1, values[ui] + 1)
			void wl.push(u + 1)
			void wl.push(u + 1) // duplicate ignored
		}
	})
	expect_equal(values, [1, 2, 3])?
	expect_equal(visits, 3)?
}
