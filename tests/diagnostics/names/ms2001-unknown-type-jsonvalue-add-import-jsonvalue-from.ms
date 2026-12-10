// conform: tags=diagnostics
// conform: phase=check
fn f(text &String) JsonValue! {
	return parse(text)
}
// expect-error: MS2001 3:20 unknown type JsonValue; add: import JsonValue from "@std/data/json.ms"
// expect-fix: 1:1-1:1 "import JsonValue from \"@std/data/json.ms\"\n"
// expect-error: MS2001 4:12 unknown binding parse; add: import parse from "@std/data/csv.ms"
// expect-fix: 1:1-1:1 "import parse from \"@std/data/csv.ms\"\n"
