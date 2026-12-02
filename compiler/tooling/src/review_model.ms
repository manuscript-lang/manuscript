// The review model of a program, read from its map facts (src/tooling/facts.c, which
// `ms map --view review` compares between a base and a head).
import (
	MapFact, MapModel from "./map_facts.ms",
	ReviewFact, ReviewImports, ReviewModel from "./review.ms",
)

// The checked type of a function as the review prints it: `fn(P, Int) Int`. Only
// functions carry one; a method, test or type has none.
fn signature(f MapFact) String {
	if f.kind != "fn" { return "" }
	return f"fn({f.slots.map(s => s.ty.clone()).join(", ")}) {f.result.ty}"
}

// A test reaches no effects here: review tracks what the program's functions and
// methods can do, as the C facts do (a test's effects are not part of a change's
// reach).
fn review_fact(f MapFact) ReviewFact {
	return ReviewFact(
		f.key.clone(),
		f.file.clone(),
		f.kind.clone(),
		f.name.clone(),
		signature(f),
		exported: f.exported,
		line: f.line,
		first: f.line,
		last: f.last,
		reach: if f.kind == "test" { [] } else { f.effects.clone() },
		calls: f.calls.clone(),
		external: f.external.clone(),
		error: f.error.clone(),
		tries: f.tries,
		scopes: f.scopes,
	)
}

export fn review_model(model MapModel) ReviewModel {
	return ReviewModel(
		model.facts.map(f => review_fact(f)),
		model.imports.map(m => ReviewImports(m.file.clone(), m.paths.clone())),
		model.library_effects.clone(),
	)
}
