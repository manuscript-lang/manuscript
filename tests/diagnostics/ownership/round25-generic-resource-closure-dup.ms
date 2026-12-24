// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
type Handle {
	id Int
}

fn move Handle.close() Void! => ok()

fn consume[T](x T) Void {
	_ := x
}

fn dup_closure[T](x T) Void {
	f := fn() Void {
		consume(x)
	}
	f()
	f()
}

fn main() Void {
	dup_closure(Handle(1))
}
