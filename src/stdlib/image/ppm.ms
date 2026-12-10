import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Raster, bad, byte_up, pixel_count, too_big from "@std/image/codec.ms",
)

// ---- PPM / PGM ----

fn is_space(b Int) Bool {
	return b == 32 or b == 9 or b == 10 or b == 13 or b == 11 or b == 12
}

// The offset of the first byte at or after `start` that is not whitespace or inside a
// `#` comment.
fn skip_blanks(data &Bytes, start UInt) UInt {
	var at UInt = start

	while at < data.length() {
		b := data.get(at).to_int()

		if b == 35 {
			at = comment_end(data, at)
		} else if is_space(b) {
			at += 1
		} else {
			break
		}
	}

	return at
}

fn comment_end(data &Bytes, start UInt) UInt {
	var at UInt = start
	while at < data.length() and data.get(at).to_int() != 10 { at += 1 }
	return at
}

// Reads one header integer at `start`, skipping whitespace and `#` comments; returns
// `[value, next offset]`.
fn ppm_number(data &Bytes, start UInt) List[UInt]! {
	var at = skip_blanks(data, start)
	var value UInt = 0
	var digits UInt = 0

	while at < data.length() {
		b := data.get(at).to_uint64()
		if b < 48 or b > 57 { break }

		value = value * 10 + b - 48
		if value > 4294967295 { return error(too_big("header number too large")) }

		digits += 1
		at += 1
	}

	if digits == 0 { return error(bad("expected a number in the PNM header")) }

	return ok([value, at])
}

// One sample of the raster at `at` (two bytes, big-endian, when `sample` is 2), scaled
// from `maxval` to 8 bits.
fn ppm_sample(data &Bytes, at, sample, maxval UInt) UInt8 {
	var raw = data.get(at).to_uint64()
	if sample == 2 { raw = raw * 256 + data.get(at + 1).to_uint64() }
	if maxval == 255 { return byte_up(raw) }

	return byte_up((raw.min(maxval) * 255 + maxval / 2) / maxval)
}

// Checks the two-byte magic of a binary PGM or PPM and returns its channel count.
fn ppm_channels(data &Bytes) UInt! {
	if data.length() < 2 { return error(bad("truncated PNM header")) }

	kind := data.get(1).to_int()
	if data.get(0).to_int() != 80 or (kind != 53 and kind != 54) {
		return error(bad("not a binary PGM or PPM"))
	}

	var n UInt = 1
	if kind == 54 { n = 3 }
	return ok(n)
}

// The parsed PNM header: sizes, the largest sample value, the channel count, and the
// offset where the raster starts.
type PpmHeader {
	width, height, maxval, channels, start UInt
}

fn ppm_header(data &Bytes) PpmHeader! {
	n := ppm_channels(data)?
	wide := ppm_number(data, 2)?
	tall := ppm_number(data, wide[1])?
	peak := ppm_number(data, tall[1])?
	maxval := peak[0]
	if maxval == 0 or maxval > 65535 {
		return error(bad(f"PNM maxval {maxval} out of range"))
	}

	// Exactly one whitespace byte separates the header from the raster.
	if peak[1] >= data.length() or not is_space(data.get(peak[1]).to_int()) {
		return error(bad("missing separator after PNM header"))
	}

	return ok(PpmHeader(
		width: wide[0], height: tall[0], maxval: maxval, channels: n, start: peak[1] + 1
	))
}

// Decodes binary PGM (P5) or PPM (P6) into a gray or RGB raster. A `maxval` up to 65535
// is accepted, and samples are scaled to 8 bits. Malformed data returns EBADMSG, and
// dimensions past `max_pixels` or the hard ceiling return EOVERFLOW. Data that does not
// start with `P5` or `P6` returns EBADMSG.
export fn decode_ppm(data &Bytes, max_pixels UInt?) Raster! {
	head := ppm_header(data)?
	count := pixel_count(head.width, head.height, max_pixels)?
	var sample UInt = 1
	if head.maxval > 255 { sample = 2 }

	// The raster must be present in full before anything is allocated.
	if count > (data.length() - head.start) / (head.channels * sample) {
		return error(bad("truncated PNM raster"))
	}

	total := count * head.channels
	var pixels = List[UInt8](reserve: total)
	for i in 0..total {
		pixels.append(ppm_sample(data, head.start + i * sample, sample, head.maxval))
	}
	return ok(Raster(head.width, head.height, head.channels, pixels))
}

// Encodes gray or RGB pixels as 8-bit binary P5 or P6. Pixels with alpha (an even
// `channels`) return EINVAL.
export fn encode_ppm(width, height, channels UInt, pixels &List[UInt8]) Bytes! {
	if channels % 2 == 0 {
		return error(Error(
			"image: PNM cannot store alpha; convert to Rgb or Gray first",
			kind: "EINVAL"
		))
	}

	var out = BytesBuilder()
	magic := if channels == 3 { "P6" } else { "P5" }
	out.append_bytes(f"{magic}\n{width} {height}\n255\n".to_bytes())
	out.extend(pixels)
	return ok(out.build())
}
