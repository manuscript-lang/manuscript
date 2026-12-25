// conform: tags=ownership,interfaces
// conform: phase=check
// Borrowed references &T must not satisfy interfaces with mutating (var fn) or consuming (move fn) methods.
interface Mutator {
	var fn bump() Void
}

interface Consumer {
	move fn consume() Void
}

type Counter {
	n Int
	tag String
}

fn var Counter.bump() Void {
	self.n += 1
}

type Res {
	id Int
}

fn move Res.close() Void! {
	return ok()
}

fn move Res.consume() Void {
	_ := self.close()
}

fn use_mut[T Mutator](xs &List[T]) Void {
	_ := xs.length()
}

fn use_con[T Consumer](xs &List[T]) Void {
	_ := xs.length()
}

fn check_refs(cs &List[&Counter], rs &List[&Res]) Void {
	use_mut(cs)
	use_con(rs)
}
// expect-error: MS3000 42:5 &Counter does not satisfy Mutator; give &Counter the methods Mutator declares, or pass a type that already implements it
// expect-error: MS3000 43:5 &Res does not satisfy Consumer; give &Res the methods Consumer declares, or pass a type that already implements it
