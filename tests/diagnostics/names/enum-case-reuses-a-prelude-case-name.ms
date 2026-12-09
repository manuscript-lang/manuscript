// conform: tags=diagnostics,alternatives,try-result,tier-core
// conform: phase=check
// `ok`, `error`, `some` and `null` always build a result or an optional, so an enum cannot
// declare a case with one of those names: a bare `ok(1)` would have no single meaning.
enum Probe {
	ok(code Int)
	error
	Down
}

enum Seat {
	some(name String)
	null
}

fn main() Void {
	print("probe")
}
// expect-error: MS2001 6:5 enum case ok reuses a prelude constructor name; rename it, because ok always refers to the prelude case
// expect-error: MS2001 7:5 enum case error reuses a prelude constructor name; rename it, because error always refers to the prelude case
// expect-error: MS2001 12:5 enum case some reuses a prelude constructor name; rename it, because some always refers to the prelude case
// expect-error: MS2001 13:5 enum case null reuses a prelude constructor name; rename it, because null always refers to the prelude case
