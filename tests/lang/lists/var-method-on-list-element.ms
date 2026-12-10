// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Bucket {
	keys List[Int] = []
	names List[String] = []
	size Int = 0
}

fn var Bucket.add(key Int, name &String) Void {
	self.keys.append(key)
	self.names.append(name.clone())
	self.size += 1
}

type Shelf {
	buckets List[Bucket] = []
	spare Bucket = Bucket()
}

type Store {
	shelf Shelf = Shelf()
}

fn var Store.put(at Int, key Int) Void {
	self.shelf.buckets[at].add(key, f"k{key}")
}

test "var method on a list element changes only that element" {
	var store = Store()
	store.shelf.buckets = [Bucket(), Bucket(), Bucket()]
	for i in [0, 1, 2, 1, 1] {
		store.put(i, i * 10)
	}
	expect_equal(store.shelf.buckets[0].keys, [0])?
	expect_equal(store.shelf.buckets[1].keys, [10, 10, 10])?
	expect_equal(store.shelf.buckets[1].names, ["k10", "k10", "k10"])?
	expect_equal(store.shelf.buckets[2].size, 1)?
}

test "var method on a field and on an element of a local list" {
	var shelf = Shelf()
	shelf.spare.add(7, "seven")
	shelf.buckets = [Bucket()]
	shelf.buckets[0].add(1, "one")
	shelf.buckets[0].add(2, "two")
	expect_equal(shelf.spare.names, ["seven"])?
	expect_equal(shelf.buckets[0].size, 2)?
}

test "argument read from the same list" {
	var shelf = Shelf()
	shelf.buckets = [Bucket(), Bucket()]
	shelf.buckets[1].add(5, "five")
	shelf.buckets[0].add(shelf.buckets[1].size, "from-one")
	expect_equal(shelf.buckets[0].keys, [1])?
	expect_equal(shelf.buckets[1].keys, [5])?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
