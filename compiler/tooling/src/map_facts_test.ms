import (
	expect_equal from "@std/test/test.ms",

	MapModel, MapSource, map_facts from "./map_facts.ms",
)

SHAPES String := """
type Shape {
	width, height Int
}

enum Failure {
	Bad(text String)
}

export fn parse_total(items List[String]) Int {
	return 0
}
"""
MAIN String := """
import Shape from "./shapes.ms"

type Holder {
	shape Shape?
	all List[Shape]
	count Int
}

interface Named {
	fn rename(to Holder, times Int) Shape
}
"""

fn model() MapModel {
	return map_facts(
		[
			MapSource("src/shapes.ms", SHAPES.clone()),
			MapSource("src/main.ms", MAIN.clone()),
		]
	)
}

test "lists the data types of every file with their line and slots" {
	facts := model().facts
	keys := facts.map(f => f.key.clone())
	expect_equal(
		keys,
		[
			"src/main.ms#interface#Named", "src/main.ms#type#Holder",
			"src/shapes.ms#alternative#Failure", "src/shapes.ms#type#Shape"
		],
	)?

	failure := facts[2]
	expect_equal(failure.line, 5)?
	expect_equal(failure.slots[0].name, "Bad")?
	expect_equal(failure.slots[0].ty, "(text: String)")?
	expect_equal(
		facts[3].slots.map(s => f"{s.name}: {s.ty}"),
		["width: Int", "height: Int"],
	)?
}

test "resolves the project types a slot names, across imports" {
	holder := model().facts[1]
	expect_equal(holder.slots[0].refs, ["src/shapes.ms#type#Shape"])?
	expect_equal(holder.slots[1].refs, ["src/shapes.ms#type#Shape"])?
	expect_equal(holder.slots[2].refs, [])?
}

test "writes an interface operation as parameters and a result" {
	named := model().facts[0]
	expect_equal(named.slots[0].ty, "(to: Holder, times: Int) Shape")?
	expect_equal(
		named.slots[0].refs,
		["src/main.ms#type#Holder", "src/shapes.ms#type#Shape"],
	)?
}

test "collects the imports of each file" {
	imports := model().imports
	expect_equal(imports.map(i => i.file.clone()), ["src/main.ms", "src/shapes.ms"])?
	expect_equal(imports[0].paths, ["./shapes.ms"])?
}
