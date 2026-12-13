// conform: tags=ownership,tier-core
// conform: phase=run
// A `hold` method may return the borrow another `hold` method gives, even when that
// method also takes a plain scalar such as an index: the scalar owns nothing the result
// could borrow, so the borrow stays a borrow and no value is copied.
import Deque from "@std/collections/deque.ms"

type Window[T] {
	items Deque[T]
}

fn hold Window[T].at(index UInt) &T? {
	return self.items.get(index)
}

fn hold Window[T].first() &T? {
	return self.items.front()
}

type Names {
	list Deque[String]
}

fn hold Names.at(index UInt) &String? {
	return self.list.get(index)
}

export fn main() Void {
	var w = Window[String](items: Deque[String]())
	w.items.push_back("a name long enough to live on the heap")
	w.items.push_back("another name long enough to live on the heap")
	print(w.at(1) or "none")
	print(w.at(2) or "none")
	print(w.first() or "none")

	var n = Names(list: Deque[String]())
	n.list.push_back("only name, long enough to live on the heap")
	print(n.at(0) or "none")
	print(n.at(1) or "none")
}
