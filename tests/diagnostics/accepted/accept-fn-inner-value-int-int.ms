// conform: tags=diagnostics
// conform: phase=check
fn inner(value Int?) Int {
	return match value {
		n => n
		null => 0
	}
}

fn use(value Int?) Int {
	return match value {
		unused1 => {
			void unused1
			inner(value)
		}
		null => 0
	}
}
// expect-exit: 0
