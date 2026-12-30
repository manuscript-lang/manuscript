import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Crc32, crc32 from "@std/data/checksum.ms",
	bad, byte, byte_up, color_mode, pixel_count, too_big,
	unsupported from "@std/image/codec.ms",
	Image from "@std/image/image.ms",
	CompressionFormat, compress, decompress from "@std/io/archive.ms",
	wrapping_add, wrapping_subtract from "@std/math/bits.ms",
)

// ---- PNG ----

RGB_CHANNELS UInt := 3
CHUNK_IHDR UInt := 1229472850
CHUNK_PLTE UInt := 1347179589
CHUNK_TRNS UInt := 1951551059
CHUNK_IDAT UInt := 1229209940
CHUNK_IEND UInt := 1229278788

// The seven Adam7 passes as [x start, y start, x step, y step]; non-interlaced is one
// pass.
fn png_passes(interlaced Bool) List[List[UInt]] {
	if not interlaced { return [[0, 0, 1, 1]] }
	return [
		[0, 0, 8, 8], [4, 0, 8, 8], [0, 4, 4, 8], [2, 0, 4, 4], [0, 2, 2, 4],
		[1, 0, 2, 2], [0, 1, 1, 2]
	]
}

// The color type of an image header.
enum PngColor {
	Gray
	Rgb
	Indexed
	GrayAlpha
	Rgba
}

fn png_color(code Int) PngColor? {
	return match code {
		0 => PngColor.Gray
		2 => PngColor.Rgb
		3 => PngColor.Indexed
		4 => PngColor.GrayAlpha
		6 => PngColor.Rgba
		_ => null
	}
}

fn png_color_at(data &Bytes, body UInt) PngColor! {
	code := data.get(body + 9).to_int()
	color := png_color(code)
	if color == null { return error(bad(f"PNG color type {code} is not valid")) }

	return ok(color)
}

fn png_channels(color PngColor) UInt {
	return match color {
		Gray | Indexed => 1
		Rgb => 3
		GrayAlpha => 2
		Rgba => 4
	}
}

// The total filtered byte count of the image, summed over its passes: each row adds
// one filter byte to its packed pixel bytes.
fn png_raw_size(width, height, bits_per_pixel UInt, interlaced Bool) UInt {
	var total UInt = 0

	for pass in png_passes(interlaced) {
		pw := (width + pass[2] - 1 - pass[0]) / pass[2]
		ph := (height + pass[3] - 1 - pass[1]) / pass[3]
		if pw != 0 and ph != 0 {
			total += ph * (1 + (pw * bits_per_pixel + 7) / 8)
		}
	}

	return total
}

fn paeth(a, b, c UInt) UInt {
	ia := a.to_int_wrapping()
	ib := b.to_int_wrapping()
	ic := c.to_int_wrapping()
	pa := abs_diff_int(ib, ic)
	pb := abs_diff_int(ia, ic)
	pc := abs_diff_int(wrapping_add(ia, ib), ic << 1)
	if pa <= pb and pa <= pc { return a }
	if pb <= pc { return b }

	return c
}

fn abs_diff_int(a, b Int) Int {
	d := wrapping_subtract(a, b)
	return if d < 0 { wrapping_subtract(0, d) } else { d }
}

// What the chunks of a PNG say: the header fields, the palette and transparency
// bytes, the joined pixel data, and where the chunk walk stands.
type PngInfo {
	width, height, depth UInt = 0
	color PngColor = PngColor.Gray
	interlaced Bool = false
	palette, transparency List[UInt] = []
	idat BytesBuilder = BytesBuilder()
	have_header, have_end, idat_seen, idat_closed Bool = false
}

// One chunk's place in the file: where it starts, where its body starts, the body
// length, and its four-letter type as a number.
type Chunk {
	at, body, length, kind UInt
}

PNG_MAGIC Bytes := Bytes([137, 80, 78, 71, 13, 10, 26, 10])

