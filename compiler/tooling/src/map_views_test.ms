import (
	expect_equal from "@std/test/test.ms",

	MapModel, MapSource, map_facts from "./map_facts.ms",
	find_entity, types_ascii, types_view from "./map_views.ms",
	view_ascii from "./view_tree.ms",
)

SHAPES String := """
type Shape {
	width, height Int
}

enum Failure {
	Bad(text String)
}
"""
HOLD String := """
import Shape from "./shapes.ms"

type Holder {
	shape Shape?
	next Holder?
}
"""

fn model() MapModel {
	return map_facts(
		[
			MapSource("src/shapes.ms", SHAPES.clone()),
			MapSource("src/hold.ms", HOLD.clone()),
		]
	)
}

test "draws the data types as boxes" {
	only := map_facts([MapSource("src/shapes.ms", SHAPES.clone())])
	expect_equal(
		types_ascii(only, "", 0),
		"+-------------------------+\n| <<alternative>> Failure |\n+-------------------------+\n| Bad(text: String)       |\n+-------------------------+\n\n+-------------+\n| Shape       |\n+-------------+\n| width: Int  |\n| height: Int |\n+-------------+\n\n",
	)?
}

test "links a box to the types it holds" {
	out := types_ascii(model(), "Holder", 3)
	expect_equal(out.contains("  <>-- shape --> Shape\n"), true)?
	expect_equal(out.contains("  <>-- next --> Holder\n"), true)?
}

test "draws the types view as a tree with cycles marked" {
	view := types_view(model(), "Holder", 3)
	expect_equal(
		view_ascii(view.root),
		"TYPES VIEW\n`- Holder  [type] src/hold.ms:3\n   |- shape: Shape?\n   |  `- Shape  [type] src/shapes.ms:1\n   |     |- width: Int\n   |     `- height: Int\n   `- next: Holder?\n      `- Holder  (cycle)\n",
	)?
}

test "explains an unknown or ambiguous entity" {
	expect_equal(find_entity(model(), "Nope").index, -1)?
	expect_equal(find_entity(model(), "src/shapes.ms::Shape").index >= 0, true)?
}
