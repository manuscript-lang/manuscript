import (
	filled from "@std/collections/collections.ms",
	panic from "@std/core.ms",
)

fn make_cells() List[Int] {
	if values := filled(0, 16384) { return values }
	return panic("fill failure")
}

fn main() Int {
	var cells = make_cells()
	var next = make_cells()
	i_end UInt := 16384

	for i in 0..i_end {
		var value = 0
		if (i * 17 + i / 128 * 13) % 7 < 3 { value = 1 }
		cells.set(i, value)
	}

	side UInt := 128
	span UInt := 3

	for generation in 0..50 {
		for y in 0..side {
			for x in 0..side {
				var neighbors = 0

				for dy in 0..span {
					for dx in 0..span {
						if dx != 1 or dy != 1 {
							index := ((y + 127 + dy) % 128 * 128 + (x + 127 + dx) % 128)
							neighbors += cells[index]
						}
					}
				}

				index := y * 128 + x
				alive := (neighbors == 3 or (neighbors == 2 and cells[index] == 1))
				value := if alive { 1 } else { 0 }
				next.set(index, value)
			}
		}

		old := cells
		cells = next
		next = old
	}

	var sum = 0
	i_end UInt := 16384
	for i in 0..i_end {
		sum += cells[i]
	}
	if sum != 3914 { return panic("life checksum") }

	return 0
}
