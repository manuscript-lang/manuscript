import (
	expect_equal from "@std/test/test.ms",

	MapFact, MapModel, MapSlot from "./map_facts.ms",
	PageChanges, PageSource, TypeHint, page_data, page_html from "./map_html.ms",
	Finding, TouchedFile from "./review.ms",
	ModuleImports from "./view_tree.ms",
)

fn model() MapModel {
	area := MapFact(
		"a.ms#fn#area",
		"a.ms",
		"fn",
		"area",
		true,
		2,
		[MapSlot("n", "Int", false, [], "copy")],
		true,
		MapSlot("", "Int"),
		last: 4,
	)
	return MapModel([area], [ModuleImports("a.ms", ["./b.ms"])])
}

test "writes files, sources, imports and entities as compact JSON" {
	data := page_data(
		model(),
		[PageSource("a.ms", "fn area(n Int) Int => n < 2\n")],
		[TypeHint("a.ms", "Int", 1, 5, 1)],
		null,
	)?
	expect_equal(
		data,
		"{\"f\":[\"a.ms\"],\"s\":[\"fn area(n Int) Int =\\u003e n \\u003c 2\\n\"],\"m\":[[0,[\"./b.ms\"]]],\"e\":[[0,\"fn\",\"area\",2,1,[],\"\",0,[],[],[[\"n\",\"Int\",0,[],\"copy\"]],[\"Int\",[],\"owned\"],[],2,4,\"area\",[]]],\"t\":[[\"Int\"],[0,1,5,1,0]],\"fw\":{},\"lx\":{}}",
	)?
}

test "adds the findings and changed lines of a diff" {
	changes := PageChanges(
		[Finding(id: "a.ms#fn#area", entity: "area", tier: "CONTRACT")],
		[TouchedFile("a.ms", [2], [2], [])],
	)
	data := page_data(model(), [], [], changes)?
	expect_equal(data.contains("\"x\":[[0,\"area\",\"CONTRACT\",[],0,[],-1]]"), true)?
	expect_equal(data.contains("\"d\":[[0,2]],\"h\":[[0,[2],[]]]"), true)?
}

test "puts the data where the page asks for it" {
	expect_equal(page_html("a __DATA__ b", "{}"), "a {} b\n")?
}
