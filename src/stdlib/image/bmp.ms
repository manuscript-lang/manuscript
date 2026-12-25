import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	bad, byte, byte_up, color_mode, pixel_count, too_big,
	unsupported from "@std/image/codec.ms",
	Image from "@std/image/image.ms",
	trailing_zeros from "@std/math/bits.ms",

	signed from "@std/internal/runtime/errors.ms",
)

// ---- BMP ----

fn put16(var out &BytesBuilder, value UInt) Void {
	out.append_uint16_le(value.to_uint16_wrapping())
}

fn put32(var out &BytesBuilder, value UInt) Void {
	out.append_uint32_le(value.to_uint32_wrapping())
}

// A dimension at `at16` as a 16-bit field of the old header, or at `at32` as a signed
// 32-bit field of the newer ones.
fn bmp_raw_dimension(data &Bytes, old Bool, at16, at32 UInt) Int {
	if old { return signed(data.uint16_le(at16).get_or(0).to_uint64()) }
	return data.int32_le(at32).get_or(0).to_int()
}

// Extracts a bit-field channel at `shift` with maximum value `peak` and scales it to
// eight bits.
fn mask_channel(value UInt, shift Int, peak UInt) UInt {
	return (((value >>> shift) & peak) * 255 + peak / 2) / peak
}

// What the BMP headers say: sizes, depth, where the palette and pixels sit, and the
// bit-field masks of a 32-bit image.
type BmpInfo {
	width, height, bits, compression, colors, offset, header UInt
	// The dimensions as read, signed, with the height's sign dropped (top_down keeps
	// it).
	raw_width, raw_height Int
	top_down Bool
	// Bytes per palette entry, entries in use, and where the palette starts.
	entry UInt
	bitfields, alpha Bool = false
	palette_size, palette_at UInt = 0
	// Red, green, blue and alpha masks, and each one's shift and largest value.
	masks, peaks List[UInt] = [0, 0, 0, 0]
	shifts List[Int] = [0, 0, 0, 0]
}

// The fields of the info header: the old 12-byte header has 16-bit sizes and no
// compression.
fn bmp_fields(data &Bytes, header UInt) BmpInfo {
	old := header == 12
	raw_width := bmp_raw_dimension(data, old, 18, 18)
	raw_height := bmp_raw_dimension(data, old, 20, 22)
	height := raw_height.abs()
	return BmpInfo(
		width: raw_width.to_uint64() or 0,
		height: height.to_uint64() or 0,
		raw_width: raw_width,
		raw_height: height,
		bits: if old {
			data.uint16_le(24).get_or(0).to_uint64()
		} else {
			data.uint16_le(28).get_or(0).to_uint64()
		},
		compression: if old {
			0
		} else {
			data.uint32_le(30).get_or(0).to_uint64()
		},
		colors: if old { 0 } else { data.uint32_le(46).get_or(0).to_uint64() },
		offset: data.uint32_le(10).get_or(0).to_uint64(),
		header: header,
		top_down: raw_height < 0,
		entry: if old {
			3
		} else {
			4
		}
	)
}

// Checks the format fields are supported and the dimensions in range.
fn bmp_supported(info &BmpInfo) Void! {
	// BI_BITFIELDS (3) carries explicit channel masks and applies to 32-bit pixels
	// only.
	if info.compression != 0 and (info.compression != 3 or info.bits != 32) {
		return error(unsupported(f"BMP compression {info.compression}"))
	}

	var depths List[UInt] = [1, 4, 8, 24, 32]
	if not depths.contains(info.bits) {
		return error(unsupported(f"BMP depth {info.bits}"))
	}
	if info.raw_width < 1 or info.raw_width > 2147483647 or info.raw_height > 2147483647 {
		return error(bad("BMP dimensions out of range"))
	}
}

// Reads the size and format fields of the info header.
fn bmp_header(data &Bytes) BmpInfo! {
	if data.length() < 26 { return error(bad("truncated BMP header")) }
	if data[0] != b'B' or data[1] != b'M' { return error(bad("not a BMP")) }

	header := data.uint32_le(14)?.to_uint64()
	var sizes List[UInt] = [12, 40, 52, 56, 108, 124]
	if not sizes.contains(header) {
		return error(unsupported(f"BMP header size {header}"))
	}
	if data.length() < 14 + header { return error(bad("truncated BMP header")) }

	info := bmp_fields(data, header)
	bmp_supported(info)?
	return ok(info)
}

// The number of palette entries in use for a palette image, or zero.
fn bmp_palette_size(info &BmpInfo) UInt! {
	if info.bits > 8 { return ok(0) }

	full := bmp_palette_full(info.bits)
	size := if info.colors == 0 { full } else { info.colors }
	if size > full { return error(bad("BMP palette too large")) }

	return ok(size)
}

// The entries a palette of `bits` bits can hold.
fn bmp_palette_full(bits UInt) UInt {
	return (1 << bits.to_int_wrapping()).to_uint64_wrapping()
}

