// conform: tags=diagnostics,match,tier-core
// conform: phase=check
// conform: origin=bug bash: a guard reported "expected '=>'" and `1 | 2` reported a pipe-step error
fn size(n Int) String {
	return match n {
		x if x > 9 => "big"
		_ => "small"
	}
}

fn digit(n Int) String {
	return match n {
		1 | 2 => "low"
		_ => "other"
	}
}
// expect-error: MS1000 6:11-6:13 match arms have no guards; bind the case, then test the condition with if/else in the arm body, or use if/else instead of match
// expect-error: MS1000 13:11-13:12 patterns cannot be combined with '|'; write one arm per case, and call a helper from each when they share a body
