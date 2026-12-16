// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/core.ms"

fn lookup[T Hashable](hold key &T, value &T) T {
	values := Map[T, T]()
	values.add(key, value)
	return values.get(key) or panic("called get() on null")
}

fn probe() Int {
	number := lookup[Int](1, 2)
	text := lookup[String]("one", "two")
	return number
}
// expect-error: MS3000 8:19 `key` was already moved; clone it before moving, borrow it instead, or stop using it after the move
// expect-error: MS3000 7:12 cannot mutate immutable `values` via a `var` parameter; declare `values` as `var`
