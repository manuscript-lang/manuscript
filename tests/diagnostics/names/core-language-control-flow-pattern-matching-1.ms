// conform: tags=diagnostics,formatter,interpolation,match,strings,tier-core
// conform: phase=check,parse
// conform: origin=documentation/core-language/control-flow/pattern-matching.md:12
fn describe(payment &Payment) String {
	match payment {
		Paid(receipt) => {
			return f"Paid: {receipt}"
		}
		Declined(reason) => {
			return f"Declined: {reason}"
		}
		Pending(reference) => {
			return f"Pending: {reference}"
		}
	}
}
// expect-error: MS2001 4:22 unknown type Payment; run 'ms search Payment' to look up standard or project types
