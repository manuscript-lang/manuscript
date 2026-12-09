// conform: tags=closures,diagnostics,formatter,match,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/nested_match_lint_test.go:22 TestNestedMatchLint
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
