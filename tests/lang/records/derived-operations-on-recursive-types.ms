// conform: tags=records,lists,optional
// conform: phase=test
import expect_equal, expect_true from "@std/test/test.ms"

type Tree {
	name String
	kids List[Tree]
}

type Chain {
	n Int
	next Chain?
}

// A tree whose every node is named `name` but the last leaf, named `leaf`.
fn tree(depth Int, name, leaf &String) Tree {
	if depth == 0 { return Tree(leaf.clone(), []) }
	return Tree(
		name.clone(),
		[
			tree(depth - 1, name.clone(), name.clone()),
			tree(depth - 1, name, leaf),
		],
	)
}

type Ping {
	n Int
	pong Pong?
}

type Pong {
	n Int
	ping Ping?
}

fn chain(length, last Int) Chain {
	if length == 0 { return Chain(last, null) }
	return Chain(length, chain(length - 1, last))
}

test "equality of a type nested past any fixed depth sees the last difference" {
	expect_true(chain(40, 7) == chain(40, 7))?
	expect_true(chain(40, 7) != chain(40, 8))?
	expect_true(tree(9, "a", "z") == tree(9, "a", "z"))?
	expect_true(tree(9, "a", "z") != tree(9, "a", "y"))?
	expect_true(Ping(3, Pong(2, Ping(1, null))) == Ping(3, Pong(2, Ping(1, null))))?
	expect_true(Ping(3, Pong(2, Ping(1, null))) != Ping(3, Pong(2, Ping(9, null))))?
}

test "text of a type nested past any fixed depth is complete" {
	expect_equal(
		chain(2, 5).to_string(),
		"Chain(n: 2, next: some(Chain(n: 1, next: some(Chain(n: 5, next: null)))))",
	)?

	text := chain(12, 5).to_string()
	expect_true(text.starts_with("Chain(n: 12, next: some(Chain(n: 11, "))?
	expect_true(text.ends_with("Chain(n: 5, next: null)" + ")".repeat(24)))?
	expect_equal(
		Tree("a", [Tree("b", [])]).to_string(),
		"Tree(kids: [Tree(kids: [], name: b)], name: a)",
	)?
}
