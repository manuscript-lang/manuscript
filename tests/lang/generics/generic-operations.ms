// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Bag {
	items List[Int]
}

interface Picker[T] {
	fn pick[K Comparable](key fn(&T) K) T?
	fn mapped[U](transform fn(&T) U) List[U]
}

fn Bag.pick[K Comparable](key fn(Int) K) Int? {
	if self.items.is_empty() { return null }

	var at UInt = 0
	var best = key(self.items[0])

	for i in 1..self.items.length() {
		k := key(self.items[i])

		if k.compare(best) > 0 {
			at = i
			best = k
		}
	}

	return self.items[at]
}

fn Bag.mapped[U](transform fn(Int) U) List[U] {
	var out = self.items.map(x => transform(x))
	return out
}

fn Bag.paired[U Clonable](other &U) List[U] {
	var out = self.items.map(item => other.clone())
	return out
}

fn pick_with[B Picker[Int]](bag &B) Int? {
	return bag.pick(fn(x Int) Int => 0 - x)
}

test "an interface operation takes type parameters of its own" {
	bag := Bag(items: [3, 1, 2])
	expect_equal(bag.pick(fn(x Int) Int => x), 3)?
	expect_equal(bag.pick(fn(x Int) String => "{x}"), 3)?
	expect_equal(bag.mapped(fn(x Int) String => "n"), ["n", "n", "n"])?
}

test "a bounded type parameter calls a generic operation" {
	expect_equal(pick_with(Bag(items: [3, 1, 2])), 1)?
}

test "an inherent method takes type parameters of its own" {
	expect_equal(Bag(items: [1, 2]).paired("a"), ["a", "a"])?
	expect_equal(Bag(items: [1, 2]).paired(true), [true, true])?
}

test "List max_by and min_by are source methods" {
	words := ["bb", "a", "ccc", "dd"]
	expect_equal(words.max_by(fn(w &String) UInt => w.length()), "ccc")?
	expect_equal(words.min_by(fn(w &String) UInt => w.length()), "a")?
}

fn main() Void {
	return
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
