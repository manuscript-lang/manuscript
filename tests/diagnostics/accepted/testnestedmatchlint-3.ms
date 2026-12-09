// conform: tags=closures,diagnostics,formatter,match,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/nested_match_lint_test.go:20 TestNestedMatchLint
fn use(value Int?) Int {
	return match value {
		unused1 => {
			void unused1

			callback := fn() Int {
				return match value {
					n => n
					null => 0
				}
			}
			callback()
		}
		null => 0
	}
}
// expect-exit: 0
