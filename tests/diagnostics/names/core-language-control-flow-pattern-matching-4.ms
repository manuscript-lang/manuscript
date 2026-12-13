// conform: tags=diagnostics,formatter,match,tier-core
// conform: phase=check,parse
// conform: origin=documentation/core-language/control-flow/pattern-matching.md:83
fn paid(payment &Payment) Bool {
	match payment {
		Paid(_) => {
			return true
		}
		_ => {
			return false
		}
	}
}
// expect-error: MS2001 4:18 unknown type Payment; run 'ms search Payment' to look up standard or project types
