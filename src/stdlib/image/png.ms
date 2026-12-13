import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	crc32 from "@std/data/checksum.ms",
	bad, byte, byte_up, color_mode, pixel_count, too_big,
	unsupported from "@std/image/codec.ms",
	Image from "@std/image/image.ms",
	CompressionFormat, compress, decompress from "@std/io/archive.ms",
)

// ---- PNG ----

RGB_CHANNELS UInt := 3
FILTER_TYPES UInt := 5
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
		Gray => 1
		Indexed => 1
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
	pa := abs_diff(b, c)
	pb := abs_diff(a, c)
	pc := abs_diff(a + b, 2 * c)
	if pa <= pb and pa <= pc { return a }
	if pb <= pc { return b }

	return c
}

fn abs_diff(a, b UInt) UInt {
	return if a > b { a - b } else { b - a }
}

// What the chunks of a PNG say: the header fields, the palette and transparency
// bytes, the joined pixel data, and where the chunk walk stands.
type PngInfo {
	width, height, depth UInt
	color PngColor
	interlaced Bool
	palette, transparency List[UInt]
	idat BytesBuilder
	have_header, have_end, idat_seen, idat_closed Bool
}

// One chunk's place in the file: where it starts, where its body starts, the body
// length, and its four-letter type as a number.
type Chunk {
	at, body, length, kind UInt
}

fn png_info() PngInfo {
	return PngInfo(
		width: 0, height: 0, depth: 0, color: PngColor.Gray, interlaced: false,
		palette: [], transparency: [], idat: BytesBuilder(), have_header: false,
		have_end: false, idat_seen: false, idat_closed: false
	)
}

