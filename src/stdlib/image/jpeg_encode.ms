import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	byte, byte_up, too_big from "@std/image/codec.ms",
	jpeg_dct_matrix, jpeg_zigzag from "@std/image/jpeg_tables.ms",
)

// ---- JPEG encoder ----

BLOCK UInt := 8
HALF_BLOCK UInt := 4
BLOCK_AREA UInt := 64
CODE_LENGTHS UInt := 16
// The example luminance and chrominance quantization tables from the JPEG standard
// (Annex K), in zigzag order, followed by the standard Huffman tables as the count of
// codes per length and the symbols in code order.
jpeg_base_luma List[UInt] := [
	16, 11, 12, 14, 12, 10, 16, 14, 13, 14, 18, 17, 16, 19, 24, 40, 26, 24, 22, 22, 24,
	49, 35, 37, 29, 40, 58, 51, 61, 60, 57, 51, 56, 55, 64, 72, 92, 78, 64, 68, 87, 69,
	55, 56, 80, 109, 81, 87, 95, 98, 103, 104, 103, 62, 77, 113, 121, 112, 100, 120, 92,
	101, 103, 99
]
jpeg_base_chroma List[UInt] := [
	17, 18, 18, 24, 21, 24, 47, 26, 26, 47, 99, 66, 56, 66, 99, 99, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
	99
]
jpeg_dc_luma_counts List[UInt] := [0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0]
jpeg_dc_chroma_counts List[UInt] := [0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0]
jpeg_dc_values List[UInt] := [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11]
jpeg_ac_luma_counts List[UInt] := [0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125]
jpeg_ac_luma_values List[UInt] := [
	1, 2, 3, 0, 4, 17, 5, 18, 33, 49, 65, 6, 19, 81, 97, 7, 34, 113, 20, 50, 129, 145,
	161, 8, 35, 66, 177, 193, 21, 82, 209, 240, 36, 51, 98, 114, 130, 9, 10, 22, 23, 24,
	25, 26, 37, 38, 39, 40, 41, 42, 52, 53, 54, 55, 56, 57, 58, 67, 68, 69, 70, 71, 72,
	73, 74, 83, 84, 85, 86, 87, 88, 89, 90, 99, 100, 101, 102, 103, 104, 105, 106, 115,
	116, 117, 118, 119, 120, 121, 122, 131, 132, 133, 134, 135, 136, 137, 138, 146, 147,
	148, 149, 150, 151, 152, 153, 154, 162, 163, 164, 165, 166, 167, 168, 169, 170, 178,
	179, 180, 181, 182, 183, 184, 185, 186, 194, 195, 196, 197, 198, 199, 200, 201, 202,
	210, 211, 212, 213, 214, 215, 216, 217, 218, 225, 226, 227, 228, 229, 230, 231, 232,
	233, 234, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250
]
jpeg_ac_chroma_counts List[UInt] := [0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119]
jpeg_ac_chroma_values List[UInt] := [
	0, 1, 2, 3, 17, 4, 5, 33, 49, 6, 18, 65, 81, 7, 97, 113, 19, 34, 50, 129, 8, 20, 66,
	145, 161, 177, 193, 9, 35, 51, 82, 240, 21, 98, 114, 209, 10, 22, 36, 52, 225, 37,
	241, 23, 24, 25, 26, 38, 39, 40, 41, 42, 53, 54, 55, 56, 57, 58, 67, 68, 69, 70, 71,
	72, 73, 74, 83, 84, 85, 86, 87, 88, 89, 90, 99, 100, 101, 102, 103, 104, 105, 106,
	115, 116, 117, 118, 119, 120, 121, 122, 130, 131, 132, 133, 134, 135, 136, 137, 138,
	146, 147, 148, 149, 150, 151, 152, 153, 154, 162, 163, 164, 165, 166, 167, 168, 169,
	170, 178, 179, 180, 181, 182, 183, 184, 185, 186, 194, 195, 196, 197, 198, 199, 200,
	201, 202, 210, 211, 212, 213, 214, 215, 216, 217, 218, 226, 227, 228, 229, 230, 231,
	232, 233, 234, 242, 243, 244, 245, 246, 247, 248, 249, 250
]

// The Huffman code and its bit length for each of the 256 possible symbols.
type JpegCodes {
	code List[UInt]
	size List[UInt]
}

