import (
	Bytes from "@std/bytes.ms",
	bad, byte, color_mode from "@std/image/codec.ms",
	Image from "@std/image/image.ms",
	jpeg_dct_matrix, jpeg_zigzag from "@std/image/jpeg_tables.ms",
)

export HUFFMAN_LENGTHS UInt := 16
export BLOCK_COEFS UInt := 64
// A code that is absent: the largest code of a length with no codes.
export NO_CODE UInt := 18446744073709551615

// 2^n for a bit count.
fn pow2(n UInt) UInt {
	return (1 << n.to_int_wrapping()).to_uint64_wrapping()
}

// A Huffman decoding table, indexed by code length 1 through 16.
export type JpegHuffman {
	// The smallest code of each length.
	mincode List[UInt]
	// The largest code of each length, or `NO_CODE` when none has that length.
	maxcode List[UInt]
	// The index into `values` of the first code of each length.
	valptr List[UInt]
	// The symbols in code order.
	values List[UInt]
}

// One image component: its sampling, quantization table and coefficients.
export type JpegComponent {
	// The id the frame header gave it.
	id UInt
	// Horizontal sampling factor, 1 through 4: samples per MCU across.
	h UInt
	// Vertical sampling factor, 1 through 4: samples per MCU down.
	v UInt
	// The quantization table selector.
	tq UInt
	// Blocks per row, padded to whole MCUs.
	blocks_wide UInt
	// Block rows, padded to whole MCUs.
	blocks_high UInt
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
	members List[UInt]
	// The first zigzag position of the spectral selection.
	ss UInt
	// The last zigzag position of the spectral selection.
	se UInt
	// The bit position the previous scan left; 0 for a first scan.
	ah UInt
	// The bit position this scan codes.
	al UInt
	// Whether the frame is progressive.
	progressive Bool
}

fn jpeg_extend(value, size UInt) Int {
	if size == 0 { return 0 }

	whole := value.to_int_wrapping()
	if value < pow2(size - 1) { return whole - pow2(size).to_int_wrapping() + 1 }

	return whole
}

// Builds the decoding table for `counts` codes of each length 1 through 16 and the
// symbols `values`; oversubscribed counts return EBADMSG.
export fn build_huffman(counts, values List[UInt]) JpegHuffman! {
	var mincode List[UInt] = [0].repeated(HUFFMAN_LENGTHS + 1)
	var maxcode List[UInt] = [NO_CODE].repeated(HUFFMAN_LENGTHS + 1)
	var valptr List[UInt] = [0].repeated(HUFFMAN_LENGTHS + 1)
	var code UInt = 0
	var zi UInt = 0

	for length in 1..HUFFMAN_LENGTHS + 1 {
		valptr[length] = zi
		mincode[length] = code
		code += counts[length - 1]
		zi += counts[length - 1]
		if counts[length - 1] > 0 { maxcode[length] = code - 1 }
		if code > pow2(length) {
			return error(bad("oversubscribed Huffman table"))
		}

		code *= 2
	}

	return ok(JpegHuffman(mincode, maxcode, valptr, values))
}

// A table no DHT segment has defined: its `mincode` is empty.
export fn empty_huffman() JpegHuffman {
	return JpegHuffman(List[UInt](), List[UInt](), List[UInt](), List[UInt]())
}

// The entropy-coded bit reader and the state a scan carries between blocks.
export type JpegBits {
	// The next byte to read.
	pos UInt
	// The byte being consumed.
	acc UInt
	// How many bits of `acc` remain.
	count UInt
	// Set when the data ends, a marker interrupts it, or a code is invalid.
	failed Bool
	// Blocks still covered by the current end-of-band run.
	eobrun UInt
	// The scan being decoded.
	scan JpegScan
}

