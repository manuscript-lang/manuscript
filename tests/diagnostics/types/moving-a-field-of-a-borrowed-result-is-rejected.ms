// conform: tags=diagnostics,tier-core
// conform: phase=check
// `id(p)` returns a borrow of `p`, so its field cannot be moved out.
type Pair {
	left List[Int]
	right List[Int]
}

fn id(hold p Pair) &Pair => p

fn keep(move xs List[Int]) UInt => xs.length()

fn main() Void {
	p := Pair(left: [1], right: [2])
	print(keep(id(p).left))
}
// expect-error: MS3000 15:22 this field belongs to a borrowed call result, which keeps owning it; use the field in place, bind the whole result and read the field from that, or `move` the owner; `.clone()` only if you need a second owner
