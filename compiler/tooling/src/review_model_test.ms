import (
	expect_equal from "@std/test/test.ms",

	MapFact, MapModel, MapSlot from "./map_facts.ms",
	review_model from "./review_model.ms",
	ModuleImports from "./view_tree.ms",
)

test "reads a function's signature, lines and effects into a review fact" {
	area := MapFact(
		"a.ms#fn#area",
		"a.ms",
		"fn",
		"area",
		true,
		4,
		[MapSlot("p", "P"), MapSlot("n", "Int")],
		true,
		MapSlot("", "Int"),
		effects: ["std.console.write"],
		calls: ["a.ms#fn#helper"],
		external: ["core.print"],
		error: "Error",
		tries: 2,
		last: 9,
		scopes: 1,
	)
	model := review_model(MapModel([area], [ModuleImports("a.ms", ["./b.ms"])]))
	fact := model.facts[0]
	expect_equal(fact.ty, "fn(P, Int) Int")?
	expect_equal(fact.first, 4)?
	expect_equal(fact.last, 9)?
	expect_equal(fact.reach, ["std.console.write"])?
	expect_equal(fact.calls, ["a.ms#fn#helper"])?
	expect_equal(fact.error, "Error")?
	expect_equal(fact.scopes, 1)?
	expect_equal(model.imports[0].paths, ["./b.ms"])?
}

test "gives a type no signature" {
	shape := MapFact("a.ms#type#P", "a.ms", "type", "P", true, 1)
	expect_equal(review_model(MapModel([shape], [])).facts[0].ty, "")?
}
