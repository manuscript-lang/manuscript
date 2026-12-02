import (
	expect_equal from "@std/test/test.ms",

	ReachEdge,
	ReachNode,
	ReachScope,
	reach_message,
	reach_violations from "./effects_reach.ms",
)

fn node(label String, declared List[String], callees List[Int]) ReachNode {
	return ReachNode(
		label: label.clone(),
		file: "main.ms",
		pos: 10,
		project: true,
		entry: false,
		declared: declared.clone(),
		edges: callees.map(c => ReachEdge(c, (20 + c).to_uint32() or 0)),
	)
}

fn only(patterns List[String]) ReachScope => ReachScope(true, patterns.clone())

test "a callable reaches the effect a callee declares" {
	nodes := [
		node("caller", [], [1]),
		node("middle", [], [2]),
		node("log", ["std.console.write"], []),
	]
	found := reach_violations(nodes)
	expect_equal(found.map(v => v.node), [0, 1])?
	expect_equal(
		reach_message(found[0]),
		"`caller` reaches std.console.write: caller -> middle -> log; permit it with `// ms: allow_effect std.console.write`, move the call to the caller, or take a capability parameter",
	)?
	expect_equal(found[0].pos, 21)?
	expect_equal(found[0].decl_pos, 10)?
}

test "the entry and callables with a matching allow line reach any effect" {
	var main_node = node("main", [], [1])
	main_node.entry = true

	var allowed = node("allowed", [], [2])
	allowed.allow_fn = only(["std.console.*"])

	var filed = node("filed", [], [2])
	filed.allow_file = only(["*.write"])

	var narrow = node("narrow", [], [2])
	narrow.allow_fn = only(["std.fs.read"])

	nodes := [main_node, allowed, node("log", ["std.console.write"], []), filed, narrow]
	expect_equal(reach_violations(nodes).map(v => v.node), [4])?
}

test "a callable that declares an effect shows callers only that effect" {
	nodes := [
		node("outer", [], [1]),
		node("declares", ["db.write"], [2]),
		node("deep", ["std.console.write"], []),
	]
	found := reach_violations(nodes)
	expect_equal(
		found.map(v => f"{v.node} {v.effect}"),
		["0 db.write", "1 std.console.write"],
	)?
}

test "a package cap blocks what an allow line permits" {
	var capped = node("capped", [], [1])
	capped.allow_fn = only(["*"])
	capped.cap = only(["std.fs.read"])

	nodes := [capped, node("log", ["std.console.write"], [])]
	found := reach_violations(nodes)
	expect_equal(found.length(), 1)?
	expect_equal(
		reach_message(found[0]),
		"`capped` reaches std.console.write: capped -> log; this package's ms.toml does not declare std.console.write, so add it under [effects] in the package manifest or remove the call",
	)?
}

test "the shortest path wins and ties go to the first label" {
	nodes := [
		node("top", [], [1, 2, 3]),
		node("b_path", [], [3]),
		node("a_path", [], [3]),
		node("sink", ["x.y"], []),
	]
	expect_equal(reach_violations(nodes)[0].path, ["top", "sink"])?
}