fn jpeg_codes(counts, values &List[UInt]) JpegCodes {
	var code List[UInt] = [0].repeated(256)
	var size List[UInt] = [0].repeated(256)
	var next UInt = 0
	var index UInt = 0

	for length in 1..CODE_LENGTHS + 1 {
		for _slot in 0..counts[length - 1] {
			code[values[index]] = next
			size[values[index]] = length
			next += 1
			index += 1
		}

		next *= 2
	}

	return JpegCodes(code, size)
}

// A mask of the low `n` bits.
fn low_bits(n UInt) UInt {
	return ((1 << (n.to_int() or 0)) - 1).to_uint64() or 0
}

type JpegWriter {
	out BytesBuilder
	acc, count UInt
}

fn var JpegWriter.put(code, size UInt) Void {
	self.acc = (self.acc << (size.to_int() or 0)) | code
	self.count += size

	while self.count >= 8 {
		b := (self.acc >>> ((self.count - 8).to_int() or 0)) & 255
		self.out.append(byte_up(b))
		if b == 255 { self.out.append(byte(0)) }
		self.count -= 8
	}

	self.acc = self.acc & low_bits(self.count)
}

// Pads the partial byte with 1-bits, as the format requires before a marker.
fn var JpegWriter.align() Void {
	if self.count > 0 {
		self.put(low_bits(8 - self.count), 8 - self.count)
	}
}

fn bit_length(value Int) UInt {
	var v = if value < 0 { 0 - value } else { value }
	var n UInt = 0

	while v > 0 {
		n += 1
		v /= 2
	}

	return n
}

// The horizontal DCT of the 8 rows of the block at (x0, y0), row by row into `tmp`.
//
// The matrix is symmetric: row 7 - k is row k with the sign of odd columns flipped.
// So a column's sum over eight inputs is a sum over four sums (even columns) or
// four differences (odd columns) of mirrored inputs, half the multiplications.
fn jpeg_rows(plane &List[Int], stride, x0, y0 UInt) List[Int] {
	var tmp = [0].repeated(64)
	var mirror = [0].repeated(8)

	for y in 0..BLOCK {
		row := (y0 + y) * stride + x0

		for k in 0..HALF_BLOCK {
			a := plane[row + k] - 128
			b := plane[row + 7 - k] - 128
			mirror[k] = a + b
			mirror[4 + k] = a - b
		}

		for u in 0..BLOCK {
			off := (u % 2) * 4
			var sum = 0
			for k in 0..HALF_BLOCK {
				sum += jpeg_dct_matrix[k * 8 + u] * mirror[off + k]
			}
			tmp[y * 8 + u] = sum
		}
	}

	return tmp
}

// Forward DCT and quantization of the 8x8 block at (x0, y0); returns 64 levels in
// jpeg_zigzag order.
fn jpeg_forward(plane &List[Int], stride, x0, y0 UInt, quant &List[UInt]) List[Int] {
	tmp := jpeg_rows(plane, stride, x0, y0)

	// Sums (indices 0..31) and differences (32..63) of rows k and 7 - k, per column.
	var folded = [0].repeated(BLOCK_AREA)

	for k in 0..HALF_BLOCK {
		for u in 0..BLOCK {
			a := tmp[k * 8 + u]
			b := tmp[(7 - k) * 8 + u]
			folded[k * 8 + u] = a + b
			folded[32 + k * 8 + u] = a - b
		}
	}

	var levels = [0].repeated(BLOCK_AREA)

	for zi in 0..BLOCK_AREA {
		at := jpeg_zigzag[zi]
		v := at / 8
		u := at % 8
		off := (v % 2) * 32
		var sum = 0
		for k in 0..HALF_BLOCK {
			sum += jpeg_dct_matrix[k * 8 + v] * folded[off + k * 8 + u]
		}

		q := quant[zi].to_int() or 0
		half := q * 8388608
		scale := q * 16777216
		levels[zi] = (
			if sum >= 0 {
				(sum + half) / scale
			} else {
				0 - ((half - sum) / scale)
			}
		)
	}

	return levels
}