// Places the palette and pixel rows, and checks they fit in the file.
fn bmp_layout(var info &BmpInfo, data &Bytes) Void! {
	info.palette_size = bmp_palette_size(info)?

	// A 40-byte header stores its bit-field masks right after it; later headers include
	// them.
	info.bitfields = info.compression == 3
	if info.bitfields and info.header < 40 {
		return error(unsupported(f"BMP bit fields in a {info.header}-byte header"))
	}

	info.palette_at = 14 + info.header
	if info.bitfields and info.header == 40 { info.palette_at += 12 }
	if info.palette_at + info.palette_size * info.entry > data.length() {
		return error(bad("truncated BMP palette"))
	}

	row := bmp_row(info)
	if info.offset < info.palette_at or info.offset > data.length() {
		return error(bad("BMP pixel offset out of range"))
	}
	if info.height > (data.length() - info.offset) / row {
		return error(bad("truncated BMP pixel data"))
	}
}

// The bytes of one pixel row, padded to four.
fn bmp_row(info &BmpInfo) UInt {
	return ((info.width * info.bits + 31) / 32) * 4
}

// Records the shift and largest value of mask `k`, which must be contiguous.
fn bmp_set_field(var info &BmpInfo, k UInt) Void! {
	if info.masks[k] == 0 { return ok(void) }

	shift := trailing_zeros(info.masks[k].to_int_wrapping())
	peak := info.masks[k] >>> shift
	if (peak & (peak + 1)) != 0 {
		return error(unsupported("BMP non-contiguous bit field"))
	}

	info.shifts[k] = shift
	info.peaks[k] = peak
}

// Checks the color masks are present and no two channels share bits.
fn bmp_check_masks(info &BmpInfo) Void! {
	if (
		info.bitfields
		and (info.masks[0] == 0 or info.masks[1] == 0 or info.masks[2] == 0)
	) {
		return error(bad("BMP bit fields omit a color channel"))
	}

	// Each channel needs bits of its own.
	for k in 1..info.masks.length() {
		for j in 0..k {
			if (info.masks[j] & info.masks[k]) != 0 {
				return error(bad("BMP bit fields overlap"))
			}
		}
	}
}

// Reads and checks the bit-field masks of a 32-bit image; legacy pixels are BGRA with
// no mask.
fn bmp_masks(var info &BmpInfo, data &Bytes) Void! {
	if info.bitfields {
		info.masks = [
			data.uint32_le(54).get_or(0).to_uint64(),
			data.uint32_le(58).get_or(0).to_uint64(),
			data.uint32_le(62).get_or(0).to_uint64(),
			if info.header >= 56 {
				data.uint32_le(66).get_or(0).to_uint64()
			} else {
				0
			}
		]
	}
	for k in 0..info.masks.length() {
		bmp_set_field(info, k)?
	}
	bmp_check_masks(info)?
	info.alpha = info.bits == 32 and (not info.bitfields or info.masks[3] != 0)
}

// Writes the 24- or 32-bit pixel at `at` into `pixels[out..out+m]`.
fn bmp_write_direct(
	info &BmpInfo, data &Bytes, at, out UInt, var pixels &List[UInt8]
) Void {
	if info.bitfields {
		v := data.uint32_le(at).get_or(0).to_uint64()
		pixels[out] = byte_up(mask_channel(v, info.shifts[0], info.peaks[0]))
		pixels[out + 1] = byte_up(mask_channel(v, info.shifts[1], info.peaks[1]))
		pixels[out + 2] = byte_up(mask_channel(v, info.shifts[2], info.peaks[2]))
		if info.alpha {
			pixels[out + 3] = byte_up(mask_channel(v, info.shifts[3], info.peaks[3]))
		}
		return
	}

	pixels[out] = data.get(at + 2)
	pixels[out + 1] = data.get(at + 1)
	pixels[out + 2] = data.get(at)
	if info.alpha { pixels[out + 3] = data.get(at + 3) }
}

// Writes a palette row starting at `base` into `pixels[row_out..]`.
fn bmp_write_indexed_row(
	info &BmpInfo, data &Bytes, base, row_out UInt, var pixels &List[UInt8]
) Void! {
	for x in 0..info.width {
		bit := x * info.bits
		shift := (8 - info.bits - bit % 8).to_int_wrapping()
		index := (
			(data.get(base + bit / 8).to_uint64() >>> shift)
			& (bmp_palette_full(info.bits) - 1)
		)
		if index >= info.palette_size {
			return error(bad("BMP palette index out of range"))
		}

		p := info.palette_at + index * info.entry
		out := row_out + x * 3
		pixels[out] = data.get(p + 2)
		pixels[out + 1] = data.get(p + 1)
		pixels[out + 2] = data.get(p)
	}
}

// Writes a direct-color row starting at `base` into `pixels[row_out..]`.
fn bmp_write_direct_row(
	info &BmpInfo, data &Bytes, base, row_out UInt, var pixels &List[UInt8]
) Void {
	m UInt := if info.alpha { 4 } else { 3 }
	pixel_step := info.bits / 8
	for x in 0..info.width {
		bmp_write_direct(info, data, base + x * pixel_step, row_out + x * m, pixels)
	}
}

