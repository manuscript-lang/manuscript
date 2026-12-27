// conform: tags=diagnostics,match,tier-core
// conform: phase=check

fn bad_range() Void {
	for i in 0..=10 {
		_ := i
	}
}
