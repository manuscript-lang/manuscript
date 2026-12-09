// conform: tags=diagnostics,formatter,modules,stdlib-queue,tier-stdlib
// conform: phase=check,parse
// conform: origin=documentation/core-language/types/optionals.md:32
import Queue from "@std/collections/queue.ms"

fn main() Void {
	var bounded = Queue[Int](capacity: 4)
	void bounded

	var unbounded = Queue[Int]()
	void unbounded
}
// expect-exit: 0