fn png_signature(data &Bytes) Void! {
	if data.length() < 33 { return error(bad("truncated PNG")) }
	if not data.starts_with(PNG_MAGIC) { return error(bad("not a PNG signature")) }
}

fn png_bytes(data &Bytes, chunk &Chunk) List[UInt] {
	return (0..chunk.length).map(i => data.get(chunk.body + i).to_uint64())
}

fn png_dimensions_ok(width, height UInt) Bool {
	return width != 0 and height != 0 and width <= 2147483647 and height <= 2147483647
}

fn png_interlaced(data &Bytes, body UInt) Bool! {
	method := data.get(body + 12).to_int()
	if method > 1 { return error(bad(f"PNG interlace method {method}")) }

	return ok(method == 1)
}

// Reads the color type, the compression and filter methods and the interlace method
// of the header at `body`.
fn png_header_modes(var info &PngInfo, data &Bytes, body UInt) Void! {
	info.color = png_color_at(data, body)?
	if data.get(body + 10) != 0 or data.get(body + 11) != 0 {
		return error(unsupported("PNG compression or filter method"))
	}

	info.interlaced = png_interlaced(data, body)?
}

// Reads the `IHDR` chunk into `info`.
fn png_header_chunk(
	var info &PngInfo, data &Bytes, chunk &Chunk, max_pixels UInt?
) Void! {
	body := chunk.body
	if info.have_header or chunk.length != 13 {
		return error(bad("bad PNG header chunk"))
	}

	info.width = data.uint32_be(body)?.to_uint64()
	info.height = data.uint32_be(body + 4)?.to_uint64()
	info.depth = data.get(body + 8).to_uint64()
	png_header_modes(info, data, body)?
	if not png_dimensions_ok(info.width, info.height) {
		return error(bad("PNG dimensions out of range"))
	}

	// Reject oversized images from the header alone, before reading any further.
	void pixel_count(info.width, info.height, max_pixels)?
	info.have_header = true
}

fn png_trns_chunk(var info &PngInfo, data &Bytes, chunk &Chunk) Void! {
	if info.idat_seen { return error(bad("PNG transparency after pixel data")) }
	if info.color == PngColor.GrayAlpha or info.color == PngColor.Rgba {
		return error(bad("PNG transparency chunk not allowed for alpha color type"))
	}
	if info.color == PngColor.Gray and chunk.length != 2 {
		return error(bad("bad PNG gray transparency chunk length"))
	}
	if info.color == PngColor.Rgb and chunk.length != 6 {
		return error(bad("bad PNG RGB transparency chunk length"))
	}

	info.transparency = png_bytes(data, chunk)
}

// Takes the palette, transparency or pixel-data chunk into `info`.
fn png_data_chunk(var info &PngInfo, data &Bytes, chunk &Chunk) Void! {
	if chunk.kind == CHUNK_PLTE {
		if (
			info.idat_seen or chunk.length % 3 != 0 or chunk.length == 0
			or chunk.length > 768
		) {
			return error(bad("bad PNG palette"))
		}

		info.palette = png_bytes(data, chunk)
		return ok(void)
	}

	if chunk.kind == CHUNK_TRNS { return png_trns_chunk(info, data, chunk) }
	if info.idat_closed {
		return error(bad("PNG pixel data chunks are not contiguous"))
	}

	info.idat_seen = true
	info.idat.append_bytes(data.view(chunk.body, chunk.body + chunk.length))
}

// Takes one chunk into `info`; an unknown critical chunk is unsupported.
fn png_apply(var info &PngInfo, data &Bytes, chunk &Chunk, max_pixels UInt?) Void! {
	kind := chunk.kind
	if kind == CHUNK_IHDR { return png_header_chunk(info, data, chunk, max_pixels) }
	if kind == CHUNK_PLTE or kind == CHUNK_TRNS or kind == CHUNK_IDAT {
		return png_data_chunk(info, data, chunk)
	}

	if kind == CHUNK_IEND {
		info.have_end = true
	} else if (kind >>> 29) & 1 == 0 {
		return error(unsupported("critical PNG chunk"))
	}
}

