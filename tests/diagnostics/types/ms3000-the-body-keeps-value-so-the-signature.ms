// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/core.ms"

fn extract[T](hold value &T?) &T {
	return value or panic("called get() on null")
}

export fn main() Int {
	return extract[Int](null)
}
// expect-error: MS3000 6:5 cannot unwrap borrowed `value` with `or` into a `&` return; use `if v := ...` or `.clone()`
