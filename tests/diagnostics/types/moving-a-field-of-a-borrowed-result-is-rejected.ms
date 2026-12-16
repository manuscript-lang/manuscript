// conform: tags=diagnostics,tier-core
// conform: phase=check
// `id(p)` returns a borrow of `p`, so its field cannot be moved out.
type Pair {
	left List[Int]
	right List[Int]
}

fn id(hold p &Pair) &Pair => p

fn keep(xs List[Int]) UInt => xs.length()

fn main() Void {
	p := Pair(left: [1], right: [2])
	print(keep(id(p).left))
}
// expect-error: MS3000 15:11 cannot move value borrowed from `p` into a new owner; call `.clone()` to copy it
