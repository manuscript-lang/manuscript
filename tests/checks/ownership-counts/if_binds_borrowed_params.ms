// expect-stdout: 2
// expect-stdout: 1
// `s := if c { a } else { b }` over parameters the function only borrows views the one it picks: there is no owner here
// to move out of, so nothing is copied and the caller keeps both.
import print from "@std/core.ms"

type Big {
	name String
	items List[Int]
}

fn pick(c Bool, a, b &Big) UInt {
	s := if c { a } else { b }
	return s.items.length()
}

fn main() Void {
	a := Big("a", [1])
	b := Big("b", [1, 2])
	print(pick(false, a, b))
	print(pick(true, a, b))
}
