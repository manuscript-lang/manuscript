import (
	expect_equal from "@std/test/test.ms",

	Finding, TouchedFile from "./review.ms",
	mark_changes from "./view_mark.ms",
	ViewNode from "./view_tree.ms",
)

fn tree() ViewNode {
	return ViewNode(
		label: "CALLS VIEW",
		kids: [
			ViewNode(
				label: "area",
				reference: "a#fn#area",
				file: "a.ms",
				line: 3,
			),
			ViewNode(
				label: "side",
				reference: "a#fn#side",
				file: "a.ms",
				line: 9,
			),
			ViewNode(
				label: "plain",
				reference: "a#fn#plain",
				file: "a.ms",
				line: 20,
			),
		],
	)
}

test "marks a finding with its tier and rank, skipping internal ones in the rank" {
	findings := [
		Finding(id: "a#fn#side", tier: "INTERNAL"),
		Finding(id: "a#fn#area", tier: "CONTRACT"),
	]
	marked := mark_changes(tree(), findings, [])
	expect_equal(marked.kids[0].label, "area  <- CONTRACT #1")?
	expect_equal(marked.kids[1].label, "side  <- INTERNAL")?
	expect_equal(marked.kids[2].label, "plain")?
}

test "marks a node on a changed line that no finding names" {
	marked := mark_changes(tree(), [], [TouchedFile("a.ms", [9])])
	expect_equal(marked.kids[0].label, "area")?
	expect_equal(marked.kids[1].label, "side  <- changed")?
}

test "does not mark a changed line of another file" {
	marked := mark_changes(tree(), [], [TouchedFile("b.ms", [3])])
	expect_equal(marked.kids[0].label, "area")?
}
