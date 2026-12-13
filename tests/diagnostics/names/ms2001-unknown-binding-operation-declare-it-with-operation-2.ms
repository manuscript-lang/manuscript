// conform: tags=diagnostics
// conform: phase=check
fn consume(value &Int!) Void => void

fn caller() Void {
	consume(operation())
}
// expect-error: MS2001 6:13 unknown binding operation
