// conform: tags=aliasing,diagnostics,faults,formatter,generics,maps,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/local_int_map_test.go:79 TestClosedLocalIntMapIsolatesGenericInstances
import panic from "@std/core.ms"

fn lookup[T Hashable](hold key &T, value &T) T {
	var values = Map[T, T]()
	values.add(key, value)
	return values.get(key) or panic("called get() on null")
}

fn probe() Int {
	number := lookup[Int](1, 2)
	text := lookup[String]("one", "two")
	return number
}
// expect-error: MS3000 9:19 `key` was already moved; clone it before moving, borrow it instead, or stop using it after the move