// Reads the chunk at `at`, checks its frame and checksum, applies it, and returns where
// the next chunk starts.
fn png_chunk_step(var info &PngInfo, data &Bytes, at UInt, max_pixels UInt?) UInt! {
	if data.length() - at < 12 { return error(bad("truncated PNG chunk")) }

	length := data.uint32_be(at).get_or(0).to_uint64()
	if length > data.length() - at - 12 {
		return error(bad("PNG chunk longer than the file"))
	}

	chunk := Chunk(
		at: at, body: at + 8, length: length,
		kind: data.uint32_be(at + 4).get_or(0).to_uint64()
	)
	crc := crc32(data.view(at + 4, chunk.body + length)).to_uint64()
	if data.uint32_be(chunk.body + length).get_or(0).to_uint64() != crc {
		return error(bad("PNG chunk checksum mismatch"))
	}
	if not info.have_header and chunk.kind != CHUNK_IHDR {
		return error(bad("PNG must start with IHDR"))
	}

	if chunk.kind != CHUNK_IDAT and info.idat_seen { info.idat_closed = true }
	png_apply(info, data, chunk, max_pixels)?
	return ok(chunk.body + length + 4)
}

// Whether `depth` is allowed for `color`.
fn png_depth_valid(color PngColor, depth UInt) Bool {
	if depth == 8 { return true }
	if depth == 16 { return color != PngColor.Indexed }
	if depth == 1 or depth == 2 or depth == 4 {
		return color == PngColor.Gray or color == PngColor.Indexed
	}

	return false
}

// Checks that the chunks of `info` form a complete, consistent image.
fn png_check(info &PngInfo) Void! {
	if not info.have_end or not info.idat_seen {
		return error(bad("truncated PNG: missing IDAT or IEND"))
	}
	if not png_depth_valid(info.color, info.depth) {
		return error(bad(f"PNG color type cannot have bit depth {info.depth}"))
	}
	if info.color == PngColor.Indexed and info.palette.is_empty() {
		return error(bad("indexed PNG without a palette"))
	}
	if (
		info.color == PngColor.Indexed
		and info.transparency.length() * 3 > info.palette.length()
	) {
		return error(bad("PNG transparency exceeds palette size"))
	}
}

// Walks every chunk and checks that the file is complete and consistent.
fn png_read(data &Bytes, max_pixels UInt?) PngInfo! {
	png_signature(data)?

	var info = PngInfo()
	var at UInt = 8
	while at < data.length() and not info.have_end {
		at = png_chunk_step(info, data, at, max_pixels)?
	}
	png_check(info)?
	return ok(info)
}

// The channels of an output pixel: a `tRNS` chunk adds alpha to gray, RGB and indexed
// images.
fn png_out_channels(color PngColor, keyed Bool) UInt {
	return match color {
		Gray => if keyed { 2 } else { 1 }
		Rgb | Indexed => if keyed { 4 } else { 3 }
		GrayAlpha => 2
		Rgba => 4
	}
}

fn unfilter_sub(raw &Bytes, base, n, step UInt, var cur &List[UInt]) Void {
	first := if step < n { step } else { n }
	for i in 0..first { cur.append(raw.get(base + i).to_uint64()) }
	for i in first..n {
		cur.append((raw.get(base + i).to_uint64() + cur[i - step]) & 255)
	}
}

fn unfilter_avg(
	raw &Bytes, base UInt, prev &List[UInt], step UInt, var cur &List[UInt]
) Void {
	n := prev.length()
	first := if step < n { step } else { n }
	for i in 0..first {
		cur.append((raw.get(base + i).to_uint64() + (prev[i] >> 1)) & 255)
	}
	for i in first..n {
		cur.append(
			(
				raw.get(base + i).to_uint64() + ((cur[i - step] + prev[i]) >> 1)
			) & 255
		)
	}
}

