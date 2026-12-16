// conform: tags=testing,tier-core
// conform: phase=check
import panic from "@std/core.ms"

test "the map cannot change while a var borrows its entry" {
	var m Map[String, List[Int]] = {"a": [1]}
	var entry = m.get("a") or panic("called get() on null")
	m.add("b", [2])
	entry.append(2)
}
// expect-error: MS3000 8:7 cannot mutate `m` while a borrow of it is still live; finish using the borrow first, or clone before mutating
