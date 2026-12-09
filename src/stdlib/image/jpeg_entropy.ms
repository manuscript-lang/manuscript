import (
	Bytes from "@std/bytes.ms",
	bad from "@std/image/codec.ms",
	jpeg_zigzag from "@std/image/jpeg_tables.ms",
)

// A Huffman decoding table, indexed by code length 1 through 16.
export type JpegHuffman {
	// Whether a DHT segment defined this table.
	present Bool
	// The smallest code of each length.
	mincode List[Int]
	// The largest code of each length, or -1 when none has that length.
	maxcode List[Int]
	// The index into `values` of the first code of each length.
	valptr List[Int]
	// The symbols in code order.
	values List[Int]
}

// One image component: its sampling, quantization table and coefficients.
export type JpegComponent {
	// The id the frame header gave it.
	id Int
	// Horizontal sampling factor, 1 through 4: samples per MCU across.
	h Int
	// Vertical sampling factor, 1 through 4: samples per MCU down.
	v Int
	// The quantization table selector.
	tq Int
	// Blocks per row, padded to whole MCUs.
	blocks_wide Int
	// Block rows, padded to whole MCUs.
	blocks_high Int
	// 64 coefficients per block, natural order, quantized until the final pass.
	coef List[Int]
	// The quantization table, natural order.
	quant List[Int]
	// The previous DC level, the base for the next difference.
	pred Int
}

// The parameters of one scan: the indexes of the components it codes, its spectral
// selection `ss` through `se`, and its successive approximation bits `ah` and `al`.
export type JpegScan {
	// Indexes into the frame's components, in coding order.
	members List[Int]
	// The first zigzag position of the spectral selection.
	ss Int
	// The last zigzag position of the spectral selection.
	se Int
	// The bit position the previous scan left; 0 for a first scan.
	ah Int
	// The bit position this scan codes.
	al Int
	// Whether the frame is progressive.
	progressive Bool
}

fn jpeg_extend(value, size Int) Int {
	if size == 0 { return 0 }
	if value < (1 << (size - 1)) { return value - (1 << size) + 1 }

	return value
}

// Builds the decoding table for `counts` codes of each length 1 through 16 and the
// symbols `values`; oversubscribed counts return EBADMSG.
export fn build_huffman(counts, values List[Int]) JpegHuffman! {
	var mincode = [0].repeated(17)
	var maxcode = [-1].repeated(17)
	var valptr = [0].repeated(17)
	var code = 0
	var zi = 0

	for length in 1..17 {
		valptr[length] = zi
		mincode[length] = code
		code += counts[length - 1]
		zi += counts[length - 1]
		if counts[length - 1] > 0 { maxcode[length] = code - 1 }
		if code > (1 << length) {
			return error(bad("oversubscribed Huffman table"))
		}

		code *= 2
	}

	return ok(JpegHuffman(true, mincode, maxcode, valptr, values.clone()))
}

// A table no DHT segment has defined.
export fn empty_huffman() JpegHuffman {
	return JpegHuffman(false, List[Int](), List[Int](), List[Int](), List[Int]())
}

// The entropy-coded bit reader and the state a scan carries between blocks.
export type JpegBits {
	// The next byte to read.
	pos Int
	// The byte being consumed.
	acc Int
	// How many bits of `acc` remain.
	count Int
	// Set when the data ends, a marker interrupts it, or a code is invalid.
	failed Bool
	// Blocks still covered by the current end-of-band run.
	eobrun Int
	// The scan being decoded.
	scan JpegScan
}

// Reads the next bit of the entropy-coded data, unstuffing `FF 00`; a marker or the end
// of data sets `failed` and returns 0.
fn var JpegBits.bit(data Bytes) Int {
	if self.count == 0 {
		if self.pos >= data.length() {
			self.failed = true
			return 0
		}

		var b = data.get(self.pos).to_int()

		if b == 255 {
			next := if self.pos + 1 < data.length() {
				data.get(self.pos + 1).to_int()
			} else {
				217
			}

			if next != 0 {
				// A marker ends the entropy-coded segment; reading into it is
				// corruption.
				self.failed = true
				return 0
			}

			self.pos += 2
		} else {
			self.pos += 1
		}

		self.acc = b
		self.count = 8
	}

	self.count -= 1
	return (self.acc >>> self.count) & 1
}

