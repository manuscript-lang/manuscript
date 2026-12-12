// conform: tags=ownership,records,tier-core
// conform: phase=run
// A field of a temporary, returned as a nullable, is taken out of the temporary.
// expect-stdout: /x
type Named {
	text String
}

fn make(text &String) Named {
	return Named(text.clone())
}

fn name(text &String) String? {
	return make(text).text
}

fn main() Void {
	print(name("/x") or "")
}
