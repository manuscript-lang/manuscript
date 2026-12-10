// conform: tags=ownership,try-result
// conform: phase=run
type Row {
	name String
}

fn relay(hold result &Row!) &Row! {
	return result
}

fn main() Void {
	r := relay(ok(Row("x")))
	print(r.is_error())
}
// expect-exit: 0
// expect-stdout: false