fn unfilter_paeth(
	raw &Bytes, base UInt, prev &List[UInt], step UInt, var cur &List[UInt]
) Void {
	n := prev.length()
	first := if step < n { step } else { n }
	for i in 0..first {
		cur.append((raw.get(base + i).to_uint64() + prev[i]) & 255)
	}
	for i in first..n {
		cur.append(
			(
				raw.get(base + i).to_uint64()
				+ paeth(cur[i - step], prev[i], prev[i - step])
			) & 255
		)
	}
}

// Undoes the row filter: `raw` holds the filtered row after its filter byte at `pos`.
fn png_unfilter(raw &Bytes, pos UInt, prev &List[UInt], step UInt) List[UInt]! {
	filter := raw.get(pos).to_uint64()
	if filter > 4 { return error(bad(f"PNG filter type {filter}")) }

	n := prev.length()
	var cur = List[UInt](reserve: n)
	base := pos + 1

	if filter == 0 {
		for i in 0..n { cur.append(raw.get(base + i).to_uint64()) }
	} else if filter == 1 {
		unfilter_sub(raw, base, n, step, cur)
	} else if filter == 2 {
		for i in 0..n {
			cur.append((raw.get(base + i).to_uint64() + prev[i]) & 255)
		}
	} else if filter == 3 {
		unfilter_avg(raw, base, prev, step, cur)
	} else {
		unfilter_paeth(raw, base, prev, step, cur)
	}

	return ok(cur)
}

// The largest sample value of `depth` bits.
fn depth_top(depth UInt) UInt {
	return ((1 << depth.to_int_wrapping()).to_uint64_wrapping()) - 1
}

// The palette or gray sample at pixel `px` of a row of packed samples.
fn png_sample(cur &List[UInt], px, depth UInt) UInt {
	if depth == 16 { return cur[px * 2] * 256 + cur[px * 2 + 1] }
	if depth == 8 { return cur[px] }

	bit := px * depth
	shift := (8 - depth - bit % 8).to_int() or 0
	return (cur[bit / 8] >>> shift) & depth_top(depth)
}

// Writes the palette entry `v` (and its alpha) at `out`.
fn png_indexed_pixel(info &PngInfo, v, out UInt, var pixels &List[UInt8]) Void! {
	if v * 3 + 2 >= info.palette.length() {
		return error(bad(f"PNG palette index {v} out of range"))
	}

	pixels[out] = byte_up(info.palette[v * 3])
	pixels[out + 1] = byte_up(info.palette[v * 3 + 1])
	pixels[out + 2] = byte_up(info.palette[v * 3 + 2])
	if info.transparency.is_empty() { return ok(void) }

	pixels[out + 3] = byte_up(
		if v < info.transparency.length() { info.transparency[v] } else { 255 }
	)
}

// Writes the gray sample `v` (and the alpha a `tRNS` color key gives) at `out`.
fn png_gray_pixel(info &PngInfo, v, out UInt, var pixels &List[UInt8]) Void {
	top := depth_top(info.depth)
	pixels[out] = byte_up(
		if info.depth == 16 { v / 256 } else if info.depth == 8 { v } else { v * 255 / top }
	)
	if info.transparency.is_empty() { return }

	opaque := if info.transparency.length() >= 2 {
		v != info.transparency[0] * 256 + info.transparency[1]
	} else {
		true
	}
	pixels[out + 1] = byte(if opaque { 255 } else { 0 })
}

// Writes a gray+alpha, RGB or RGBA pixel, taking the high byte of 16-bit samples.
fn png_color_pixel(
	info &PngInfo, cur &List[UInt], px, out UInt, var pixels &List[UInt8]
) Void {
	samples := png_channels(info.color)
	width_bytes := info.depth / 8
	for ch in 0..samples {
		pixels[out + ch] = byte_up(cur[(px * samples + ch) * width_bytes])
	}
	if info.color == PngColor.Rgb and not info.transparency.is_empty() {
		pixels[out + 3] = byte(if png_keyed_out(info, cur, px) { 0 } else { 255 })
	}
}