// Reads `n` bits as an unsigned number, most significant first.
fn var JpegBits.take_bits(data Bytes, n Int) Int {
	var v = 0
	for i in 0..n {
		v = v * 2 + self.bit(data)
	}
	return v
}

// Decodes one symbol, or -1 after setting `failed`.
fn var JpegBits.symbol(data Bytes, table JpegHuffman) Int {
	var code = 0

	for length in 1..17 {
		code = code * 2 + self.bit(data)
		if self.failed { return -1 }
		if (
			table.maxcode[length] >= 0 and code <= table.maxcode[length]
			and code >= table.mincode[length]
		) {
			return table.values[table.valptr[length] + code - table.mincode[length]]
		}
	}

	self.failed = true
	return -1
}

// Reads a DC difference coded with `dc` into the component's running level; an invalid
// size sets `failed`.
fn var JpegBits.predict_dc(data Bytes, var comp JpegComponent, dc JpegHuffman) Void {
	t := self.symbol(data, dc)

	if t < 0 or t > 15 {
		self.failed = true
		return
	}

	comp.pred += jpeg_extend(self.take_bits(data, t), t)
}

// Reads a `size`-bit coefficient into zigzag position `zi` of the block at `base`,
// scaled by the scan's `al`; a position past 63 fails.
fn var JpegBits.coefficient(
	data Bytes, var comp JpegComponent, base, zi, size Int
) Void {
	if zi > 63 {
		self.failed = true
		return
	}

	comp.coef[base + jpeg_zigzag[zi]] = (
		jpeg_extend(self.take_bits(data, size), size) * (1 << self.scan.al)
	)
}

// The block count of an end-of-band run of class `r`.
fn var JpegBits.run_length(data Bytes, r Int) Int {
	if r == 0 { return 1 }
	return (1 << r) + self.take_bits(data, r)
}

// A sequential block: the DC difference, then run-length coded AC coefficients.
fn var JpegBits.baseline(
	data Bytes, var comp JpegComponent, base Int, dc, ac JpegHuffman
) Void {
	self.predict_dc(data, comp, dc)
	if self.failed { return }

	comp.coef[base] = comp.pred

	var zi = 1

	while zi < 64 {
		rs := self.symbol(data, ac)
		if rs < 0 { return }

		r := rs / 16
		size := rs % 16

		if size == 0 {
			if r != 15 { return }

			zi += 16
			continue
		}

		self.coefficient(data, comp, base, zi + r, size)
		if self.failed { return }

		zi += r + 1
	}
}

// A progressive first DC scan: the difference, scaled by `al`.
fn var JpegBits.dc_first(
	data Bytes, var comp JpegComponent, base Int, dc JpegHuffman
) Void {
	self.predict_dc(data, comp, dc)
	if self.failed { return }

	comp.coef[base] = comp.pred * (1 << self.scan.al)
}

// A progressive DC refinement scan: one more bit of the level.
fn var JpegBits.dc_refine(data Bytes, var comp JpegComponent, base Int) Void {
	if self.bit(data) == 1 {
		comp.coef[base] = comp.coef[base] | (1 << self.scan.al)
	}
}

// A progressive first AC scan over the band `ss` through `se`.
fn var JpegBits.ac_first(
	data Bytes, var comp JpegComponent, base Int, ac JpegHuffman
) Void {
	if self.eobrun > 0 {
		self.eobrun -= 1
		return
	}

	var zi = self.scan.ss

	while zi <= self.scan.se {
		rs := self.symbol(data, ac)
		if rs < 0 { return }

		r := rs / 16
		size := rs % 16

		if size != 0 {
			self.coefficient(data, comp, base, zi + r, size)
			if self.failed { return }

			zi += r + 1
		} else if r == 15 {
			zi += 16
		} else {
			self.eobrun = self.run_length(data, r) - 1
			return
		}
	}
}

