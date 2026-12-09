// expect-debug: allocs=46
// expect-release: allocs=46
// `promise(() => ...)` wraps the work in a closure that stores the result: without MIR
// closure fusion, each promise allocates the work closure and wrapper closure (20 * 2 +
// 6 runtime table blocks = 46).
import promise from "@std/concurrency/promise.ms"

fn double(value Int) Int! {
	return ok(value * 2)
}

export fn main() Int {
	var total = 0

	for index in 0..20 {
		started := promise[Int](() => double(index))
		total += started.wait().get()
	}

	return total - 380
}