// Decodes an uncompressed BMP, or a 32-bit BMP with bit-field masks, into a raster of 3
// channels (RGB) or 4 (RGBA, for 32-bit pixels with alpha). Palette images expand to
// RGB. Malformed data returns EBADMSG, an unsupported feature such as RLE compression
// returns ENOTSUP, and dimensions past `max_pixels` or the hard ceiling return
// EOVERFLOW.
export fn decode_bmp(data &Bytes, max_pixels UInt?) Image! {
	var info = bmp_header(data)?
	count := pixel_count(info.width, info.height, max_pixels)?
	bmp_layout(info, data)?
	bmp_masks(info, data)?

	m UInt := if info.alpha { 4 } else { 3 }
	var pixels List[UInt8] = [0].repeated(count * m)
	row_bytes := bmp_row(info)

	for y in 0..info.height {
		source_row := if info.top_down { y } else { info.height - 1 - y }
		base := info.offset + source_row * row_bytes
		row_out := y * info.width * m

		if info.bits < 24 {
			bmp_write_indexed_row(info, data, base, row_out, pixels)?
		} else {
			bmp_write_direct_row(info, data, base, row_out, pixels)
		}
	}

	bmp_opaque_legacy(info, pixels, count)
	return ok(Image(info.width, info.height, color_mode(m), pixels))
}

// Legacy 32-bit BI_RGB alpha is often unused zero; treat an all-zero channel as opaque.
// An explicit alpha mask is always honored.
fn bmp_opaque_legacy(info &BmpInfo, var pixels &List[UInt8], count UInt) Void {
	if (not info.alpha or info.bitfields or (0..count).any(i => pixels[i * 4 + 3] != 0)) {
		return
	}

	for i in 0..count {
		pixels[i * 4 + 3] = byte(255)
	}
}

// The 14-byte file header: signature, file size, and where the pixels start.
fn bmp_file_header(var out &BytesBuilder, size, header UInt) Void {
	out.extend([b'B', b'M'])
	put32(out, size)
	put32(out, 0)
	put32(out, 14 + header)
}

// The info header's fixed fields; a 32-bit image declares bit-field compression.
fn bmp_info_header(var out &BytesBuilder, header, width, height, bytes_per UInt) Void {
	row := ((width * bytes_per * 8 + 31) / 32) * 4
	put32(out, header)
	put32(out, width)
	put32(out, height)
	put16(out, 1)
	put16(out, bytes_per * 8)
	put32(out, if bytes_per == 4 { 3 } else { 0 })
	put32(out, row * height)
	put32(out, 2835)
	put32(out, 2835)
	put32(out, 0)
	put32(out, 0)
}

// Red, green, blue and alpha masks, then the color space and its unused fields.
fn bmp_masks_block(var out &BytesBuilder) Void {
	put32(out, 0x00FF0000)
	put32(out, 0x0000FF00)
	put32(out, 0x000000FF)
	put32(out, 0xFF000000)
	out.extend([byte(0)].repeated(52))
}

// Appends the pixel at `at` as blue, green, red and, with alpha, its alpha; gray
// pixels are stored as RGB.
fn bmp_store_pixel(var out &BytesBuilder, pixels &List[UInt8], at, channels UInt) Void {
	red := pixels[at].to_int()
	green := if channels >= 3 { pixels[at + 1].to_int() } else { red }
	blue := if channels >= 3 { pixels[at + 2].to_int() } else { red }
	out.append(byte(blue))
	out.append(byte(green))
	out.append(byte(red))
	if channels % 2 == 0 { out.append(pixels[at + channels - 1]) }
}

// Encodes pixels as a 24-bit BMP, or as a 32-bit BMP when `channels` is 2 or 4 (alpha).
// Gray pixels are stored as RGB. A size past the BMP limits (2^31 - 1 per dimension, or
// 4 GiB in total) returns EOVERFLOW.
export fn encode_bmp(width, height, channels UInt, pixels &List[UInt8]) Bytes! {
	if width > 2147483647 or height > 2147483647 {
		return error(too_big("BMP dimensions too large"))
	}

	alpha := channels % 2 == 0
	bytes_per UInt := if alpha { 4 } else { 3 }

	// Alpha uses a 108-byte BITMAPV4HEADER with explicit masks so other readers see it.
	header UInt := if alpha { 108 } else { 40 }
	row := ((width * bytes_per * 8 + 31) / 32) * 4
	size := 14 + header + row * height
	if size > 4294967295 { return error(too_big("BMP is larger than 4 GiB")) }

	var out = BytesBuilder()
	bmp_file_header(out, size, header)
	bmp_info_header(out, header, width, height, bytes_per)
	if alpha { bmp_masks_block(out) }

	pad List[UInt8] := [0].repeated(row - width * bytes_per)

	for y in 0..height {
		for x in 0..width {
			bmp_store_pixel(
				out, pixels, ((height - 1 - y) * width + x) * channels, channels
			)
		}
		out.extend(pad)
	}

	return ok(out.build())
}
