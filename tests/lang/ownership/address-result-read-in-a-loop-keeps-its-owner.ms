// conform: tags=ownership,tier-core
// conform: phase=run
// A loop over `xs.slice(0, 2).get()` reads the list through the address `get` returns
// inside the result of `slice`. That result stays alive until the loop ends: a Debug
// build once freed it at the call, and the first entry printed as zero bytes.
type Entry {
	key String
	value Int
}

fn make() List[Entry] {
	var out = List[Entry]()
	for i in 0..4 {
		out.append(Entry(f"user{i}", i))
	}
	return out
}

export fn main() Void {
	xs := make()
	for e in xs.slice(0, 2).get() {
		print(f"{e.key} {e.value}")
	}

	for e in make().slice(1, 3).get() {
		copy := e.key.clone()
		print(copy)
	}
}
// expect-exit: 0
// expect-stdout: user0 0
// expect-stdout: user1 1
// expect-stdout: user1
// expect-stdout: user2