fn jpeg_emit(
	var w &JpegWriter, levels &List[Int], previous Int, dc, ac &JpegCodes
) Void {
	diff := levels[0] - previous
	size := bit_length(diff)
	w.put(dc.code[size], dc.size[size])
	if size > 0 { w.put(coded_bits(diff, size), size) }

	var run UInt = 0

	for zi in 1..BLOCK_AREA {
		v := levels[zi]

		if v == 0 {
			run += 1
		} else {
			while run > 15 {
				w.put(ac.code[240], ac.size[240])
				run -= 16
			}

			n := bit_length(v)
			symbol := run * 16 + n
			w.put(ac.code[symbol], ac.size[symbol])
			w.put(coded_bits(v, n), n)
			run = 0
		}
	}

	if run > 0 { w.put(ac.code[0], ac.size[0]) }
}

// The `size` low bits that carry `value`: negative values store their one's complement.
fn coded_bits(value Int, size UInt) UInt {
	if value >= 0 { return value.to_uint64() or 0 }
	return (value + (1 << (size.to_int() or 0)) - 1).to_uint64() or 0
}

fn put16_be(var out &BytesBuilder, value UInt) Void {
	out.append(byte_up((value >>> 8) & 255))
	out.append(byte_up(value & 255))
}

fn jpeg_marker(var out &BytesBuilder, marker UInt, body &Bytes) Void {
	out.append(byte(255))
	out.append(byte_up(marker))
	put16_be(out, body.length() + 2)
	out.append_bytes(body)
}

fn jpeg_dht(var out &BytesBuilder, class_id UInt, counts, values &List[UInt]) Void {
	var body = BytesBuilder()
	body.append(byte_up(class_id))
	for c in counts {
		body.append(byte_up(c))
	}
	for v in values {
		body.append(byte_up(v))
	}
	jpeg_marker(out, 196, body.build())
}

// Scales a base quantization table for `quality` (1 through 100) with the libjpeg
// formula, keeping each entry in 1 through 255.
fn jpeg_scaled(base &List[UInt], quality UInt) List[UInt] {
	var scale UInt = 200 - quality * 2
	if quality < 50 { scale = 5000 / quality }

	table := (0..BLOCK_AREA).map(zi => ((base[zi] * scale + 50) / 100).max(1).min(255))
	return table
}

// How `jpeg_encode` compresses: `quality` 1 through 100, 4:2:0 chroma when `quarter`,
// and the MCUs between restart markers (0 for none).
export type JpegSettings {
	// 1 (smallest file) to 100 (best quality); outside that range `jpeg_encode` returns
	// EINVAL.
	quality UInt
	// Subsample color chroma 4:2:0; gray ignores it.
	quarter Bool
	// MCUs between restart markers, 0 through 65535, or 0 for none.
	restart_interval UInt
}

// The image split into planes and the sizes that follow from the chroma layout.
type JpegPlanes {
	width, height, pw, ph, cw, unit_size, mcus_x, mcus_y UInt
	color, sub Bool
	luma, cb, cr List[Int]
}

// Stores the pixel at `at` of `pixels` as luma (and chroma for color) at plane index
// `i`.
fn var JpegPlanes.set_pixel(pixels &List[UInt8], at, i UInt) Void {
	if not self.color {
		self.luma[i] = pixels[at].to_int()
		return
	}

	r := pixels[at].to_int()
	g := pixels[at + 1].to_int()
	b := pixels[at + 2].to_int()
	self.luma[i] = (19595 * r + 38470 * g + 7471 * b + 32768) >> 16
	self.cb[i] = (0 - 11059 * r - 21709 * g + 32768 * b + 8421376) >> 16
	self.cr[i] = (32768 * r - 27439 * g - 5329 * b + 8421376) >> 16
}

fn jpeg_check(width, height, channels UInt, settings &JpegSettings) Void! {
	if channels % 2 == 0 {
		return error(Error(
			"image: JPEG cannot store alpha; convert to Rgb or Gray first",
			kind: "EINVAL"
		))
	}
	if settings.quality == 0 or settings.quality > 100 {
		return error(Error("image: JPEG quality must be 1 to 100", kind: "EINVAL"))
	}
	if settings.restart_interval > 65535 {
		return error(
			Error(
				"image: JPEG restart interval must be 0 to 65535", kind: "EINVAL"
			)
		)
	}
	if width > 65535 or height > 65535 {
		return error(too_big("JPEG dimensions are limited to 65535"))
	}
}

