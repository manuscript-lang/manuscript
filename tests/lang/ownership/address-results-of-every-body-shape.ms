// conform: tags=ownership,tier-core
// conform: phase=run
// A function with a `&T` result returns the address of a part of a `hold` argument, for
// every way its body names that part: a field, a list entry, a branch, a local name, a
// nullable part, the value of a Result, another such call. A `var` bound to the call
// and changed in place changes the owner (issue 8750).
type Q {
	items List[String?]
	head UInt
}

fn hold Q.peek() &String? {
	if self.head >= self.items.length() { return null }
	return self.items[self.head]
}

type R {
	items List[List[Int]]
	head UInt
	extra List[Int]?
}

fn hold R.at() &List[Int] {
	return self.items[self.head]
}

fn hold R.more() &List[Int]? {
	return self.extra
}

fn hold R.sure() &List[Int] {
	e := self.extra
	if e != null { return e }

	return self.items[0]
}

fn pick(hold first &List[Int]?, hold second &List[Int]) &List[Int] {
	if first != null { return first }
	return second
}

fn hold R.via() &List[Int]? {
	e := self.more()
	if e != null { return e }

	return null
}

export fn main() Void {
	var r = R(items: [[1, 2], [3]], head: 1, extra: [7, 8, 9])
	print(r.at().length())

	m := r.more()
	if m != null { print(m.length()) }
	print(r.sure().length())
	print(pick(null, r.items[0]).length())

	v := r.via()
	if v != null { print(v.length()) }

	var x = r.sure()
	x.append(1)
	print(r.extra)

	var res List[Int]! = ok([5, 6])
	op := okpart(res)
	if op != null { print(op) }

	q := Q(items: ["a", null], head: 0)
	print(q.peek() or "none")
}

fn okpart(hold r &List[Int]!) &List[Int]? {
	if v := r { return v }
	return null
}
// expect-exit: 0
// expect-stdout: 1
// expect-stdout: 3
// expect-stdout: 3
// expect-stdout: 2
// expect-stdout: 3
// expect-stdout: some([7, 8, 9, 1])
// expect-stdout: [5, 6]
// expect-stdout: a
