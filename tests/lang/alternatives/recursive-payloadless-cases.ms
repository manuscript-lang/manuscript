// conform: tags=alternatives,match,testing,tier-stdlib
// conform: phase=test
// conform: origin=perf: payloadless cases of recursive alternatives share one block
import expect_equal from "@std/test/test.ms"

enum Tree {
	Leaf
	Gap
	Node(left, right Tree)
}

enum Chain {
	End
	Link(value Int, rest Chain)
}

fn build(depth Int) Tree {
	if depth == 0 {
		return Leaf
	}
	if depth == 1 {
		return Node(Gap, Leaf)
	}

	return Node(build(depth - 1), build(depth - 2))
}

fn count(tree Tree) Int {
	match tree {
		Leaf => return 1
		Gap => return 0
		Node(left, right) => return count(left) + count(right)
	}
}

fn sum(move chain Chain) Int {
	match chain {
		End => return 0
		Link(value, rest) => return value + sum(rest)
	}
}

test "payloadless cases survive clone, equality and drop" {
	tree := build(10)
	copy := tree.clone()
	expect_equal(count(copy.clone()), expected: count(tree.clone()))?
	expect_equal(copy == tree, expected: true)?
	expect_equal(Leaf == Gap, expected: false)?
}

test "chains end in a shared block" {
	var chain = End
	var i = 0

	while i < 1000 {
		chain = Link(i, chain)
		i += 1
	}

	copy := chain.clone()
	expect_equal(sum(copy), expected: 499500)?
	expect_equal(sum(chain.clone()), expected: 499500)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
