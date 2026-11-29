// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=bug bash: an unknown method also reported "cannot infer callback parameter" for its callback
fn main() Void {
	words := ["b", "a"]
	sorted := words.sort_by(w => w.length())
	print(f"{sorted}")
}
// expect-error: MS2001 6:21 unknown or ambiguous member sort_by on List[String]; did you mean 'sort'?
// expect-fix: 6:21-6:28 "sort"
