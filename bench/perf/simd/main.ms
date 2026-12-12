// 16-lane Levenshtein: one query against 16 equal-length candidates at once. Lane k of
// every vector is candidate k, so the dynamic-programming rows are `Simd[Int16, 16]`
// and the inner step is add, min and select with no per-lane branches. `scalar` is the
// same recurrence one pair at a time.
import monotonic from "@std/time.ms"

width UInt := 16

fn min3(a, b, c UInt) UInt {
	return a.min(b).min(c)
}

fn scalar(query, cand &List[Int16], k, len UInt) UInt {
	var row List[UInt] = []
	for j in 0..len + 1 {
		row.append(j)
	}

	for i in 0..query.length() {
		var diag = row[0]
		row.set(0, i + 1)

		for j in 0..len {
			cost UInt := if query[i] == cand[j * width + k] { 0 } else { 1 }
			next := min3(diag + cost, row[j + 1] + 1, row[j] + 1)
			diag = row[j + 1]
			row.set(j + 1, next)
		}
	}

	return row[len]
}

// `cand` holds candidate k's j-th code at index j * 16 + k, so one load gives a column.
fn batch(query, cand &List[Int16], len UInt, var row &List[Int16]) Simd[Int16, 16] {
	zero := Simd[Int16, 16](fill: 0)
	one := Simd[Int16, 16](fill: 1)
	for j in 0..len + 1 {
		row.store(
			j * width, Simd[Int16, 16](fill: j.to_int_wrapping().to_int16_wrapping())
		)
	}

	for i in 0..query.length() {
		q := Simd[Int16, 16](fill: query[i])
		var diag Simd[Int16, 16] = row.load(0)
		row.store(
			0, Simd[Int16, 16](fill: (i + 1).to_int_wrapping().to_int16_wrapping())
		)

		for j in 0..len {
			column Simd[Int16, 16] := cand.load(j * width)
			up Simd[Int16, 16] := row.load((j + 1) * width)
			left Simd[Int16, 16] := row.load(j * width)
			sub := diag.add(zero.select(q.equal_lanes(column), one))
			next := sub.min(up.add(one)).min(left.add(one))
			diag = up
			row.store((j + 1) * width, next)
		}
	}

	result Simd[Int16, 16] := row.load(len * width)
	return result
}

fn main() Void {
	rounds UInt := 2000
	len UInt := 64
	var query List[Int16] = []
	var cand List[Int16] = []

	for j in 0..len {
		query.append(((j * 7 + 3) % 26).to_int_wrapping().to_int16_wrapping())
		for k in 0..width {
			cand.append(
				(
					((j + k) * 5 + k * 3) % 26
				).to_int_wrapping().to_int16_wrapping()
			)
		}
	}

	var row List[Int16] = []
	for i in 0..(len + 1) * width {
		row.append((i % 2).to_int_wrapping().to_int16_wrapping())
	}

	t0 := monotonic()
	var sum UInt = 0
	var round UInt = 0

	while round < rounds {
		for k in 0..width {
			sum += scalar(query, cand, k, len)
		}
		round += 1
	}

	t1 := monotonic()
	var vsum UInt = 0
	round = 0

	while round < rounds {
		d := batch(query, cand, len, row)
		for k in 0..width {
			vsum += d.lane(k.to_int_wrapping()).to_int().to_uint64_wrapping()
		}
		round += 1
	}

	t2 := monotonic()
	if sum != vsum {
		print(f"MISMATCH {sum} {vsum}")
	}
	print(f"checksum {sum}")
	print(f"scalar us {t1.difference(t0).nanos / 1000}")
	print(f"simd us {t2.difference(t1).nanos / 1000}")
}