// Adds one correction bit to the nonzero coefficient at `at`.
fn var JpegBits.refine_at(data Bytes, var comp JpegComponent, at Int) Void {
	p1 := 1 << self.scan.al
	if self.bit(data) == 1 and (comp.coef[at] & p1) == 0 {
		comp.coef[at] += if comp.coef[at] >= 0 { p1 } else { 0 - p1 }
	}
}

// Corrects nonzero coefficients from zigzag position `zi` until `skip` zero ones have
// passed; returns the position reached.
fn var JpegBits.skip_zeros(data Bytes, var comp JpegComponent, base, zi, skip Int) Int {
	var z = zi
	var left = skip

	while z <= self.scan.se {
		at := base + jpeg_zigzag[z]

		if comp.coef[at] != 0 {
			self.refine_at(data, comp, at)
		} else {
			left -= 1
			if left < 0 { break }
		}

		z += 1
	}

	return z
}

// Sets the newly nonzero coefficient at zigzag position `zi`; past 63 fails.
fn var JpegBits.place(var comp JpegComponent, base, zi, value Int) Void {
	if zi > 63 {
		self.failed = true
		return
	}

	comp.coef[base + jpeg_zigzag[zi]] = value
}

// The sign of a newly nonzero coefficient: `+1` or `-1` at the scan's bit position.
fn var JpegBits.new_level(data Bytes) Int {
	p1 := 1 << self.scan.al
	return if self.bit(data) == 1 { p1 } else { 0 - p1 }
}

// The coded runs of a refinement scan, until the band ends or an end-of-band run
// starts; returns the position reached.
fn var JpegBits.refine_runs(
	data Bytes, var comp JpegComponent, base Int, ac JpegHuffman
) Int {
	var zi = self.scan.ss

	while zi <= self.scan.se {
		rs := self.symbol(data, ac)
		if rs < 0 { return zi }

		r := rs / 16
		is_value := rs % 16 != 0

		if not is_value and r != 15 {
			self.eobrun = self.run_length(data, r)
			return zi
		}

		value := if is_value { self.new_level(data) } else { 0 }
		zi = self.skip_zeros(data, comp, base, zi, r)
		if value != 0 { self.place(comp, base, zi, value) }
		zi += 1
		if self.failed { return zi }
	}

	return zi
}

// A progressive AC refinement scan.
fn var JpegBits.ac_refine(
	data Bytes, var comp JpegComponent, base Int, ac JpegHuffman
) Void {
	var zi = self.scan.ss

	if self.eobrun == 0 {
		zi = self.refine_runs(data, comp, base, ac)
		if self.failed { return }
	}

	if self.eobrun == 0 { return }

	while zi <= self.scan.se {
		at := base + jpeg_zigzag[zi]
		if comp.coef[at] != 0 { self.refine_at(data, comp, at) }
		zi += 1
	}

	self.eobrun -= 1
}

// Decodes the block at coefficient offset `base` of `comp` with the scan's mode:
// sequential, or a progressive DC or AC pass, first or refining. Sets `failed` on
// corrupt data.
fn var JpegBits.block(
	data Bytes, var comp JpegComponent, base Int, dc, ac JpegHuffman
) Void {
	if not self.scan.progressive {
		self.baseline(data, comp, base, dc, ac)
	} else if self.scan.ss != 0 and self.scan.ah == 0 {
		self.ac_first(data, comp, base, ac)
	} else if self.scan.ss != 0 {
		self.ac_refine(data, comp, base, ac)
	} else if self.scan.ah == 0 {
		self.dc_first(data, comp, base, dc)
	} else {
		self.dc_refine(data, comp, base)
	}
}
