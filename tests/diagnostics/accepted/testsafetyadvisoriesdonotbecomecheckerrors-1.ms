// conform: tags=diagnostics,formatter,match,optional,tier-core
// conform: phase=check,parse
// conform: origin=internal/cli/advisory_lint_test.go:16 TestSafetyAdvisoriesDoNotBecomeCheckErrors
fn use(value Int?) Void {
	match value {
		unused1 => {
			void unused1
			match value {
				unused2 => {
					void unused2
					void
				}
				null => void
			}
		}
		null => void
	}
}
// expect-exit: 0
