// conform: tags=mutation,records,lists,tier-io
// conform: phase=run
// conform: origin=design/proposals/reference-ownership.md
// A lender that hands a temporary back whole (`id(mk(3))`) gives the caller that
// temporary: no copy, one owner.
import stdout from "@std/io/io.ms"

type Big {
	name String
	items List[UInt]
}

fn mk(n UInt) Big {
	var xs = List[UInt]()
	for i in 0..n {
		xs.append(i)
	}
	return Big("a name that is long enough to live on the heap", xs)
}

fn id(hold b &Big) &Big => b

fn pass[T](hold x &T) &T => x

fn hold Big.me() &Big => return self

fn first_of(b &Big) UInt {
	return b.items[0]
}

fn main() Void {
	w := id(mk(3))
	p := pass(mk(4))
	q := id(id(mk(5)))
	r := mk(6).me()
	s := id(mk(7)).items.length() + first_of(id(mk(8)))
	var t = id(mk(2))
	t.items.append(9)
	(
		stdout()
		.write(
			f"{w.items} {p.items} {q.items} {r.items} {s} {t.items} {pass(mk(1)).items}\n"
		)
		.get()
	)
}
// expect-exit: 0
// expect-stdout: [0, 1, 2] [0, 1, 2, 3] [0, 1, 2, 3, 4] [0, 1, 2, 3, 4, 5] 7 [0, 1, 9] [0]