// Whether the RGB pixel `px` equals the `tRNS` color key.
fn png_keyed_out(info &PngInfo, cur &List[UInt], px UInt) Bool {
	if info.transparency.length() < 6 { return false }

	for ch in 0..RGB_CHANNELS {
		at := px * 3 + ch
		sample := if info.depth == 16 {
			cur[at * 2] * 256 + cur[at * 2 + 1]
		} else {
			cur[at]
		}
		if sample != info.transparency[ch * 2] * 256 + info.transparency[ch * 2 + 1] {
			return false
		}
	}

	return true
}

// Writes pixel `px` of the unfiltered row `cur` at `out`.
fn png_pixel(
	info &PngInfo, cur &List[UInt], px, out UInt, var pixels &List[UInt8]
) Void! {
	if info.color == PngColor.Indexed {
		return png_indexed_pixel(info, png_sample(cur, px, info.depth), out, pixels)
	}

	if info.color == PngColor.Gray {
		png_gray_pixel(info, png_sample(cur, px, info.depth), out, pixels)
		return ok(void)
	}

	png_color_pixel(info, cur, px, out, pixels)
}

fn is_direct_png_pass(info &PngInfo, pass &List[UInt]) Bool {
	return (
		pass[2] == 1 and info.depth == 8 and info.color != PngColor.Indexed
		and info.transparency.is_empty()
	)
}

// The unfiltered output being built: the inflated rows, how far they are read, and the
// pixels written so far.
type PngOutput {
	raw Bytes
	pos, channels UInt
	pixels List[UInt8]
}

// Decodes one interlace pass `[x start, y start, x step, y step]` into the pixels.
fn var PngOutput.pass(info &PngInfo, pass &List[UInt]) Void! {
	pw := (info.width + pass[2] - 1 - pass[0]) / pass[2]
	ph := (info.height + pass[3] - 1 - pass[1]) / pass[3]
	if pw == 0 or ph == 0 { return ok(void) }

	bits_per_pixel := png_channels(info.color) * info.depth
	row_bytes := (pw * bits_per_pixel + 7) / 8
	step := if bits_per_pixel >= 8 { bits_per_pixel / 8 } else { 1 }
	direct := is_direct_png_pass(info, pass)
	var prev List[UInt] = [0].repeated(row_bytes)

	for row in 0..ph {
		cur := png_unfilter(self.raw, self.pos, prev, step)?
		self.pos += 1 + row_bytes

		y := pass[1] + row * pass[3]

		if direct {
			row_out := (y * info.width + pass[0]) * self.channels
			for i in 0..row_bytes {
				self.pixels[row_out + i] = cur[i].to_uint8_wrapping()
			}
		} else {
			for px in 0..pw {
				at := (y * info.width + pass[0] + px * pass[2]) * self.channels
				png_pixel(info, cur, px, at, self.pixels)?
			}
		}

		prev = cur
	}
}

// The pixels written, handed to the caller.
fn move PngOutput.take_pixels() List[UInt8] {
	return self.pixels
}

