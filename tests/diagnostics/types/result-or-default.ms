// conform: tags=diagnostics
// conform: phase=check
fn parse(text &String) Int! {
	return ok(text.length().to_int() or 0)
}

fn main() Void {
	print(parse("12") or 0)
}
// expect-error: MS3000 8:23 logical operands require Bool, found Int! and Int; `or` gives a default only to a nullable: write `.get_or(default)` on a Result, or `?` to pass its error on
