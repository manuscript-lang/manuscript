import (
	expect_equal from "@std/test/test.ms",

	diff_report,
	project_report,
	report_render,
	review_explain,
	review_explain_json from "./report.ms",
	ReviewOptions from "./report_text.ms",
	DiffInput, ReviewFact, ReviewImports, ReviewModel from "./review.ms",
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

fn scenario() List[ReviewModel] {
	var main_before = fact("main", "fn", "fn() Void")
	main_before.calls = ["a.ms#fn#helper"]
	main_before.line = 1

	var main_after = main_before.clone()
	main_after.reach = ["std.console.write"]

	var helper_before = fact("helper", "fn", "fn() Void")
	helper_before.line = 5

	var helper_after = helper_before.clone()
	helper_after.external = ["core.print"]
	helper_after.reach = ["std.console.write"]
	return [model([helper_before, main_before]), model([helper_after, main_after])]
}

fn input() DiffInput {
	return DiffInput(
		base_checked: true,
		files: 1,
		sources: 1,
		insertions: 2,
		deletions: 0,
	)
}

test "a diff report ranks the change and groups followers under their cause" {
	both := scenario()
	r := diff_report(both[0], both[1], input(), ReviewOptions())
	expect_equal(r.input, "diff (1 file, 1 source, +2 -0)")?
	expect_equal(r.result, "2 need attention (2 effect), 0 internal")?
	expect_equal(
		report_render(r, "ascii")?,
		f"REVIEW OF A CHANGE\n1 file changed (+2 -0 lines). 2 changes need a look.\nIn short: 2 functions can now print.\n\nLook here first\n\n  1. helper  (new effect)  a.ms:5\n     Can now print (std.console.write) by calling core.print.\n     1 function calls it, directly or through other calls.\n     Its callers gain it too: main (2).\n\nStatic analysis of checked source; tests were not run. Add --explain <n> for the evidence and callers behind change n.\n\ndigest {r.digest}\n",
	)?
}

test "markdown and json render the same report" {
	both := scenario()
	r := diff_report(both[0], both[1], input(), ReviewOptions())
	markdown := report_render(r, "markdown")?
	expect_equal(
		markdown.contains(
			"### 1. `helper` (new effect)\n\na.ms:5\n\n- Can now print"
		),
		true,
	)?

	json := report_render(r, "json")?
	expect_equal(json.starts_with("{\n  \"format\": 2,\n  \"mode\": \"diff\","), true)?
	expect_equal(
		json.contains(
			"\"evidence\": [\n        \"path: helper -\\u003e core.print\"\n      ]"
		),
		true,
	)?
	expect_equal(json.ends_with(f"\"digest\": \"{r.digest}\"\n\}\n"), true)?
}

test "explain shows the ranking, callers and next step" {
	both := scenario()
	r := diff_report(both[0], both[1], input(), ReviewOptions())
	explained := review_explain(r.findings, both[1], "1")
	expect_equal(explained.error, "")?
	expect_equal(
		explained.text,
		"  1. helper  (new effect)  a.ms:5\n     Can now print (std.console.write) by calling core.print.\n     1 function calls it, directly or through other calls.\n\nWHY IT RANKS HERE\n  score 8: effect_reach +6, reach(1) +2\n\nCALLED BY\n  main  a.ms:1\n\nNEXT\n  ms map <project> --view flow --entity 'a.ms#fn#helper' --diff <diff>\n",
	)?
	expect_equal(
		review_explain(r.findings, both[1], "9").error,
		"no finding 9; LOOK HERE FIRST numbers run 1 to 2",
	)?
	expect_equal(
		review_explain(r.findings, both[1], "nope").error,
		"no finding \"nope\"; pass a number from LOOK HERE FIRST or a finding id",
	)?

	by_name := review_explain_json(r.findings, both[1], "main")
	expect_equal(by_name.text.contains("\"number\": 2,\n  \"finding\": {"), true)?
}

test "the effect filter keeps only findings that name it" {
	both := scenario()
	options := ReviewOptions(effect: "std.fs.read")
	r := diff_report(both[0], both[1], input(), options)
	expect_equal(r.result, "no tracked semantic changes")?
	expect_equal(r.findings.length(), 0)?
}

test "a project report counts what the program declares" {
	both := scenario()
	var head = both[1].clone()
	head.facts[1].exported = true
	head.imports = [ReviewImports("a.ms", ["b.ms"])]

	p := project_report(head, ReviewOptions())
	expect_equal(
		p.result,
		"1 module, 2 declarations, 1 exported, 0 tests, 0 resource scopes",
	)?

	text := report_render(p, "ascii")?
	expect_equal(
		text.starts_with(
			"PROJECT MAP\n1 module, 2 declarations, 1 exported, 0 tests, 0 resource scopes.\n"
		),
		true,
	)?
	expect_equal(
		text.contains(
			"\nPublic surface\n   NAME  KIND  WHERE   TYPE\n   main  fn    a.ms:1  fn() Void\n"
		),
		true,
	)?
	expect_equal(text.contains("\nDependencies\n   a.ms imports b.ms\n"), true)?
}
