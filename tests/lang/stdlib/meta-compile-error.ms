// conform: tags=diagnostics,stdlib,generics,tier-stdlib
// conform: phase=run
import compile_error, type_of from "@std/meta.ms"

fn require_int[T](v T) Int {
	match type_of[T]() {
		Int(n) => return n.to_int(v)
		_ => compile_error(f"require_int does not support {type_of[T]().name()}")
	}
}

fn main() Void {
	void require_int("not-an-int")
}
