// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
type Handle {
	id Int
}

fn move Handle.close() Void! => ok()

fn dup_list[T](x T) Void {
	a := [x]
	b := [x]
	_ := a.length() + b.length()
}

fn main() Void {
	dup_list(Handle(1))
}