// Decodes any PNG color type, bit depth and interlacing into an 8-bit raster; 16-bit
// samples keep their high byte. Indexed images expand to RGB, and a `tRNS` chunk adds
// alpha to gray, RGB and indexed images. Malformed data, including a bad chunk
// checksum, returns EBADMSG. An unsupported feature, such as an unknown critical chunk,
// returns ENOTSUP, and dimensions past `max_pixels` or the hard ceiling return
// EOVERFLOW.
export fn decode_png(data &Bytes, max_pixels UInt?) Image! {
	var info = png_read(data, max_pixels)?
	count := pixel_count(info.width, info.height, max_pixels)?
	bits_per_pixel := png_channels(info.color) * info.depth
	expected := png_raw_size(info.width, info.height, bits_per_pixel, info.interlaced)

	// The inflate budget is the size the header implies, so a bomb stops at that bound.
	idat := info.idat
	info.idat = BytesBuilder()

	raw := decompress(idat.build(), CompressionFormat.Zlib, expected)?
	if raw.length() != expected {
		return error(
			bad(
				f"PNG pixel data is {raw.length()} bytes, expected {expected}"
			)
		)
	}

	m := png_out_channels(info.color, not info.transparency.is_empty())
	var out = PngOutput(raw: raw, pos: 0, channels: m, pixels: [0].repeated(count * m))
	for pass in png_passes(info.interlaced) {
		out.pass(info, pass)?
	}
	return ok(Image(info.width, info.height, color_mode(m), out.take_pixels()))
}

fn png_chunk(var out &BytesBuilder, kind &String, body &Bytes) Void {
	out.append_uint32_be(body.length().to_uint32_wrapping())

	tag := kind.view_bytes()
	out.append_bytes(tag)
	out.append_bytes(body)

	var sum = Crc32()
	sum.update(tag)
	sum.update(body)
	out.append_uint32_be(sum.value())
}

// The cost of a residual in the filter choice: its distance from zero modulo 256.
fn delta_cost(x, pred Int) Int {
	r := wrapping_subtract(x, pred).to_uint64_wrapping() & 255
	return (if r < 128 { r } else { 256 - r }).to_int_wrapping()
}

// Byte offsets and geometry of one scanline being filtered against its predecessor.
type PngRow {
	row_base, prev_base, n, step UInt
}

// Picks the PNG filter type (0..4) whose residuals have the smallest absolute sum
// in a single pass over the row.
fn best_png_filter(row, prev &List[UInt8], span PngRow) UInt {
	var c0 = 0
	var c1 = 0
	var c2 = 0
	var c3 = 0
	var c4 = 0
	first := if span.step < span.n { span.step } else { span.n }

	for i in 0..first {
		x := row[span.row_base + i].to_int()
		u := prev[span.prev_base + i].to_int()
		k0 := delta_cost(x, 0)
		k2 := delta_cost(x, u)
		c0 = wrapping_add(c0, k0)
		c1 = wrapping_add(c1, k0)
		c2 = wrapping_add(c2, k2)
		c3 = wrapping_add(c3, delta_cost(x, u >> 1))
		c4 = wrapping_add(c4, k2)
	}

	for i in first..span.n {
		x := row[span.row_base + i].to_int()
		a := row[span.row_base + i - span.step].to_int()
		b := prev[span.prev_base + i].to_int()
		c := prev[span.prev_base + i - span.step].to_int()
		p := paeth(
			a.to_uint64_wrapping(), b.to_uint64_wrapping(), c.to_uint64_wrapping()
		)
		c0 = wrapping_add(c0, delta_cost(x, 0))
		c1 = wrapping_add(c1, delta_cost(x, a))
		c2 = wrapping_add(c2, delta_cost(x, b))
		c3 = wrapping_add(c3, delta_cost(x, wrapping_add(a, b) >> 1))
		c4 = wrapping_add(c4, delta_cost(x, p.to_int_wrapping()))
	}

	var best UInt = 0
	var best_cost = c0

	if c1 < best_cost {
		best_cost = c1
		best = 1
	}

	if c2 < best_cost {
		best_cost = c2
		best = 2
	}

	if c3 < best_cost {
		best_cost = c3
		best = 3
	}

	if c4 < best_cost { best = 4 }
	return best
}

fn sub_byte(x UInt8, pred UInt) UInt8 {
	return wrapping_subtract(x.to_int(), pred.to_int_wrapping()).to_uint8_wrapping()
}

