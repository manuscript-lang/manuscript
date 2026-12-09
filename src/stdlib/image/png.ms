import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	crc32 from "@std/data/checksum.ms",
	Raster,
	bad,
	byte,
	byte_up,
	pixel_count,
	too_big,
	unsupported,
	zero_words,
	zeroed from "@std/image/codec.ms",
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

fn be32(data Bytes, at UInt) UInt {
	return (
		data.get(at).to_uint64() * 16777216 + data.get(at + 1).to_uint64() * 65536
		+ data.get(at + 2).to_uint64() * 256 + data.get(at + 3).to_uint64()
	)
}

// The seven Adam7 passes as [x start, y start, x step, y step]; non-interlaced is one
// pass.
fn png_passes(interlaced Bool) List[List[UInt]] {
	if not interlaced { return [[0, 0, 1, 1]] }
	return [
		[0, 0, 8, 8], [4, 0, 8, 8], [0, 4, 4, 8], [2, 0, 4, 4], [0, 2, 2, 4],
		[1, 0, 2, 2], [0, 1, 1, 2]
	]
}

fn png_channels(color Int) UInt {
	if color == 0 or color == 3 { return 1 }
	if color == 2 { return 3 }
	if color == 4 { return 2 }

	return 4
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

// Decodes any PNG color type, bit depth and interlacing into an 8-bit raster; 16-bit
// samples keep their high byte. Indexed images expand to RGB, and a `tRNS` chunk adds
// alpha to gray, RGB and indexed images. Malformed data, including a bad chunk
// checksum, returns EBADMSG. An unsupported feature, such as an unknown critical chunk,
// returns ENOTSUP, and dimensions past `max_pixels` or the hard ceiling return
// EOVERFLOW.
export fn decode_png(data Bytes, max_pixels UInt?) Raster! {
	if data.length() < 33 { return error(bad("truncated PNG")) }

	magic List[UInt8] := [137, 80, 78, 71, 13, 10, 26, 10]
	for i in 0..magic.length() {
		if data.get(i) != magic[i] { return error(bad("not a PNG signature")) }
	}

	var width UInt = 0
	var height UInt = 0
	var depth UInt = 0
	var color = 0
	var interlaced = false
	var palette = List[UInt]()
	var transparency = List[UInt]()
	var have_header = false
	var have_end = false
	var idat = BytesBuilder()
	var idat_seen = false
	var idat_closed = false
	var at UInt = 8

	while at < data.length() and not have_end {
		if data.length() - at < 12 { return error(bad("truncated PNG chunk")) }

		length := be32(data, at)
		if length > data.length() - at - 12 {
			return error(bad("PNG chunk longer than the file"))
		}

		kind := be32(data, at + 4)
		body := at + 8
		if (
			be32(data, body + length) != crc32(
				data.view(at + 4, body + length)
			).to_uint64()
		) {
			return error(bad("PNG chunk checksum mismatch"))
		}
		if not have_header and kind != CHUNK_IHDR {
			return error(bad("PNG must start with IHDR"))
		}

		if kind != CHUNK_IDAT and idat_seen { idat_closed = true }

		if kind == CHUNK_IHDR {
			if have_header or length != 13 { return error(bad("bad PNG header chunk")) }

			width = be32(data, body)
			height = be32(data, body + 4)
			depth = data.get(body + 8).to_uint64()
			color = data.get(body + 9).to_int()
			if data.get(body + 10).to_int() != 0 or data.get(body + 11).to_int() != 0 {
				return error(unsupported("PNG compression or filter method"))
			}

			method := data.get(body + 12).to_int()
			if method > 1 { return error(bad(f"PNG interlace method {method}")) }

			interlaced = method == 1
			if width < 1 or height < 1 or width > 2147483647 or height > 2147483647 {
				return error(bad("PNG dimensions out of range"))
			}

			// Reject oversized images from the header alone, before reading any
			// further.
			void pixel_count(width, height, max_pixels)?
			have_header = true
		} else if kind == CHUNK_PLTE {
			if idat_seen or length % 3 != 0 or length == 0 or length > 768 {
				return error(bad("bad PNG palette"))
			}

			palette = List[UInt]()
			for i in 0..length {
				palette.append(data.get(body + i).to_uint64())
			}
		} else if kind == CHUNK_TRNS {
			if idat_seen { return error(bad("PNG transparency after pixel data")) }

			transparency = List[UInt]()
			for i in 0..length {
				transparency.append(data.get(body + i).to_uint64())
			}
		} else if kind == CHUNK_IDAT {
			if idat_closed {
				return error(bad("PNG pixel data chunks are not contiguous"))
			}

			idat_seen = true
			idat.append_bytes(data.view(body, body + length))
		} else if kind == CHUNK_IEND {
			have_end = true
		} else if (data.get(at + 4).to_int() & 32) == 0 {
			return error(unsupported("critical PNG chunk"))
		}

		at = body + length + 4
	}

	if not have_end or not idat_seen {
		return error(bad("truncated PNG: missing IDAT or IEND"))
	}

	valid := (
		(
			color == 0
			and (depth == 1 or depth == 2 or depth == 4 or depth == 8 or depth == 16)
		)
		or (
			(color == 2 or color == 4 or color == 6) and (depth == 8 or depth == 16)
		)
		or (
			color == 3 and (depth == 1 or depth == 2 or depth == 4 or depth == 8)
		)
	)
	if not valid {
		return error(bad(f"PNG color type {color} cannot have bit depth {depth}"))
	}
	if width < 1 or height < 1 or width > 2147483647 or height > 2147483647 {
		return error(bad("PNG dimensions out of range"))
	}

	count := pixel_count(width, height, max_pixels)?
	if color == 3 and palette.is_empty() {
		return error(bad("indexed PNG without a palette"))
	}

	samples := png_channels(color)
	bits_per_pixel := samples * depth
	expected := png_raw_size(width, height, bits_per_pixel, interlaced)

	// The inflate budget is the size the header implies, so a bomb stops at that bound.
	raw := decompress(idat.build(), CompressionFormat.Zlib, expected)?
	if raw.length() != expected {
		return error(
			bad(
				f"PNG pixel data is {raw.length()} bytes, expected {expected}"
			)
		)
	}

	// Output layout. A tRNS chunk adds alpha to gray, RGB and indexed images.
	keyed := not transparency.is_empty()
	var m UInt = 4
	if color == 0 and keyed { m = 2 }
	if color == 0 and not keyed { m = 1 }
	if color == 2 and not keyed { m = 3 }
	if color == 3 and not keyed { m = 3 }
	if color == 4 { m = 2 }

	var pixels = zeroed(count * m)
	var step UInt = 1
	if bits_per_pixel >= 8 { step = bits_per_pixel / 8 }

	top := ((1 << (depth.to_int() or 0)).to_uint64() or 0) - 1
	var pos UInt = 0

	for pass in png_passes(interlaced) {
		pw := (width + pass[2] - 1 - pass[0]) / pass[2]
		ph := (height + pass[3] - 1 - pass[1]) / pass[3]
		if pw == 0 or ph == 0 { continue }

		row_bytes := (pw * bits_per_pixel + 7) / 8
		var prev = zero_words(row_bytes)

		for row in 0..ph {
			filter := raw.get(pos).to_uint64()
			if filter > 4 { return error(bad(f"PNG filter type {filter}")) }

			var cur = zero_words(row_bytes)

			for i in 0..row_bytes {
				x := raw.get(pos + 1 + i).to_uint64()
				var a UInt = 0
				var c UInt = 0

				if i >= step {
					a = cur[i - step]
					c = prev[i - step]
				}

				b := prev[i]
				var v = x

				if filter == 1 {
					v = x + a
				} else if filter == 2 {
					v = x + b
				} else if filter == 3 {
					v = x + (a + b) / 2
				} else if filter == 4 {
					v = x + paeth(a, b, c)
				}

				cur[i] = v % 256
			}

			pos += 1 + row_bytes

			y := pass[1] + row * pass[3]

			for px in 0..pw {
				out := (y * width + pass[0] + px * pass[2]) * m

				if color == 3 or color == 0 {
					var v UInt = 0

					if depth == 16 {
						v = cur[px * 2] * 256 + cur[px * 2 + 1]
					} else if depth == 8 {
						v = cur[px]
					} else {
						bit := px * depth
						shift := (8 - depth - bit % 8).to_int() or 0
						v = (cur[bit / 8] >>> shift) & top
					}

					if color == 3 {
						if v * 3 + 2 >= palette.length() {
							return error(bad(f"PNG palette index {v} out of range"))
						}

						pixels[out] = byte_up(palette[v * 3])
						pixels[out + 1] = byte_up(palette[v * 3 + 1])
						pixels[out + 2] = byte_up(palette[v * 3 + 2])

						if keyed {
							pixels[out + 3] = byte(255)
							if v < transparency.length() {
								pixels[out + 3] = byte_up(transparency[v])
							}
						}
					} else {
						var level = v
						if depth == 16 { level = v / 256 }
						if depth < 8 { level = v * 255 / top }
						pixels[out] = byte_up(level)

						if keyed {
							opaque := if transparency.length() >= 2 {
								v != transparency[0] * 256 + transparency[1]
							} else {
								true
							}
							pixels[out + 1] = if opaque { byte(255) } else { byte(0) }
						}
					}
				} else {
					width_bytes := depth / 8
					for ch in 0..samples {
						pixels[out + ch] = byte_up(
							cur[
								(
									px * samples + ch
								) * width_bytes
							]
						)
					}

					if color == 2 and keyed {
						var hit = transparency.length() >= 6

						if hit {
							for ch in 0..RGB_CHANNELS {
								sample := if depth == 16 {
									cur[(px * 3 + ch) * 2] * 256 + cur[
										(
											px * 3 + ch
										) * 2 + 1
									]
								} else {
									cur[px * 3 + ch]
								}
								if (
									sample != transparency[
										ch * 2
									] * 256 + transparency[ch * 2 + 1]
								) {
									hit = false
								}
							}
						}

						pixels[out + 3] = byte(if hit { 0 } else { 255 })
					}
				}
			}

			prev = cur
		}
	}

	return ok(Raster(width, height, m, pixels))
}

fn put_be32(var out BytesBuilder, value UInt) Void {
	out.append(byte_up((value >>> 24) & 255))
	out.append(byte_up((value >>> 16) & 255))
	out.append(byte_up((value >>> 8) & 255))
	out.append(byte_up(value & 255))
}

fn png_chunk(var out BytesBuilder, kind String, body Bytes) Void {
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
// residuals' costs. Each type has its own loops: the first `step` bytes have no left
// neighbour.
fn filter_with(row, prev List[UInt], step, filter UInt, var out List[UInt]) UInt {
	n := row.length()
	first := if step < n { step } else { n }
	var cost UInt = 0

	if filter == 0 {
		for i in 0..n {
			r := row[i]
			out.append(r)
			cost += residual_cost(r)
		}

		return cost
	}

	if filter == 1 {
		for i in 0..first {
			r := row[i]
			out.append(r)
			cost += residual_cost(r)
		}

		for i in first..n {
			r := (row[i] + 256 - (row[i - step])) % 256
			out.append(r)
			cost += residual_cost(r)
		}

		return cost
	}

	if filter == 2 {
		for i in 0..n {
			r := (row[i] + 256 - (prev[i])) % 256
			out.append(r)
			cost += residual_cost(r)
		}

		return cost
	}

	if filter == 3 {
		for i in 0..first {
			r := (row[i] + 256 - (prev[i] / 2)) % 256
			out.append(r)
			cost += residual_cost(r)
		}

		for i in first..n {
			r := (row[i] + 256 - ((row[i - step] + prev[i]) / 2)) % 256
			out.append(r)
			cost += residual_cost(r)
		}

		return cost
	}

	for i in 0..first {
		r := (row[i] + 256 - (prev[i])) % 256
		out.append(r)
		cost += residual_cost(r)
	}

	for i in first..n {
		r := (row[i] + 256 - (paeth(row[i - step], prev[i], prev[i - step]))) % 256
		out.append(r)
		cost += residual_cost(r)
	}

	return cost
}

// Filters one row with the type whose residuals have the smallest absolute sum (the
// usual heuristic).
fn filter_row(row, prev List[UInt], step UInt) List[UInt] {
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
export fn encode_png(width, height, channels UInt, pixels List[UInt8]) Bytes! {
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
	var prev = zero_words(row_bytes)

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
