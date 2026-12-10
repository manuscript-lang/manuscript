// expect-debug: allocs=11 alloc_bytes=203
// expect-release: allocs=12 alloc_bytes=227
// expect-stdout: 6
// expect-stdout: 3
// expect-stdout: 2
// `items_of` lends a field of its parameter; over a temporary (`items_of(Big(..))`) the caller owns a
// copy of that field in Debug (one 24-byte list), and copyelim moves it out of the
// dying record in Release (type.release). A field of an owned record moves out at its
// last use; the rest of the record is still cleaned up exactly once.
import stdout from "@std/io/io.ms"

type Big {
	name String
	items List[UInt]
}

type Wrap {
	inner Big
	tag Int
}

fn items_of(hold b &Big) &List[UInt] {
	return b.items
}

fn size(xs &List[UInt]) UInt {
	ys := xs
	return ys.length()
}

fn both(b &Big) UInt {
	n := size(b.items)
	return n + b.name.length()
}

fn branch(b &Big, flag Bool) UInt {
	if flag { return size(b.items) }
	return b.name.length() + b.items.length()
}

fn reinit(b &Big) UInt {
	var c = b.clone()
	n := size(c.items)
	c.items = [n, n]
	return c.items.length()
}

fn nested(hold w &Wrap) &List[UInt] {
	return w.inner.items
}

fn main() Void {
	name := "a name that is long enough to live on the heap"
	total := (
		items_of(Big(name: name.clone(), items: [1, 2, 3])).length()
		+ both(Big(name: "xy", items: [1, 2])) - 2
	)
	(
		stdout().write(
			f"{total + branch(Big(name: name.clone(), items: [1]), true)}\n"
		).get()
	)
	(
		stdout()
		.write(
			f"{nested(Wrap(inner: Big(name: name.clone(), items: [1, 2, 3]), tag: 1)).length()}\n"
		)
		.get()
	)
	stdout().write(f"{reinit(Big(name: name.clone(), items: [7]))}\n").get()
}
