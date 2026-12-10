// conform: tags=functions,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Door {
	id UInt
	log String
}

fn move Door.close() Void! {
	return ok(void)
}

fn front(var doors List[Door], move door Door) UInt {
	doors.insert(0, door)
	return doors.length()
}

test "a built var argument runs before a later argument that consumes what it reads" {
	log := "x"
	count := front([Door(1, log.clone())], Door(2, log))
	expect_equal(count, 2)?
}
