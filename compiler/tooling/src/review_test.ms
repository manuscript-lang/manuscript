import (
	expect_equal from "@std/test/test.ms",

	DiffInput,
	ReviewFact,
	ReviewModel,
	TouchedFile,
	compare_facts,
	effects_said,
	review_cause from "./review.ms",
)

fn fact(name, kind, ty String) ReviewFact {
	return ReviewFact(
		f"a.ms#{kind}#{name}",
		"a.ms",
		kind.clone(),
		name.clone(),
		ty.clone(),
	)
}

fn model(facts List[ReviewFact]) ReviewModel {
	var out = ReviewModel(facts.clone())
	out.library_effects.add("core.print", ["std.console.write"])
	return out
}

test "a changed exported signature is a contract change" {
	var before = fact("f", "fn", "fn(a Int) Int")
	before.exported = true

	var after = fact("f", "fn", "fn(a String) Int")
	after.exported = true

	found := compare_facts(
		model([before]),
		model([after]),
		DiffInput(base_checked: true),
	)
	expect_equal(found.length(), 1)?
	expect_equal(found[0].tier, "CONTRACT")?
	expect_equal(found[0].score, 11)?
	expect_equal(found[0].changes, ["type: fn(a Int) Int -> fn(a String) Int"])?
	expect_equal(found[0].terms, ["contract +8", "exported +3"])?
}

test "added and removed entities are scored only when they matter" {
	var exported = fact("g", "fn", "fn() Void")
	exported.exported = true

	added := compare_facts(
		model([]),
		model([exported.clone()]),
		DiffInput(base_checked: true),
	)
	expect_equal(added[0].changes, ["added", "added exported fn"])?

	unchecked := compare_facts(model([]), model([exported]), DiffInput())
	expect_equal(unchecked.length(), 0)?

	removed := compare_facts(model([fact("t", "test", "test")]), model([]), DiffInput())
	expect_equal(removed[0].tier, "CHECK")?
	expect_equal(removed[0].changes, ["removed", "removed test"])?
}

test "a new effect names where it enters and groups behind its cause" {
	var main_before = fact("main", "fn", "fn() Void")
	main_before.calls = ["a.ms#fn#helper"]

	var main_after = main_before.clone()
	main_after.reach = ["std.console.write"]

	var helper_after = fact("helper", "fn", "fn() Void")
	helper_after.external = ["core.print"]
	helper_after.reach = ["std.console.write"]

	found := compare_facts(
		model([main_before, fact("helper", "fn", "fn() Void")]),
		model([helper_after, main_after]),
		DiffInput(base_checked: true),
	)
	expect_equal(found.map(f => f.entity.clone()), ["helper", "main"])?
	expect_equal(found[0].evidence, ["path: helper -> core.print"])?
	expect_equal(
		found[0].said,
		["Can now print (std.console.write) by calling core.print."],
	)?
	expect_equal(found[1].evidence, ["path: main -> helper -> core.print"])?
	expect_equal(found[1].said, ["Can now print (std.console.write) through helper."])?
	expect_equal(found[0].reach, 1)?
	expect_equal(review_cause(found, 1), 0)?
	expect_equal(review_cause(found, 0), null)?
}

test "a body-only change comes from the touched lines" {
	var before = fact("f", "fn", "fn() Void")
	before.first = 3
	before.last = 5

	found := compare_facts(
		model([before.clone()]),
		model([before.clone()]),
		DiffInput(touched: [TouchedFile("a.ms", [4])]),
	)
	expect_equal(found[0].changes, ["body changed"])?
	expect_equal(found[0].said, ["Only its body changed."])?
}

test "a test that stops expecting is a weaker check" {
	var before = fact("t", "test", "test")
	before.external = ["test.expect_equal"]

	found := compare_facts(
		model([before]),
		model([fact("t", "test", "test")]),
		DiffInput(),
	)
	expect_equal(found[0].tier, "CHECK")?
	expect_equal(found[0].changes, ["expects: - test.expect_equal"])?
}

test "effects are said for people" {
	expect_equal(
		effects_said(["std.console.write", "std.fs.read"]),
		"print and read files (std.console.write, std.fs.read)",
	)?
}
