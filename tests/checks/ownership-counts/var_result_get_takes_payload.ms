// expect-stdout: g2!
// expect-stdout: g1!
// A `var` Result reassigned in an `if` and then handed on with `.get()` gives its
// payload to the new owner once: the
// `var` has nothing left to drop on either path.
import print from "@std/core.ms"

type Graph {
	name String
	files List[String]
}

fn load(n Int) Graph! {
	return ok(Graph(f"g{n}", [f"f{n}"]))
}

fn run(flag Bool) Void {
	var res = load(1)
	if flag {
		res = load(2)
	}

	var g = res.get()
	g.name = f"{g.name}!"
	print(g.name)
}

fn main() Void {
	run(true)
	run(false)
}
