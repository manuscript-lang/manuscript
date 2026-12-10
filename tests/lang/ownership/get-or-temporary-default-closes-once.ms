// conform: tags=scope-cleanup,tier-core
// conform: phase=run
// `r := xs.get_or(i, make())` names a view of the element or of the temporary default. The default lives as
// long as the name, whichever one the name views, and every resource closes once: on a
// hit, on a miss, in a loop, and when the block is left early.
type Marker {
	id UInt
}

fn move Marker.close() Void! {
	print(f"closed-{self.id}")
}

fn mk(id UInt) Marker {
	print(f"made-{id}")
	return Marker(id)
}

fn show(m &Marker) Void {
	print(f"saw-{m.id}")
}

fn list_hit() Void {
	var items = [mk(1)]
	found := items.get_or(0, mk(2))
	show(found)
	print("end-list-hit")
}

fn list_miss() Void {
	var items = [mk(3)]
	found := items.get_or(5, mk(4))
	show(found)
	print("end-list-miss")
}

fn map_hit_and_miss() Void {
	var items = Map[UInt, Marker]()
	items.add(1, mk(5))

	hit := items.get_or(1, mk(6))
	miss := items.get_or(2, mk(7))
	show(hit)
	show(miss)
	print("end-map")
}

fn in_loop() Void {
	var items = [mk(8)]
	i_end UInt := 2

	for i in 0..i_end {
		found := items.get_or(i, mk(9 + i))
		show(found)
	}

	print("end-loop")
}

fn leaves_early(stop Bool) UInt {
	var items = [mk(11)]
	found := items.get_or(0, mk(12))
	if stop {
		return found.id
	}

	missing := items.get_or(3, mk(13))
	show(missing)
	return missing.id
}

fn main() Void {
	list_hit()
	list_miss()
	map_hit_and_miss()
	in_loop()
	print(f"early-{leaves_early(true)}")
	print(f"late-{leaves_early(false)}")
}
// expect-exit: 0
// expect-stdout: made-1
// expect-stdout: made-2
// expect-stdout: saw-1
// expect-stdout: end-list-hit
// expect-stdout: closed-2
// expect-stdout: closed-1
// expect-stdout: made-3
// expect-stdout: made-4
// expect-stdout: saw-4
// expect-stdout: end-list-miss
// expect-stdout: closed-4
// expect-stdout: closed-3
// expect-stdout: made-5
// expect-stdout: made-6
// expect-stdout: made-7
// expect-stdout: saw-5
// expect-stdout: saw-7
// expect-stdout: end-map
// expect-stdout: closed-7
// expect-stdout: closed-6
// expect-stdout: closed-5
// expect-stdout: made-8
// expect-stdout: made-9
// expect-stdout: saw-8
// expect-stdout: closed-9
// expect-stdout: made-10
// expect-stdout: saw-10
// expect-stdout: closed-10
// expect-stdout: end-loop
// expect-stdout: closed-8
// expect-stdout: made-11
// expect-stdout: made-12
// expect-stdout: closed-12
// expect-stdout: closed-11
// expect-stdout: early-11
// expect-stdout: made-11
// expect-stdout: made-12
// expect-stdout: made-13
// expect-stdout: saw-13
// expect-stdout: closed-13
// expect-stdout: closed-12
// expect-stdout: closed-11
// expect-stdout: late-13
