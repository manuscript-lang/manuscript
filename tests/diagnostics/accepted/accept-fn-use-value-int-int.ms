// conform: tags=diagnostics
// conform: phase=check
fn use(value Int?) Int {
	return match value {
		unused1 => {
			void unused1
			callback := fn(
				n Int = match value {
					x => x
					null => 0
				}
			) Int {
				return n
			}
			callback()
		}
		null => 0
	}
}
// expect-exit: 0
