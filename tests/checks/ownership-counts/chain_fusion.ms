// expect-debug: allocs=6342 alloc_bytes=2136128
// expect-release: allocs=6342 alloc_bytes=2136128
// A `map`/`filter`/`sum` chain without MIR inlining allocates intermediate lists in
// stdlib helpers (LLVM inlines the calls in Release; MIR `opt_fuse` stays
// intra-procedural).
export fn main() Int {
	var xs = List[Int]()
	for i in 0..100 {
		xs.append(i)
	}

	var total = 0
	for r in 0..1000 {
		total += xs.map(x => x * r).filter(x => x % 3 == 0).sum()
	}
	return total - total
}
