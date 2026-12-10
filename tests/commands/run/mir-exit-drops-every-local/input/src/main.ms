type Link {
	value Int
	next Link?
}

fn first(l &Link?) Int {
	x := l
	if x != null { return x.value }
	return 0
}

// Both chains are plain memory still owned when `main` returns, so the process exit skips
// freeing both, not only the last one: each is taken out of its slot before its drop.
fn main() Void {
	var a Link? = null
	var b Link? = null
	for i in 0..3 {
		a = Link(i, a)
		b = Link(i, b)
	}
	print(first(a) + first(b))
}
