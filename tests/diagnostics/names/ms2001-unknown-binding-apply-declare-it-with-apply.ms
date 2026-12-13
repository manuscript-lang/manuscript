// conform: tags=diagnostics
// conform: phase=check
fn work() Int {
	return apply(
		value: 3,
		transform: fn(value Int) Int {
			if value == 0 { return 0 } next := value + 1
			return next
		}
	)
}
// expect-error: MS2001 4:12 unknown binding apply; run 'ms search apply' to look up stdlib or project symbols
