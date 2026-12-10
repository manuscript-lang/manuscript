// conform: tags=closures,ownership,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Person {
	name String
	tag String
}

type Extractor {
	get fn(hold &Person) &String
}

fn apply(f fn(hold &Person) &String, p &Person) String {
	return f(p).clone()
}

fn apply_direct(f fn(hold &Person) &String, hold p &Person) &String {
	return f(p)
}

fn get_name(hold p &Person) &String => p.name

fn apply_second(f fn(Int, hold &Person) &String, n Int, hold p &Person) &String {
	return f(n, p)
}

fn max_key[T, K Comparable & Clonable](items &List[T], key fn(hold &T) &K) K? {
	if items.length() == 0 {
		return null
	}
	var best = key(items[0]).clone()
	for i in 1..items.length() {
		k := key(items[i])
		if k > best {
			best = k.clone()
		}
	}
	return best
}

test "function types carry hold and & for closures and named functions" {
	p := Person(name: "alice", tag: "admin")
	expect_equal(apply(fn(q &Person) &String => q.name, p), "alice")?
	expect_equal(apply(q => q.tag, p), "admin")?
	expect_equal(apply(get_name, p), "alice")?
	expect_equal(apply_direct(q => q.name, p), "alice")?
	expect_equal(apply_second(fn(n Int, hold q &Person) &String {
		if n > 0 {
			return q.name
		}
		return q.tag
	}, 1, p), "alice")?
	expect_equal(apply_second((n, q) => q.tag, 0, p), "admin")?

	ext := Extractor(get: q => q.name)
	expect_equal(ext.get(p), "alice")?

	people := [Person(name: "bob", tag: "b"), Person(name: "zoe", tag: "z"), Person(name: "amy", tag: "a")]
	expect_equal(max_key(people, q => q.name) or "", "zoe")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