fn png_signature(data &Bytes) Void! {
	if data.length() < 33 { return error(bad("truncated PNG")) }

	magic List[UInt8] := [137, 80, 78, 71, 13, 10, 26, 10]
	for i in 0..magic.length() {
		if data.get(i) != magic[i] { return error(bad("not a PNG signature")) }
	}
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
	if data.get(body + 10).to_int() != 0 or data.get(body + 11).to_int() != 0 {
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

	if chunk.kind == CHUNK_TRNS {
		if info.idat_seen { return error(bad("PNG transparency after pixel data")) }

		info.transparency = png_bytes(data, chunk)
		return ok(void)
	}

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

// The bit depths allowed for `color`.
fn png_depths(color PngColor) List[UInt] {
	return match color {
		Gray => [1, 2, 4, 8, 16]
		Indexed => [1, 2, 4, 8]
		_ => [8, 16]
	}
}

// Checks that the chunks of `info` form a complete, consistent image.
fn png_check(info &PngInfo) Void! {
	if not info.have_end or not info.idat_seen {
		return error(bad("truncated PNG: missing IDAT or IEND"))
	}
	if not png_depths(info.color).contains(info.depth) {
		return error(bad(f"PNG color type cannot have bit depth {info.depth}"))
	}
	if not png_dimensions_ok(info.width, info.height) {
		return error(bad("PNG dimensions out of range"))
	}
	if info.color == PngColor.Indexed and info.palette.is_empty() {
		return error(bad("indexed PNG without a palette"))
	}
}

// Walks every chunk and checks that the file is complete and consistent.
fn png_read(data &Bytes, max_pixels UInt?) PngInfo! {
	png_signature(data)?

	var info = png_info()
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
		Rgb => if keyed { 4 } else { 3 }
		Indexed => if keyed { 4 } else { 3 }
		GrayAlpha => 2
		Rgba => 4
	}
}

// Undoes the row filter: `raw` holds the filtered row after its filter byte at `pos`.
fn png_unfilter(raw &Bytes, pos UInt, prev &List[UInt], step UInt) List[UInt]! {
	filter := raw.get(pos).to_uint64()
	if filter > 4 { return error(bad(f"PNG filter type {filter}")) }

	var cur List[UInt] = [0].repeated(prev.length())

	for i in 0..prev.length() {
		x := raw.get(pos + 1 + i).to_uint64()
		a := if i >= step { cur[i - step] } else { 0 }
		c := if i >= step { prev[i - step] } else { 0 }
		cur[i] = (x + png_predict(filter, a, prev[i], c)) % 256
	}

	return ok(cur)
}

// What filter type `filter` predicts from the left, above and upper-left bytes.
fn png_predict(filter, a, b, c UInt) UInt {
	if filter == 1 { return a }
	if filter == 2 { return b }
	if filter == 3 { return (a + b) / 2 }
	if filter == 4 { return paeth(a, b, c) }

	return 0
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
	var step UInt = 1
	if bits_per_pixel >= 8 { step = bits_per_pixel / 8 }

	var prev List[UInt] = [0].repeated(row_bytes)

	for row in 0..ph {
		cur := png_unfilter(self.raw, self.pos, prev, step)?
		self.pos += 1 + row_bytes

		y := pass[1] + row * pass[3]

		for px in 0..pw {
			at := (y * info.width + pass[0] + px * pass[2]) * self.channels
			png_pixel(info, cur, px, at, self.pixels)?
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
	raw := decompress(info.idat.build(), CompressionFormat.Zlib, expected)?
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

fn put_be32(var out &BytesBuilder, value UInt) Void {
	out.append_uint32_be(value.to_uint32_wrapping())
}

fn png_chunk(var out &BytesBuilder, kind &String, body &Bytes) Void {
	put_be32(out, body.length())

	tag := kind.to_bytes()
	out.append_bytes(tag)
	out.append_bytes(body)
	put_be32(out, crc32(tag.concat(body)).to_uint64())
}

// The cost of a residual in the filter choice: its distance from zero modulo 256.
fn residual_cost(residual UInt) UInt {
	return if residual < 128 { residual } else { 256 - residual }
}

// Appends the row filtered with type `filter` to `out` and returns the sum of its
// residuals' costs. The first `step` bytes have no left neighbour.
fn filter_with(row, prev &List[UInt], step, filter UInt, var out &List[UInt]) UInt {
	var cost UInt = 0

	for i in 0..row.length() {
		var left UInt = 0
		var corner UInt = 0

		if i >= step {
			left = row[i - step]
			corner = prev[i - step]
		}

		r := (row[i] + 256 - png_predict(filter, left, prev[i], corner)) % 256
		out.append(r)
		cost += residual_cost(r)
	}

	return cost
}

// Filters one row with the type whose residuals have the smallest absolute sum (the
// usual heuristic).
fn filter_row(row, prev &List[UInt], step UInt) List[UInt] {
	var best = List[UInt]()
	var best_cost UInt = 18446744073709551615

	for filter in 0..FILTER_TYPES {
		var out = List[UInt](reserve: row.length() + 1)
		out.append(filter)

		cost := filter_with(row, prev, step, filter, out)

		if cost < best_cost {
			best = out
			best_cost = cost
		}
	}

	return best
}

// Encodes pixels as an 8-bit PNG, choosing a filter for each row. `channels` 1, 2, 3
// and 4 write gray, gray with alpha, RGB and RGBA. A dimension past 2^31 - 1 returns
// EOVERFLOW.
export fn encode_png(width, height, channels UInt, pixels &List[UInt8]) Bytes! {
	if width > 2147483647 or height > 2147483647 {
		return error(too_big("PNG dimensions too large"))
	}

	n := channels
	var color = 6
	if n == 1 { color = 0 }
	if n == 2 { color = 4 }
	if n == 3 { color = 2 }

	var raw = BytesBuilder()
	row_bytes := width * n
	var prev List[UInt] = [0].repeated(row_bytes)

	for y in 0..height {
		var row = List[UInt](reserve: row_bytes)
		for i in 0..row_bytes {
			row.append(pixels[y * row_bytes + i].to_uint64())
		}
		for v in filter_row(row, prev, n) {
			raw.append(byte_up(v))
		}
		prev = row
	}

	var header = BytesBuilder()
	put_be32(header, width)
	put_be32(header, height)
	header.append(byte(8))
	header.append(byte(color))
	header.append(byte(0))
	header.append(byte(0))
	header.append(byte(0))

	var out = BytesBuilder()
	out.append_bytes(Bytes([137, 80, 78, 71, 13, 10, 26, 10]))
	png_chunk(out, "IHDR", header.build())

	packed := compress(raw.build(), CompressionFormat.Zlib)?
	png_chunk(out, "IDAT", packed)
	png_chunk(out, "IEND", Bytes([]))
	return ok(out.build())
}
