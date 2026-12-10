// conform: tags=lists,tier-core
// conform: phase=run
// conform: origin=lent-collection-views
// `List.slice` and `Map.keys`/`values` lend their receiver: used in place they copy nothing, and
// a `.clone()` keeps an independent copy even when the receiver changes or dies
// afterwards.
type Page {
	rows List[Int]
	names List[String]
}

fn total(xs &List[Int]) Int {
	var s = 0
	for x in xs {
		s += x
	}
	return s
}

fn window(xs &List[Int], a, b UInt) Int {
	return total(xs.slice(a, b).get())
}

fn keep_window(xs &List[Int], a, b UInt) List[Int] {
	return xs.slice(a, b).get().clone()
}

fn names_of(m &Map[String, Int]) List[String] {
	return m.keys().clone()
}

export fn main() Int {
	var xs = [1, 2, 3, 4, 5, 6, 7, 8]
	print(window(xs, 2, 5))
	print(window(xs, 5, 8))
	print(xs.slice(3, 9).is_ok())

	kept := keep_window(xs, 1, 4)
	xs.set(1, 100)
	xs.set(2, 200)
	print(kept)
	print(xs.slice(0, 0).get().length())

	var m = Map[String, Int]()
	m["alpha is a longer string than inline"] = 1
	m["beta is a longer string than inline too"] = 20

	names := names_of(m)
	m["gamma is a longer string than inline as well"] = 300
	print(names.sorted())
	print(total(m.values().clone()))

	var longest = 0
	for k in m.keys() {
		longest = longest.max(k.length().to_int() or 0)
	}
	print(longest)

	longer := m.values().clone()
	m["alpha is a longer string than inline"] = 7
	print(total(longer))

	page := Page(xs.slice(1, 3).get().clone(), m.keys().clone())
	xs.set(1, 0)
	print(page.rows)
	print(page.names.length())

	var windows = List[List[Int]]()
	i_end UInt := 3
	for i in 0..i_end {
		windows.append(xs.slice(i, i + 2).get().clone())
	}
	xs.set(0, -1)
	print(windows)

	rows := "first row is longer than inline\nsecond row is longer than inline\nthird row is longer than inline".split(
		"\n"
	)

	for row in rows.slice(1, rows.length()).get() {
		if row == "" { continue }

		print(row.length())
	}

	print(rows[0])
	return 0
}
// expect-exit: 0
// expect-stdout: 12
// expect-stdout: 21
// expect-stdout: false
// expect-stdout: [2, 3, 4]
// expect-stdout: 0
// expect-stdout: [alpha is a longer string than inline, beta is a longer string than inline too]
// expect-stdout: 321
// expect-stdout: 44
// expect-stdout: 321
// expect-stdout: [100, 200]
// expect-stdout: 3
// expect-stdout: [[1, 0], [0, 200], [200, 4]]
// expect-stdout: 32
// expect-stdout: 31
// expect-stdout: first row is longer than inline
