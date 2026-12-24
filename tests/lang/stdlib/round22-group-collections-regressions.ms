// conform: tags=stdlib-collections,promises
// conform: phase=test
import (
	Deque from "@std/collections/deque.ms",
	SortedMap from "@std/collections/sorted.ms",
	PromiseOptions, promise, wait_all from "@std/concurrency/promise.ms",
	map_concurrent from "@std/concurrency/resilience.ms",
	expect_equal, expect_false, expect_true, fail from "@std/test/test.ms",
	milliseconds, monotonic, sleep from "@std/time.ms",
)

test "wait_all honors outer promise timeout via ms_group_next" {
	started := monotonic()
	p := promise(
		() => wait_all([sleep(milliseconds(200)), sleep(milliseconds(250))]),
		options: PromiseOptions(timeout: milliseconds(15))
	)
	got := p.wait()
	elapsed := monotonic().difference(started)

	match got {
		ok(_) => fail("expected ETIMEDOUT from wait_all under outer promise timeout")?
		error(err) => expect_equal(err.kind, "ETIMEDOUT")?
	}

	expect_true(elapsed.compare(milliseconds(500)) < 0)?
}

fn maybe_label(n Int) String? {
	if n % 2 == 0 { return null }
	return f"v{n}"
}

test "map_concurrent preserves nullable elements including null" {
	items := [1, 2, 3, 4, 5, 6]
	out := map_concurrent(items, 3, maybe_label)?
	expect_equal(out.length(), 6)?
	expect_equal(out[0], "v1")?
	expect_equal(out[1], null)?
	expect_equal(out[2], "v3")?
	expect_equal(out[3], null)?
	expect_equal(out[4], "v5")?
	expect_equal(out[5], null)?
}

test "List.copy_within copies null elements without skipping them" {
	var xs List[String?] = ["a", null, "c", "d", "e"]
	xs.copy_within(2, 0, 3)
	expect_equal(xs.length(), 5)?
	expect_equal(xs[0], "a")?
	expect_equal(xs[1], null)?
	expect_equal(xs[2], "a")?
	expect_equal(xs[3], null)?
	expect_equal(xs[4], "c")?

	var ys List[Int?] = [10, null, 30, 40]
	ys.copy_within(0, 1, 3)
	expect_equal(ys[0], null)?
	expect_equal(ys[1], 30)?
	expect_equal(ys[2], 30)?
	expect_equal(ys[3], 40)?
}

test "Deque preserves null elements across rotate, to_list, equals, and pops" {
	var d = Deque[String?]()
	d.push_back("first")
	d.push_back(null)
	d.push_back("third")
	d.push_front(null)
	expect_equal(d.length(), 4)?

	as_list := d.to_list()
	expect_equal(as_list.length(), 4)?
	expect_equal(as_list[0], null)?
	expect_equal(as_list[1], "first")?
	expect_equal(as_list[2], null)?
	expect_equal(as_list[3], "third")?
	d.rotate(1)
	expect_equal(d.length(), 4)?

	rot1 := d.to_list()
	expect_equal(rot1[0], "first")?
	expect_equal(rot1[1], null)?
	expect_equal(rot1[2], "third")?
	expect_equal(rot1[3], null)?
	d.rotate(-2)
	expect_equal(d.length(), 4)?

	rot2 := d.to_list()
	expect_equal(rot2[0], "third")?
	expect_equal(rot2[1], null)?
	expect_equal(rot2[2], "first")?
	expect_equal(rot2[3], null)?

	var other = d.clone()
	expect_true(d == other)?
	expect_equal(d.pop_front(), "third")?
	expect_equal(d.pop_front(), null)?
	expect_equal(d.pop_back(), null)?
	expect_equal(d.pop_back(), "first")?
	expect_true(d.is_empty())?
}

test "SortedMap handles stored null values in contains, get_or, pop_first, and pop_last" {
	var m = SortedMap[String, String?]()
	m.add("a", null)
	m.add("b", "beta")
	m.add("c", null)
	expect_true(m.contains("a"))?
	expect_true(m.contains("b"))?
	expect_true(m.contains("c"))?
	expect_false(m.contains("missing"))?

	fallback String? := "fallback"
	expect_equal(m.get_or("a", fallback), null)?
	expect_equal(m.get_or("b", fallback), "beta")?
	expect_equal(m.get_or("missing", fallback), "fallback")?

	var cloned = m.clone()
	expect_true(m == cloned)?

	first := m.pop_first()
	expect_true(first != null)?

	if first != null {
		expect_equal(first.key, "a")?
		expect_equal(first.value, null)?
	}

	last := m.pop_last()
	expect_true(last != null)?

	if last != null {
		expect_equal(last.key, "c")?
		expect_equal(last.value, null)?
	}

	expect_equal(m.length(), 1)?
}

test "Map.get_or returns stored null instead of fallback" {
	var m = Map[String, String?]()
	m["present_null"] = null
	m["present_val"] = "hello"

	fallback String? := "fallback"
	expect_equal(m.get_or("present_null", fallback), null)?
	expect_equal(m.get_or("present_val", fallback), "hello")?
	expect_equal(m.get_or("absent", fallback), "fallback")?
}
