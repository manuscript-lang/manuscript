// conform: tags=diagnostics,tier-core
// conform: phase=check
fn load() Int! {
	return ok(1)
}

fn run() Int! {
	v := try load() + 1
	return ok(v)
}
// expect-error: MS1000 8:14-8:18 expected end of statement, found name 'load'; put one statement per line, and join operands with an operator or a comma inside brackets