fn write_filtered_sub(row &List[UInt8], s PngRow, var out &BytesBuilder) Void {
	first := if s.step < s.n { s.step } else { s.n }
	mid := s.row_base + first
	for i in s.row_base..mid { out.append(row[i]) }
	for i in mid..(s.row_base + s.n) {
		out.append(sub_byte(row[i], row[i - s.step].to_uint64()))
	}
}

fn write_filtered_avg(row, prev &List[UInt8], s PngRow, var out &BytesBuilder) Void {
	first := if s.step < s.n { s.step } else { s.n }
	rb := s.row_base
	pb := s.prev_base
	for i in 0..first {
		out.append(sub_byte(row[rb + i], prev[pb + i].to_uint64() >> 1))
	}

	for i in first..s.n {
		pred := (row[rb + i - s.step].to_uint64() + prev[pb + i].to_uint64()) >> 1
		out.append(sub_byte(row[rb + i], pred))
	}
}

fn write_filtered_paeth(row, prev &List[UInt8], s PngRow, var out &BytesBuilder) Void {
	first := if s.step < s.n { s.step } else { s.n }
	rb := s.row_base
	pb := s.prev_base
	for i in 0..first { out.append(sub_byte(row[rb + i], prev[pb + i].to_uint64())) }

	for i in first..s.n {
		p := paeth(
			row[rb + i - s.step].to_uint64(), prev[pb + i].to_uint64(),
			prev[pb + i - s.step].to_uint64()
		)
		out.append(sub_byte(row[rb + i], p))
	}
}

// Appends the filter byte and filtered bytes for the chosen `filter` directly into
// `out`.
fn write_filtered_row(
	row, prev &List[UInt8], s PngRow, filter UInt, var out &BytesBuilder
) Void {
	out.append(filter.to_uint8_wrapping())

	if filter == 0 {
		for i in s.row_base..(s.row_base + s.n) { out.append(row[i]) }
	} else if filter == 1 {
		write_filtered_sub(row, s, out)
	} else if filter == 2 {
		for i in 0..s.n {
			out.append(sub_byte(row[s.row_base + i], prev[s.prev_base + i].to_uint64()))
		}
	} else if filter == 3 {
		write_filtered_avg(row, prev, s, out)
	} else {
		write_filtered_paeth(row, prev, s, out)
	}
}

// Encodes pixels as an 8-bit PNG, choosing a filter for each row. `channels` 1, 2, 3
// and 4 write gray, gray with alpha, RGB and RGBA. A dimension past 2^31 - 1 returns
// EOVERFLOW.
export fn encode_png(width, height, channels UInt, pixels &List[UInt8]) Bytes! {
	if width > 2147483647 or height > 2147483647 {
		return error(too_big("PNG dimensions too large"))
	}

	color := match channels.to_int_wrapping() {
		1 => 0
		2 => 4
		3 => 2
		_ => 6
	}

	row_bytes := width * channels
	var raw = BytesBuilder()
	raw.reserve(height * (row_bytes + 1))

	zero_row List[UInt8] := [0].repeated(row_bytes)

	for y in 0..height {
		rb := y * row_bytes

		if y == 0 {
			s := PngRow(rb, 0, row_bytes, channels)
			write_filtered_row(
				pixels, zero_row, s, best_png_filter(pixels, zero_row, s), raw
			)
		} else {
			s := PngRow(rb, rb - row_bytes, row_bytes, channels)
			write_filtered_row(
				pixels, pixels, s, best_png_filter(pixels, pixels, s), raw
			)
		}
	}

	var header = BytesBuilder()
	header.append_uint32_be(width.to_uint32_wrapping())
	header.append_uint32_be(height.to_uint32_wrapping())
	header.extend([8, byte(color), 0, 0, 0])

	var out = BytesBuilder()
	out.append_bytes(PNG_MAGIC)
	png_chunk(out, "IHDR", header.build())

	packed := compress(raw.build(), CompressionFormat.Zlib)?
	png_chunk(out, "IDAT", packed)
	png_chunk(out, "IEND", Bytes([]))
	return ok(out.build())
}