// Averages each 2x2 block of the full-resolution chroma `plane` (`pw` wide, `ph` tall).
fn jpeg_halved(plane &List[Int], pw, ph UInt) List[Int] {
	cw := pw / 2
	var small = [0].repeated(cw * (ph / 2))

	for y in 0..ph / 2 {
		for x in 0..cw {
			i := 2 * y * pw + 2 * x
			small[y * cw + x] = (
				(plane[i] + plane[i + 1] + plane[i + pw] + plane[i + pw + 1] + 2) / 4
			)
		}
	}

	return small
}

// Splits the pixels into luma and chroma planes, edge-replicated to whole MCUs, and
// halves the chroma when subsampling.
fn jpeg_planes(
	width, height, channels UInt, pixels &List[UInt8], quarter Bool
) JpegPlanes {
	color := channels == 3
	sub := color and quarter
	var unit_size UInt = 8
	if sub { unit_size = 16 }

	mcus_x := (width + unit_size - 1) / unit_size
	mcus_y := (height + unit_size - 1) / unit_size
	pw := mcus_x * unit_size
	ph := mcus_y * unit_size
	var chroma_area UInt = 0
	if color { chroma_area = pw * ph }

	var planes = JpegPlanes(
		width: width, height: height, pw: pw, ph: ph, cw: pw, unit_size: unit_size,
		mcus_x: mcus_x, mcus_y: mcus_y, color: color, sub: sub,
		luma: [0].repeated(pw * ph), cb: [0].repeated(chroma_area),
		cr: [0].repeated(chroma_area)
	)

	for y in 0..ph {
		for x in 0..pw {
			at := (y.min(height - 1) * width + x.min(width - 1)) * channels
			planes.set_pixel(pixels, at, y * pw + x)
		}
	}

	if sub {
		planes.cb = jpeg_halved(planes.cb, pw, ph)
		planes.cr = jpeg_halved(planes.cr, pw, ph)
		planes.cw = pw / 2
	}

	return planes
}

// A quantization table marker: `id` 0 for luma, 1 for chroma.
fn jpeg_table_marker(var out &BytesBuilder, id UInt, table &List[UInt]) Void {
	var body = BytesBuilder()
	body.append(byte_up(id))
	for q in table {
		body.append(byte_up(q))
	}
	jpeg_marker(out, 219, body.build())
}

// The start-of-frame marker: 8-bit samples, the size, and each component's sampling.
fn jpeg_frame_marker(var out &BytesBuilder, planes &JpegPlanes) Void {
	var frame = BytesBuilder()
	frame.append(byte(8))
	put16_be(frame, planes.height)
	put16_be(frame, planes.width)
	frame.append(byte(if planes.color { 3 } else { 1 }))
	frame.append(byte(1))
	frame.append(byte(if planes.sub { 34 } else { 17 }))
	frame.append(byte(0))

	if planes.color {
		for id in [2, 3] {
			frame.append(byte(id))
			frame.append(byte(17))
			frame.append(byte(1))
		}
	}

	jpeg_marker(out, 192, frame.build())
}

// The start-of-scan marker: the components and their Huffman tables.
fn jpeg_scan_marker(var out &BytesBuilder, color Bool) Void {
	var scan = BytesBuilder()
	scan.append(byte(if color { 3 } else { 1 }))
	scan.append(byte(1))
	scan.append(byte(0))

	if color {
		for id in [2, 3] {
			scan.append(byte(id))
			scan.append(byte(17))
		}
	}

	scan.append(byte(0))
	scan.append(byte(63))
	scan.append(byte(0))
	jpeg_marker(out, 218, scan.build())
}

// Everything before the entropy-coded data: signature, tables, frame and scan headers.
fn jpeg_headers(
	var out &BytesBuilder, planes &JpegPlanes, settings &JpegSettings
) Void {
	out.append(byte(255))
	out.append(byte(216))
	jpeg_marker(out, 224, Bytes([74, 70, 73, 70, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0]))
	jpeg_table_marker(out, 0, jpeg_scaled(jpeg_base_luma, settings.quality))
	if planes.color {
		jpeg_table_marker(out, 1, jpeg_scaled(jpeg_base_chroma, settings.quality))
	}
	jpeg_frame_marker(out, planes)
	jpeg_dht(out, 0, jpeg_dc_luma_counts, jpeg_dc_values)
	jpeg_dht(out, 16, jpeg_ac_luma_counts, jpeg_ac_luma_values)

	if planes.color {
		jpeg_dht(out, 1, jpeg_dc_chroma_counts, jpeg_dc_values)
		jpeg_dht(out, 17, jpeg_ac_chroma_counts, jpeg_ac_chroma_values)
	}

	if settings.restart_interval > 0 {
		var dri = BytesBuilder()
		put16_be(dri, settings.restart_interval)
		jpeg_marker(out, 221, dri.build())
	}

	jpeg_scan_marker(out, planes.color)
}

