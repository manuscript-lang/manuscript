// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/core.ms"

fn probe() Int {
	values := Map[Int, Int]()
	values.add(1, 2)
	return values.get(1) or panic("called get() on null")
}
// expect-error: MS3000 7:12 cannot mutate immutable `values`; declare `values` as `var` or pass `var`
