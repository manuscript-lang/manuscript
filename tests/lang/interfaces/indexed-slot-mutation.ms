// conform: tags=interfaces,tier-core
// conform: phase=run
// ms: allow_effect ffi

// A type with `fn var slot(key K) Ptr[V]` supports in-place field mutation
// `xs[k].f = v`.

import (
	Ptr, c_size from "@std/c.ms",
	panic from "@std/core.ms",
)

extern type Counter {
	n Int64
}

extern fn calloc(count, size UInt64) Ptr[Counter]?

extern fn free(ptr Ptr[Counter]) Void

type TwoCounters {
	a, b Ptr[Counter]
}

fn hold TwoCounters.at(key Int) Counter {
	if key == 0 { return self.a.read() }
	return self.b.read()
}

fn var TwoCounters.slot(key Int) Ptr[Counter] {
	if key == 0 { return self.a }
	return self.b
}

fn move TwoCounters.close() Void! {
	free(self.a)
	free(self.b)
}

fn main() Void! {
	a := calloc(1, c_size[Counter]()) or panic("oom")
	b := calloc(1, c_size[Counter]()) or panic("oom")
	a.write(Counter(n: 1))
	b.write(Counter(n: 2))

	var tc = TwoCounters(a: a, b: b)
	tc[0].n = 41
	tc[1].n += 10
	print(tc[0].n)
	print(tc[1].n)
	tc.close()?
}