// The entropy coder: its bit writer, the previous DC level of each component, and the
// quantization and Huffman tables.
type JpegScan {
	w JpegWriter
	p_y, p_cb, p_cr Int
	q_luma, q_chroma List[UInt]
	dc_luma, ac_luma, dc_chroma, ac_chroma JpegCodes
}

// Ends the interval: pads to a byte, writes restart marker number `n`, and resets the
// DC predictions.
fn var JpegScan.restart(n UInt) Void {
	self.w.align()
	self.w.out.append(byte(255))
	self.w.out.append(byte_up(208 + n % 8))
	self.p_y = 0
	self.p_cb = 0
	self.p_cr = 0
}

// Codes the MCU at (`mx`, `my`): its luma blocks, then one block per chroma plane.
fn var JpegScan.mcu(planes &JpegPlanes, mx, my UInt) Void {
	var blocks UInt = 1
	if planes.sub { blocks = 2 }

	for by in 0..blocks {
		for bx in 0..blocks {
			levels := jpeg_forward(
				planes.luma, planes.pw, mx * planes.unit_size + bx * 8,
				my * planes.unit_size + by * 8, self.q_luma
			)
			jpeg_emit(self.w, levels, self.p_y, self.dc_luma, self.ac_luma)
			self.p_y = levels[0]
		}
	}

	if not planes.color { return }

	lb := jpeg_forward(planes.cb, planes.cw, mx * 8, my * 8, self.q_chroma)
	jpeg_emit(self.w, lb, self.p_cb, self.dc_chroma, self.ac_chroma)
	self.p_cb = lb[0]

	lr := jpeg_forward(planes.cr, planes.cw, mx * 8, my * 8, self.q_chroma)
	jpeg_emit(self.w, lr, self.p_cr, self.dc_chroma, self.ac_chroma)
	self.p_cr = lr[0]
}

fn jpeg_scan(out BytesBuilder, quality UInt) JpegScan {
	return JpegScan(
		w: JpegWriter(out, 0, 0), p_y: 0, p_cb: 0, p_cr: 0,
		q_luma: jpeg_scaled(jpeg_base_luma, quality),
		q_chroma: jpeg_scaled(jpeg_base_chroma, quality),
		dc_luma: jpeg_codes(jpeg_dc_luma_counts, jpeg_dc_values),
		ac_luma: jpeg_codes(jpeg_ac_luma_counts, jpeg_ac_luma_values),
		dc_chroma: jpeg_codes(jpeg_dc_chroma_counts, jpeg_dc_values),
		ac_chroma: jpeg_codes(jpeg_ac_chroma_counts, jpeg_ac_chroma_values)
	)
}

// Encodes baseline JPEG of `pixels`, which hold `channels` 1 (gray) or 3 (RGB) bytes
// per pixel. `settings.quarter` subsamples chroma 4:2:0, and `restart_interval` is the
// MCUs between restart markers, or 0 for none. Alpha (an even `channels`), a `quality`
// outside 1 through 100 and a `restart_interval` outside 0 through 65535 return EINVAL,
// and a width or height above 65535 returns EOVERFLOW.
export fn jpeg_encode(
	width, height, channels UInt, pixels &List[UInt8], settings &JpegSettings
) Bytes! {
	jpeg_check(width, height, channels, settings)?

	planes := jpeg_planes(width, height, channels, pixels, settings.quarter)
	var out = BytesBuilder()
	jpeg_headers(out, planes, settings)

	var scan = jpeg_scan(out, settings.quality)
	var mcu UInt = 0

	for my in 0..planes.mcus_y {
		for mx in 0..planes.mcus_x {
			interval := settings.restart_interval
			if interval > 0 and mcu > 0 and mcu % interval == 0 {
				scan.restart(mcu / interval - 1)
			}
			scan.mcu(planes, mx, my)
			mcu += 1
		}
	}

	scan.w.align()
	scan.w.out.append(byte(255))
	scan.w.out.append(byte(217))
	return ok(scan.w.out.build())
}
