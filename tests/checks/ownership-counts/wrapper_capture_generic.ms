// expect-debug: allocs=6 alloc_bytes=288
// expect-release: allocs=8 alloc_bytes=416
// Nested wrappers, a generic pass-through and a capture: the baseline that
// owned-argument and return-slot work must not raise.
type Big {
	name String
	items List[Int]
}

type Wrap {
	inner Big
	tag String
}

fn mk(n Int) Big {
	var xs = List[Int]()
	for i in 0..n {
		xs.append(i)
	}
	return Big("a name that is long enough to live on the heap", xs)
}

fn wrap(b Big) Wrap => Wrap(b.clone(), "a tag that is long enough to live on the heap")

fn id(hold b Big) &Big => b

fn pass[T](hold x T) &T => x

fn cap(move b Big) fn() UInt {
	return () => b.items.length()
}

export fn main() Int {
	w := wrap(id(mk(8)))
	p := pass(mk(8))
	f := cap(p.clone())
	return (f() + w.inner.items.length() - 16).to_int() or 1
}
