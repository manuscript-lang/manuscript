import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Raster,
	bad,
	byte,
	byte_up,
	pixel_count,
	too_big,
	unsupported,
	zero_words,
	zeroed from "@std/image/codec.ms",
)

// ---- BMP ----

fn le16(data Bytes, at UInt) UInt {
	return data.get(at).to_uint64() + data.get(at + 1).to_uint64() * 256
}

fn le32(data Bytes, at UInt) UInt {
	return le16(data, at) + le16(data, at + 2) * 65536
}

fn signed32(value UInt) Int {
	if value >= 2147483648 { return (value.to_int() or 0) - 4294967296 }
	return value.to_int() or 0
}

fn mask_shift(mask UInt) Int {
	var shift = 0
	while ((mask >>> shift) & 1) == 0 { shift += 1 }
	return shift
}

// Extracts a bit-field channel at `shift` with maximum value `peak` and scales it to
// eight bits.
fn mask_channel(value UInt, shift Int, peak UInt) UInt {
	return (((value >>> shift) & peak) * 255 + peak / 2) / peak
}

// Decodes an uncompressed BMP, or a 32-bit BMP with bit-field masks, into a raster of 3
// channels (RGB) or 4 (RGBA, for 32-bit pixels with alpha). Palette images expand to
// RGB. Malformed data returns EBADMSG, an unsupported feature such as RLE compression
// returns ENOTSUP, and dimensions past `max_pixels` or the hard ceiling return
// EOVERFLOW.
export fn decode_bmp(data Bytes, max_pixels UInt?) Raster! {
	if data.length() < 26 { return error(bad("truncated BMP header")) }

	offset := le32(data, 10)
	header := le32(data, 14)
	if (
		header != 12 and header != 40 and header != 52 and header != 56
		and header != 108 and header != 124
	) {
		return error(unsupported(f"BMP header size {header}"))
	}
	if data.length() < 14 + header { return error(bad("truncated BMP header")) }

	var raw_width = 0
	var raw_height = 0
	var bits UInt = 0
	var compression UInt = 0
	var colors UInt = 0

	if header == 12 {
		raw_width = (le16(data, 18).to_int() or 0)
		raw_height = (le16(data, 20).to_int() or 0)
		bits = le16(data, 24)
	} else {
		raw_width = signed32(le32(data, 18))
		raw_height = signed32(le32(data, 22))
		bits = le16(data, 28)
		compression = le32(data, 30)
		colors = le32(data, 46)
	}

	top_down := raw_height < 0
	if top_down { raw_height = 0 - raw_height }

	// BI_BITFIELDS (3) carries explicit channel masks and applies to 32-bit pixels
	// only.
	if compression != 0 and (compression != 3 or bits != 32) {
		return error(unsupported(f"BMP compression {compression}"))
	}
	if bits != 1 and bits != 4 and bits != 8 and bits != 24 and bits != 32 {
		return error(unsupported(f"BMP depth {bits}"))
	}
	if raw_width < 1 or raw_width > 2147483647 or raw_height > 2147483647 {
		return error(bad("BMP dimensions out of range"))
	}

	width := raw_width.to_uint64() or 0
	height := raw_height.to_uint64() or 0
	count := pixel_count(width, height, max_pixels)?

	// Palette entries sit between the header and the pixels.
	var entry UInt = 4
	if header == 12 { entry = 3 }

	var palette_size UInt = 0
	bits_shift := bits.to_int() or 0
	palette_full := (1 << bits_shift).to_uint64() or 0

	if bits <= 8 {
		palette_size = colors
		if colors == 0 { palette_size = palette_full }
		if palette_size > palette_full {
			return error(bad("BMP palette too large"))
		}
	}

	// A 40-byte header stores its bit-field masks right after it; later headers include
	// them.
	bitfields := compression == 3
	var palette_at UInt = 14 + header
	if bitfields and header == 40 { palette_at += 12 }
	if bitfields and header < 40 {
		return error(unsupported(f"BMP bit fields in a {header}-byte header"))
	}
	if palette_at + palette_size * entry > data.length() {
		return error(bad("truncated BMP palette"))
	}

	row := ((width * bits + 31) / 32) * 4
	if offset < palette_at or offset > data.length() {
		return error(bad("BMP pixel offset out of range"))
	}
	if height > (data.length() - offset) / row {
		return error(bad("truncated BMP pixel data"))
	}

	// Masks in red, green, blue, alpha order; legacy 32-bit pixels are BGRA without a
	// mask.
	var masks = zero_words(4)

	if bitfields {
		masks[0] = le32(data, 54)
		masks[1] = le32(data, 58)
		masks[2] = le32(data, 62)
		if header >= 56 { masks[3] = le32(data, 66) }
	}

	var shifts = [0, 0, 0, 0]
	var peaks = zero_words(4)

	for k in 0..masks.length() {
		if masks[k] != 0 {
			shift := mask_shift(masks[k])
			peak := masks[k] >>> shift
			if (peak & (peak + 1)) != 0 {
				return error(unsupported("BMP non-contiguous bit field"))
			}

			shifts[k] = shift
			peaks[k] = peak
		}
	}

	if bitfields and (masks[0] == 0 or masks[1] == 0 or masks[2] == 0) {
		return error(bad("BMP bit fields omit a color channel"))
	}

	// Each channel needs bits of its own.
	for k in 1..masks.length() {
		for j in 0..k {
			if (masks[j] & masks[k]) != 0 {
				return error(bad("BMP bit fields overlap"))
			}
		}
	}

	alpha := bits == 32 and (not bitfields or masks[3] != 0)
	var m UInt = 3
	if alpha { m = 4 }

	var pixels = zeroed(count * m)
	var any_alpha = false

	for y in 0..height {
		var source_row = height - 1 - y
		if top_down { source_row = y }

		base := offset + source_row * row

		for x in 0..width {
			var r UInt = 0
			var g UInt = 0
			var b UInt = 0
			var a UInt = 255

			if bits == 24 or bits == 32 {
				at := base + x * (bits / 8)

				if bitfields {
					v := le32(data, at)
					r = mask_channel(v, shifts[0], peaks[0])
					g = mask_channel(v, shifts[1], peaks[1])
					b = mask_channel(v, shifts[2], peaks[2])
					if alpha { a = mask_channel(v, shifts[3], peaks[3]) }
				} else {
					b = data.get(at).to_uint64()
					g = data.get(at + 1).to_uint64()
					r = data.get(at + 2).to_uint64()

					if alpha {
						a = data.get(at + 3).to_uint64()
						if a != 0 { any_alpha = true }
					}
				}
			} else {
				bit := x * bits
				shift := (8 - bits - bit % 8).to_int() or 0
				index := (
					(data.get(base + bit / 8).to_uint64() >>> shift)
					& (palette_full - 1)
				)
				if index >= palette_size {
					return error(bad("BMP palette index out of range"))
				}

				p := palette_at + index * entry
				b = data.get(p).to_uint64()
				g = data.get(p + 1).to_uint64()
				r = data.get(p + 2).to_uint64()
			}

			out := (y * width + x) * m
			pixels[out] = byte_up(r)
			pixels[out + 1] = byte_up(g)
			pixels[out + 2] = byte_up(b)
			if alpha { pixels[out + 3] = byte_up(a) }
		}
	}

	// Legacy 32-bit BI_RGB alpha is often unused zero; treat an all-zero channel as
	// opaque. An explicit alpha mask is always honored.
	if alpha and not bitfields and not any_alpha {
		for i in 0..count {
			pixels[i * 4 + 3] = byte(255)
		}
	}
	return ok(Raster(width, height, m, pixels))
}