// Reads the next bit of the entropy-coded data, unstuffing `FF 00`; a marker or the end
// of data sets `failed` and returns 0.
fn var JpegBits.bit(data &Bytes) UInt {
	if self.count == 0 {
		if self.pos >= data.length() {
			self.failed = true
			return 0
		}

		b := data.get(self.pos).to_uint64()

		if b == 255 {
			var next UInt = 217
			if self.pos + 1 < data.length() {
				next = data.get(self.pos + 1).to_uint64()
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
	return (self.acc >>> (self.count.to_int_wrapping())) & 1
}

// Reads `n` bits as an unsigned number, most significant first.
fn var JpegBits.take_bits(data &Bytes, n UInt) UInt {
	var v UInt = 0
	for i in 0..n {
		v = v * 2 + self.bit(data)
	}
	return v
}

// Decodes one symbol, or null after setting `failed`.
fn var JpegBits.symbol(data &Bytes, table &JpegHuffman) UInt? {
	var code UInt = 0

	for length in 1..HUFFMAN_LENGTHS + 1 {
		code = code * 2 + self.bit(data)
		if self.failed { return null }
		if (
			table.maxcode[length] != NO_CODE and code <= table.maxcode[length]
			and code >= table.mincode[length]
		) {
			return table.values[table.valptr[length] + code - table.mincode[length]]
		}
	}

	self.failed = true
	return null
}

// Reads a DC difference coded with `dc` into the component's running level; an invalid
// size sets `failed`.
fn var JpegBits.predict_dc(data &Bytes, var comp &JpegComponent, dc &JpegHuffman) Void {
	t := self.symbol(data, dc)

	if t == null or t > 15 {
		self.failed = true
		return
	}

	comp.pred = (
		comp.pred.max(-1000000).min(1000000) + jpeg_extend(self.take_bits(data, t), t)
	)
}

// Sets the coefficient at zigzag position `zi` of the block at `base`; past `end`
// fails.
fn var JpegBits.place(var comp &JpegComponent, base, zi, end UInt, value Int) Void {
	if zi > end or zi > 63 {
		self.failed = true
		return
	}

	comp.coef[base + jpeg_zigzag[zi]] = value
}

// The block count of an end-of-band run of class `r`.
fn var JpegBits.run_length(data &Bytes, r UInt) UInt {
	if r == 0 { return 1 }
	return pow2(r) + self.take_bits(data, r)
}

// Decodes run-length coded AC coefficients across `from..=to`; progressive scans record
// end-of-band runs in `eobrun`.
fn var JpegBits.ac_band(
	data &Bytes, var comp &JpegComponent, base UInt, ac &JpegHuffman, progressive Bool
) Void {
	var zi UInt = if progressive { self.scan.ss } else { 1 }
	end UInt := if progressive { self.scan.se } else { BLOCK_COEFS - 1 }

	while zi <= end {
		rs := self.symbol(data, ac)
		if rs == null { return }

		r := rs / 16
		size := rs % 16

		if size != 0 {
			val := (
				jpeg_extend(self.take_bits(data, size), size)
				* pow2(self.scan.al).to_int_wrapping()
			)
			self.place(comp, base, zi + r, end, val)
			if self.failed { return }

			zi += r + 1
		} else if r == 15 {
			zi += 16
		} else {
			if progressive { self.eobrun = self.run_length(data, r) - 1 }
			return
		}
	}
}

// A sequential block: the DC difference, then run-length coded AC coefficients.
fn var JpegBits.baseline(
	data &Bytes, var comp &JpegComponent, base UInt, dc, ac &JpegHuffman
) Void {
	self.predict_dc(data, comp, dc)
	if self.failed { return }

	comp.coef[base] = comp.pred
	self.ac_band(data, comp, base, ac, false)
}

// A progressive first DC scan: the difference, scaled by `al`.
fn var JpegBits.dc_first(
	data &Bytes, var comp &JpegComponent, base UInt, dc &JpegHuffman
) Void {
	self.predict_dc(data, comp, dc)
	if self.failed { return }

	comp.coef[base] = comp.pred * (pow2(self.scan.al).to_int_wrapping())
}

// A progressive DC refinement scan: one more bit of the level.
fn var JpegBits.dc_refine(data &Bytes, var comp &JpegComponent, base UInt) Void {
	if self.bit(data) == 1 {
		comp.coef[base] = comp.coef[base] | (pow2(self.scan.al).to_int_wrapping())
	}
}

// A progressive first AC scan over the band `ss` through `se`.
fn var JpegBits.ac_first(
	data &Bytes, var comp &JpegComponent, base UInt, ac &JpegHuffman
) Void {
	if self.eobrun > 0 {
		self.eobrun -= 1
		return
	}

	self.ac_band(data, comp, base, ac, true)
}

// Adds one correction bit to the nonzero coefficient at `at`.
fn var JpegBits.refine_at(data &Bytes, var comp &JpegComponent, at UInt) Void {
	p1 := pow2(self.scan.al).to_int_wrapping()
	if self.bit(data) == 1 and (comp.coef[at] & p1) == 0 {
		comp.coef[at] += if comp.coef[at] >= 0 { p1 } else { 0 - p1 }
	}
}

// Corrects nonzero coefficients from zigzag position `zi` until `skip` zero ones have
// passed; returns the position reached.
fn var JpegBits.skip_zeros(
	data &Bytes, var comp &JpegComponent, base, zi, skip UInt
) UInt {
	var z = zi
	var left = skip

	while z <= self.scan.se {
		at := base + jpeg_zigzag[z]

		if comp.coef[at] != 0 {
			self.refine_at(data, comp, at)
		} else {
			if left == 0 { break }

			left -= 1
		}

		z += 1
	}

	return z
}

// The sign of a newly nonzero coefficient: `+1` or `-1` at the scan's bit position.
fn var JpegBits.new_level(data &Bytes) Int {
	p1 := pow2(self.scan.al).to_int_wrapping()
	return if self.bit(data) == 1 { p1 } else { 0 - p1 }
}

// The coded runs of a refinement scan, until the band ends or an end-of-band run
// starts; returns the position reached.
fn var JpegBits.refine_runs(
	data &Bytes, var comp &JpegComponent, base UInt, ac &JpegHuffman
) UInt {
	var zi UInt = self.scan.ss

	while zi <= self.scan.se {
		rs := self.symbol(data, ac)
		if rs == null { return zi }

		r := rs / 16
		size := rs % 16

		if size > 1 {
			self.failed = true
			return zi
		}

		is_value := size != 0

		if not is_value and r != 15 {
			self.eobrun = self.run_length(data, r)
			return zi
		}

		value := if is_value { self.new_level(data) } else { 0 }
		zi = self.skip_zeros(data, comp, base, zi, r)
		if value != 0 { self.place(comp, base, zi, self.scan.se, value) }
		zi += 1
		if self.failed { return zi }
	}

	return zi
}

// A progressive AC refinement scan.
fn var JpegBits.ac_refine(
	data &Bytes, var comp &JpegComponent, base UInt, ac &JpegHuffman
) Void {
	var zi UInt = self.scan.ss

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
	data &Bytes, var comp &JpegComponent, base UInt, dc, ac &JpegHuffman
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

DCT_SIZE UInt := 8
DCT_HALF UInt := 4

// Inverse-transforms the rows of the block at coefficient offset `base`:
// tmp[y][x] = sum_u M[x][u] * F[y][u], kept at scale 64. The matrix is symmetric (row
// 7 - x is row x with odd columns negated), so outputs x and 7 - x are an even part
// plus or minus an odd part: half the multiplications. `c` is scratch for one row.
fn jpeg_idct_rows(comp &JpegComponent, base UInt, var tmp, c &List[Int]) Void {
	for y in 0..DCT_SIZE {
		for u in 0..DCT_SIZE {
			coef := comp.coef[base + y * 8 + u].max(-32768).min(32767)
			c[u] = coef * comp.quant[y * 8 + u]
		}

		for x in 0..DCT_HALF {
			var even = 0
			var odd = 0

			for k in 0..DCT_HALF {
				even += jpeg_dct_matrix[x * 8 + 2 * k] * c[2 * k]
				odd += jpeg_dct_matrix[x * 8 + 2 * k + 1] * c[2 * k + 1]
			}

			tmp[y * 8 + x] = (even + odd + 32) >> 6
			tmp[y * 8 + 7 - x] = (even - odd + 32) >> 6
		}
	}
}

// Inverse-transforms the columns of `tmp` into the 8x8 samples at (`ox`, `oy`) of
// `plane`, `stride` samples wide.
fn jpeg_idct_columns(tmp &List[Int], var plane &List[UInt8], stride, ox, oy UInt) Void {
	for x in 0..DCT_SIZE {
		for y in 0..DCT_HALF {
			var even = 0
			var odd = 0

			for k in 0..DCT_HALF {
				even += jpeg_dct_matrix[y * 8 + 2 * k] * tmp[2 * k * 8 + x]
				odd += jpeg_dct_matrix[y * 8 + 2 * k + 1] * tmp[(2 * k + 1) * 8 + x]
			}

			plane[(oy + y) * stride + ox + x] = byte(
				((even + odd + 131072) >> 18) + 128
			)
			plane[(oy + 7 - y) * stride + ox + x] = byte(
				((even - odd + 131072) >> 18) + 128
			)
		}
	}
}

// Dequantizes and inverse-transforms every block of `comp` into a padded sample plane.
fn jpeg_plane(comp &JpegComponent) List[UInt8] {
	stride := comp.blocks_wide * DCT_SIZE
	var plane List[UInt8] = [0].repeated(stride * comp.blocks_high * DCT_SIZE)
	var tmp = [0].repeated(BLOCK_COEFS)
	var c = [0].repeated(DCT_SIZE)

	for by in 0..comp.blocks_high {
		for bx in 0..comp.blocks_wide {
			base := (by * comp.blocks_wide + bx) * BLOCK_COEFS
			jpeg_idct_rows(comp, base, tmp, c)
			jpeg_idct_columns(tmp, plane, stride, bx * DCT_SIZE, by * DCT_SIZE)
		}
	}

	return plane
}

// The neighbour of sample `p` the triangle filter blends with: the previous one or the
// next one, held inside the plane.
fn neighbour(p UInt, previous Bool, last UInt) UInt {
	if previous { return if p == 0 { 0 } else { p - 1 } }
	return (p + 1).min(last)
}

// One component's samples and how they stretch over the full-resolution grid.
type JpegSamples {
	plane List[UInt8]
	stride UInt
	// The component's width and height in samples.
	span List[UInt]
	// Sampling factor and frame maximum, horizontally and vertically.
	h, v, hmax, vmax UInt
	// Grid pixels per sample, horizontally and vertically.
	hr, vr UInt
	// Whether the ratios divide the sampling factors evenly.
	exact Bool
}

// Whether `sample` copies the nearest sample instead of filtering. libjpeg replicates,
// without the triangle filter, a horizontally halved plane that is two samples wide or
// less.
fn JpegSamples.replicates() Bool {
	if not self.exact or self.hr > 2 or self.vr > 2 { return true }
	if self.hr == 1 and self.vr == 1 { return true }

	return self.hr == 2 and self.span[0] <= 2
}

// Reads component sample (x, y) of the full-resolution grid. A 2:1 ratio uses libjpeg's
// triangle filter ("fancy" upsampling) so output matches libjpeg; other ratios
// replicate the nearest sample.
fn JpegSamples.sample(y, x UInt) Int {
	if self.replicates() {
		px := (if self.exact { x / self.hr.max(1) } else { x * self.h / self.hmax }).min(
			self.span[0] - 1
		)
		py := (if self.exact { y / self.vr.max(1) } else { y * self.v / self.vmax }).min(
			self.span[1] - 1
		)
		return self.plane[py * self.stride + px].to_int()
	}

	px := (x / self.hr).min(self.span[0] - 1)
	py := (y / self.vr).min(self.span[1] - 1)
	here := self.plane[py * self.stride + px].to_int()
	horiz := self.vr == 1
	even := (if horiz { x } else { y }) % 2 == 0
	near := if horiz {
		self.plane[py * self.stride + neighbour(px, even, self.span[0] - 1)].to_int()
	} else {
		self.plane[neighbour(py, even, self.span[1] - 1) * self.stride + px].to_int()
	}
	return (3 * here + near + (if even { 1 } else { 2 })) / 4
}

// Fills `row` with component samples of row `y`, `width` pixels wide.
fn JpegSamples.fill_row(y, width UInt, var row &List[Int]) Void {
	if self.exact and self.hr == 1 and self.vr == 1 {
		base := y * self.stride
		for x in 0..width {
			row[x] = self.plane[base + x].to_int()
		}
		return
	}

	if self.exact and self.hr == 2 and self.vr == 2 and self.span[0] > 2 {
		self.fill_row_fancy(y, width, row)
		return
	}

	for x in 0..width {
		row[x] = self.sample(y, x)
	}
}

// `fill_row` for 2:1 chroma in both directions, with the per-row work hoisted.
fn JpegSamples.fill_row_fancy(y, width UInt, var row &List[Int]) Void {
	last_x := self.span[0] - 1
	last_y := self.span[1] - 1
	py := (y / 2).min(last_y)
	ny := neighbour(py, y % 2 == 0, last_y)
	base := py * self.stride
	near_base := ny * self.stride

	for x in 0..width {
		px := (x / 2).min(last_x)
		odd_x := (x % 2).to_int() or 0
		nx := neighbour(px, x % 2 == 0, last_x)
		here := 3 * self.plane[base + px].to_int() + self.plane[near_base + px].to_int()
		near := 3 * self.plane[base + nx].to_int() + self.plane[near_base + nx].to_int()
		row[x] = (3 * here + near + 8 - odd_x) / 16
	}
}

fn ycc_red(y, cr Int) Int {
	return y + ((91881 * (cr - 128) + 32768) >> 16)
}

fn ycc_green(y, cb, cr Int) Int {
	return y - ((22554 * (cb - 128) + 46802 * (cr - 128) + 32768) >> 16)
}

fn ycc_blue(y, cb Int) Int {
	return y + ((116130 * (cb - 128) + 32768) >> 16)
}

// How the components become output channels.
type JpegColor {
	count UInt
	// Whether three components are YCbCr.
	ycc Bool
	// The Adobe transform byte, or `NO_CODE` without an Adobe marker.
	adobe UInt
}

// Stores the pixel with component samples `s` at `at`: one channel for gray, three for
// the rest.
fn JpegColor.store(var pixels &List[UInt8], at UInt, s &List[Int]) Void {
	match self.count.to_int_wrapping() {
		1 => { pixels[at] = byte(s[0]) }
		3 => {
			pixels[at] = byte(if self.ycc { ycc_red(s[0], s[2]) } else { s[0] })
			pixels[at + 1] = byte(
				if self.ycc {
					ycc_green(s[0], s[1], s[2])
				} else {
					s[1]
				}
			)
			pixels[at + 2] = byte(if self.ycc { ycc_blue(s[0], s[1]) } else { s[2] })
		}
		_ => self.store_cmyk(pixels, at, s)
	}
}

// Four components: Adobe CMYK/YCCK store inverted ink, so a stored value acts as its
// own transmittance.
fn JpegColor.store_cmyk(var pixels &List[UInt8], at UInt, s &List[Int]) Void {
	var t0 = s[0]
	var t1 = s[1]
	var t2 = s[2]
	var tk = s[3]

	if self.adobe == 2 {
		t0 = 255 - byte(ycc_red(s[0], s[2])).to_int()
		t1 = 255 - byte(ycc_green(s[0], s[1], s[2])).to_int()
		t2 = 255 - byte(ycc_blue(s[0], s[1])).to_int()
	}

	if self.adobe == NO_CODE {
		t0 = 255 - t0
		t1 = 255 - t1
		t2 = 255 - t2
		tk = 255 - tk
	}

	pixels[at] = byte(t0 * tk / 255)
	pixels[at + 1] = byte(t1 * tk / 255)
	pixels[at + 2] = byte(t2 * tk / 255)
}

// Whether three components are YCbCr: unless Adobe says RGB, or the ids spell "RGB"
// without a JFIF marker.
fn jpeg_is_ycc(comps &List[JpegComponent], adobe UInt, jfif Bool) Bool {
	if comps.length() != 3 or adobe == 0 { return false }
	return not (
		comps[0].id == 82 and comps[1].id == 71 and comps[2].id == 66 and not jfif
	)
}

// The samples of each component with their stretch over the `hmax` by `vmax` grid.
fn jpeg_samples(
	comps &List[JpegComponent], width, height, hmax, vmax UInt
) List[JpegSamples] {
	return comps.map(
		c => JpegSamples(
			jpeg_plane(c), c.blocks_wide * DCT_SIZE,
			[(width * c.h + hmax - 1) / hmax, (height * c.v + vmax - 1) / vmax], c.h,
			c.v, hmax, vmax, hmax / c.h, vmax / c.v, hmax % c.h == 0 and vmax % c.v == 0
		)
	)
}

/*
Converts decoded components to pixels: dequantizes and inverse-transforms each, upsamples
subsampled ones like libjpeg, and converts YCbCr, CMYK and YCCK to gray (one component)
or RGB. `adobe` is the Adobe transform byte, or `NO_CODE` without one; `jfif` says a JFIF marker
was present.
*/
export fn jpeg_raster(
	comps &List[JpegComponent], width, height, adobe UInt, jfif Bool
) Image {
	var hmax UInt = 1
	var vmax UInt = 1

	for c in comps {
		hmax = hmax.max(c.h)
		vmax = vmax.max(c.v)
	}

	samples := jpeg_samples(comps, width, height, hmax, vmax)
	count := comps.length()
	color := JpegColor(count, jpeg_is_ycc(comps, adobe, jfif), adobe)
	var m UInt = 3
	if count == 1 { m = 1 }

	var pixels List[UInt8] = [0].repeated(width * height * m)
	var s = [0, 0, 0, 0]
	var rows = comps.map(c => [0].repeated(width))

	for y in 0..height {
		for c in 0..count {
			samples[c].fill_row(y, width, rows[c])
		}

		for x in 0..width {
			for c in 0..count {
				s[c] = rows[c][x]
			}
			color.store(pixels, (y * width + x) * m, s)
		}
	}

	return Image(width, height, color_mode(m), pixels)
}
