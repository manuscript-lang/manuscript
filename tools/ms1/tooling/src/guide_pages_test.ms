import (
	expect_equal, expect_true from "@std/test/test.ms",

	StdSource, guide_build from "./guide.ms",
	guide_index, guide_page from "./guide_pages.ms",
	guide_search, library_matches, split_words from "./guide_search.ms",
)

SOURCE String := """
// A growable box that holds one value.
export type Box[T] {
	// What it holds.
	value T
}

fn Box[T].size() Int { ... }

// Opens the file at `path`.
// ms: effect std.fs.read
export fn open_file(path String) String! {
	return path
}

export fn close_file(path String) Void {
	return
}
"""

fn sources() List[StdSource] => [StdSource("box.ms", SOURCE.clone())]

test "lists every module in the index" {
	index := guide_index(guide_build(sources()))
	expect_true(index.starts_with("Standard modules (prelude needs no import).\n"))?
	expect_true(index.contains("\nbox          Box, close_file, open_file\n"))?
	expect_true(index.contains("\nprelude      "))?
}

test "pages a module, a declaration and a member" {
	modules := guide_build(sources())
	module := guide_page(modules, "box")
	expect_true(module.found)?
	expect_equal(
		module.text,
		"@std/box.ms: import Name from \"@std/box.ms\"\ntype Box // A growable box that holds one value.\nfn close_file(path String) Void { ... }\nfn open_file(path String) Result[String, Error] { ... }\nDetails: ms search box.<Name>\n",
	)?

	decl := guide_page(modules, "box.Box")
	expect_equal(
		decl.text,
		"type Box (@std/box.ms)\nimport Box from \"@std/box.ms\"\nA growable box that holds one value.\nmembers (2):\n  value T\n  fn size() Int { ... }\nDetails: ms search box.Box.<member>\n",
	)?

	member := guide_page(modules, "box.Box.value")
	expect_equal(member.text, "Box.value (@std/box.ms)\nvalue T\nWhat it holds.\n")?
}

test "says what is missing when a path names nothing" {
	modules := guide_build(sources())
	none := guide_page(modules, "nothing")
	expect_true(not none.found)?
	expect_true(none.text.starts_with("no standard module \"nothing\"; modules: "))?
	expect_equal(
		guide_page(modules, "box.Missing").text,
		"box has no declaration \"Missing\"; see `ms search box` (or `ms search Missing`)",
	)?
	expect_equal(
		guide_page(modules, "box.Box.nothing").text,
		"Box has no member \"nothing\"; see `ms search box.Box`",
	)?
}

test "splits words on case and punctuation" {
	expect_equal(split_words("readLine_from.file"), ["read", "line", "from", "file"])?
}

test "ranks names above prose and keeps the effects of a function" {
	modules := guide_build(sources())
	found := guide_search(modules, "open file", 5)
	expect_equal(found[0].path, "box.open_file")?
	expect_equal(found[0].effects, ["std.fs.read"])?

	named := library_matches(modules, "open_file", 1, 5, 0)
	expect_equal(named[0].name, "box.open_file")?
	expect_equal(named[0].rank, 0)?
	expect_equal(named[0].effects, "effects: std.fs.read")?
}
