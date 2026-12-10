// conform: tags=ownership,interfaces,generics,tier-core
// conform: phase=run
// Text is a view by nature: a `&K` result that is text in one use is that view by
// value there, not the address of a part. Generic code that changes a `&K` result in
// place has no part to change when `K` is text, and the build says so.

type Box {
	name String
}

interface Part[K] {
	hold fn part() &K
}

fn hold Box.part() &String => self.name

fn put[K](var at K, move v K) Void {
	at = v
}

fn set_part[K](var p Part[K], move v K) Void {
	var k = p.part()
	put(k, v)
}

fn main() Void {
	var p Part[String] = Box("a")
	set_part(p, "b")
	print(p.part())
}
// expect-exit: 1
// expect-stderr: generic-address-result-of-text-changed-in-place.ms:22:15: cannot change this `var` in place: with the types used here the call gives text, bytes or an interface value, which is a view and not a part of its owner; change the owner itself, or build a value of your own to change
// expect-stderr:   while lowering `set_part`