fn put16(var out BytesBuilder, value UInt) Void {
	out.append(byte_up(value & 255))
	out.append(byte_up((value >>> 8) & 255))
}

fn put32(var out BytesBuilder, value UInt) Void {
	put16(out, value & 65535)
	put16(out, (value >>> 16) & 65535)
}

// Encodes pixels as a 24-bit BMP, or as a 32-bit BMP when `channels` is 2 or 4 (alpha).
// Gray pixels are stored as RGB. A size past the BMP limits (2^31 - 1 per dimension, or
// 4 GiB in total) returns EOVERFLOW.
export fn encode_bmp(width, height, channels UInt, pixels List[UInt8]) Bytes! {
	if width > 2147483647 or height > 2147483647 {
		return error(too_big("BMP dimensions too large"))
	}

	alpha := channels % 2 == 0
	var bytes_per UInt = 3
	if alpha { bytes_per = 4 }

	// Alpha uses a 108-byte BITMAPV4HEADER with explicit masks so other readers see it.
	var header UInt = 40
	if alpha { header = 108 }

	row := ((width * bytes_per * 8 + 31) / 32) * 4
	size := 14 + header + row * height
	if size > 4294967295 { return error(too_big("BMP is larger than 4 GiB")) }

	var out = BytesBuilder()
	out.append(byte(66))
	out.append(byte(77))
	put32(out, size)
	put32(out, 0)
	put32(out, 14 + header)
	put32(out, header)
	put32(out, width)
	put32(out, height)
	put16(out, 1)
	put16(out, bytes_per * 8)

	if alpha { put32(out, 3) } else { put32(out, 0) }

	put32(out, row * height)
	put32(out, 2835)
	put32(out, 2835)
	put32(out, 0)
	put32(out, 0)

	if alpha {
		// Red, green, blue and alpha masks, then the color space and its unused fields.
		put32(out, 16711680)
		put32(out, 65280)
		put32(out, 255)
		put32(out, 4278190080)
		for _field in 0..13 {
			put32(out, 0)
		}
	}

	for y in 0..height {
		sy := height - 1 - y

		for x in 0..width {
			at := (sy * width + x) * channels
			red := pixels[at]
			var green = red
			var blue = red

			if channels >= 3 {
				green = pixels[at + 1]
				blue = pixels[at + 2]
			}

			out.append(blue)
			out.append(green)
			out.append(red)
			if alpha {
				out.append(pixels[at + channels - 1])
			}
		}

		for _pad in 0..row - width * bytes_per {
			out.append(byte(0))
		}
	}

	return ok(out.build())
}
