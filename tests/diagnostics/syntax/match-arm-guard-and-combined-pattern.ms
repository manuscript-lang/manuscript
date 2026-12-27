// conform: tags=diagnostics,match,tier-core
// conform: phase=check
// conform: origin=bug bash: a guard reported "expected '=>'"
fn size(n Int) String {
	return match n {
		x if x > 9 => "big"
		_ => "small"
	}
}
// expect-error: MS1000 6:11-6:13 match arms have no guards; bind the case, then test the condition with if/else in the arm body, or use if/else instead of match
