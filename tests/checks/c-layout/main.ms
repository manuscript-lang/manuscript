// ms: allow_effect ffi

// Prints the layouts of the bindings for this OS; the C program next to it prints the
// same lines from the C compiler's own `sizeof`, `_Alignof` and `offsetof`.
import describe from "./layout_target.ms"

fn main() Void! {
	print(describe()?)
	return ok(void)
}
