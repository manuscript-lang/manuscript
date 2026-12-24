// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
type Handle {
	id Int
}

fn move Handle.close() Void! => ok()

fn consume[T](x T) Void {
	_ := x
}

fn dup_alias[T](x T) Void {
	y := x
	consume(y)
	consume(x)
}

fn main() Void {
	dup_alias(Handle(1))
}
