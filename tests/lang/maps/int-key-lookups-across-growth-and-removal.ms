// conform: tags=maps,tier-core
// conform: phase=run
import print from "@std/core.ms"

type Pt {
	x, y Int
}

// Lookups in a `Map[Int, V]` must agree with the map as it grows, loses keys and reuses
// their places, for every value size.
fn main() Int {
	var counts Map[Int, Int] = {}
	var flags Map[Int, Bool] = {}
	var small Map[Int, UInt8] = {}
	var reals Map[Int, Float] = {}
	var points Map[Int, Pt] = {}
	var total = 0

	for i in 0..3000 {
		k := (i * 7919) % 1009 - 500
		counts.update(k, 0, c => c + 1)
		flags[k] = i % 3 == 0
		small[k] = (i % 200).to_uint8() or 0
		reals[k] = i.to_float() / 4.0
		points.update(k, Pt(0, 0), p => Pt(p.x + 1, p.y + i))
	}

	for k in -600..600 {
		if counts.contains(k) { total += counts.get_or(k, 0) }
		if flags.get_or(k, false) { total += 1 }
		total += small.get_or(k, 0).to_int()
		total += reals.get_or(k, 0.0).truncate_to_int() or 0
		p := points.get_or(k, Pt(-1, -1))
		total += p.x + p.y
	}

	for k in -500..0 { counts.remove(k) }

	for i in 0..2000 { counts.update(i % 700 - 300, 100, c => c + 2) }

	var kept = 0
	for k in -700..700 { kept += counts.get_or(k, -1) }

	var empty Map[Int, Int] = {}
	print(f"{total} {kept} {counts.length()} {empty.contains(0)} {empty.get_or(3, -7)}")
	return 0
}
