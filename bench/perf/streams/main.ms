import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Source, stdout from "@std/io/io.ms",
	filter, lines, map, take from "@std/io/steps.ms",
	collect, fold, from_bytes, from_list from "@std/io/streams.ms",
	Instant, monotonic from "@std/time.ms",
)

// ns per item for stream pipelines against the loops they replace. One line per case:
// `name ns checksum`.

fn say(text String) Void {
	void stdout().write(text.clone())
}

fn report(name String, n Int, start Instant, sum Int) Void {
	ns := monotonic().difference(start).to_nanoseconds()
	say(f"{name} {ns.to_float() / n.to_float()} {sum}\n")
}

// A list as a `Source`, read by index.
type ListSource {
	items List[Int]
	at UInt
}

fn var ListSource.next() Int?! {
	if self.at >= self.items.length() { return ok(null) }

	v := self.items[self.at]
	self.at += 1
	return ok(v)
}

fn move ListSource.close() Void! {
	return ok()
}

// `f` over another `Source`, called through the interface.
type MapSource {
	up Source[Int]
	f fn(Int) Int
}

fn var MapSource.next() Int?! {
	step := self.up.next()?
	if step != null { return ok(self.f(step)) }

	return ok(null)
}

fn move MapSource.close() Void! {
	return self.up.close()
}

fn plain(xs List[Int]) Int {
	var total = 0
	for x in xs {
		total += x + 1
	}
	return total
}

fn drain(move source Source[Int]) Int! {
	var s = source
	var total = 0

	while true {
		step := s.next()?

		if step != null {
			total += step
		} else {
			break
		}
	}

	return ok(total)
}

fn stdlib_map(xs List[Int]) Int! {
	var total = 0
	for item in map(from_list(xs.clone()), x => x + 1) {
		total += item
	}
	return ok(total)
}

fn stdlib_map3(xs List[Int]) Int! {
	var total = 0
	for item in (
		map(map(map(from_list(xs.clone()), x => x + 1), x => x * 3), x => x - 2)
	) {
		total += item
	}
	return ok(total)
}

fn stdlib_collect(xs List[Int]) Int! {
	all := collect(map(from_list(xs.clone()), x => x + 1), null)?
	return ok(all.length().to_int() or 0)
}

fn plain_filter(xs List[Int]) Int {
	var total = 0
	for x in xs {
		if x % 2 == 0 {
			total += x
		}
	}
	return total
}

fn stdlib_filter(xs List[Int]) Int! {
	var total = 0
	for item in filter(from_list(xs.clone()), x => x % 2 == 0) {
		total += item
	}
	return ok(total)
}

fn plain_take(xs List[Int], count UInt) Int {
	var total = 0
	var seen UInt = 0

	for x in xs {
		if seen >= count { break }

		total += x
		seen += 1
	}

	return total
}

fn stdlib_take(xs List[Int], count UInt) Int! {
	var total = 0
	for item in take(from_list(xs.clone()), count) {
		total += item
	}
	return ok(total)
}

fn stdlib_fold(xs List[Int]) Int! {
	return fold(from_list(xs.clone()), 0, (total, x) => total + x)
}

fn hand_lines(data Bytes) Int! {
	var count UInt = 0
	var at UInt = 0

	while true {
		end := data.index_of_byte(10, at)

		if end != null {
			line := data.slice(at, end)?
			text := line.decode_utf8()
			if text != null { count += text.length() }
			at = end + 1
		} else {
			break
		}
	}

	return ok(count.to_int() or 0)
}

fn stdlib_lines(data Bytes) Int! {
	var count UInt = 0
	for line in lines(from_bytes(data.clone())) {
		count += line.length()
	}
	return ok(count.to_int() or 0)
}

fn main() Void {
	n := 5000000
	half := (n / 2).to_uint64() or 0
	var xs = List[Int]()
	for i in 0..n {
		xs.append(i)
	}

	var t = monotonic()
	report("for-list", n, t, plain(xs))

	a := xs.clone()
	t = monotonic()
	report("source-list", n, t, drain(ListSource(a, 0)).get_or(-1))

	b := xs.clone()
	t = monotonic()
	report(
		"source-map", n, t, drain(MapSource(ListSource(b, 0), x => x + 1)).get_or(-1)
	)

	c := xs.clone()
	t = monotonic()
	report("stream-map", n, t, stdlib_map(c).get_or(-1))

	d := xs.clone()
	t = monotonic()
	report("stream-map3", n, t, stdlib_map3(d).get_or(-1))

	e := xs.clone()
	t = monotonic()
	report("stream-collect", n, t, stdlib_collect(e).get_or(-1))
	t = monotonic()
	report("for-filter", n, t, plain_filter(xs))

	g := xs.clone()
	t = monotonic()
	report("stream-filter", n, t, stdlib_filter(g).get_or(-1))
	t = monotonic()
	report("for-take", n, t, plain_take(xs, half))

	h := xs.clone()
	t = monotonic()
	report("stream-take", n / 2, t, stdlib_take(h, half).get_or(-1))

	k := xs.clone()
	t = monotonic()
	report("stream-fold", n, t, stdlib_fold(k).get_or(-1))

	var builder = BytesBuilder()
	rows := 1000000
	for i in 0..rows {
		builder.append_bytes(f"line number {i} of the log\n".to_bytes())
	}

	data := builder.build()
	t = monotonic()
	report("hand-lines", rows, t, hand_lines(data).get_or(-1))

	f := data.clone()
	t = monotonic()
	report("stream-lines", rows, t, stdlib_lines(f).get_or(-1))
}
