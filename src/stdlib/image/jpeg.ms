import (
	Bytes from "@std/bytes.ms",
	Raster,
	bad,
	byte,
	pixel_count,
	unsupported,
	zero_words,
	zeroed from "@std/image/codec.ms",
	jpeg_dct_matrix, jpeg_zeros, jpeg_zigzag from "@std/image/jpeg_tables.ms",
)

// ---- JPEG ----

DCT_SIZE UInt := 8
DCT_HALF UInt := 4
BLOCK_COEFS UInt := 64
HUFFMAN_LENGTHS UInt := 16
NO_CODE UInt := 18446744073709551615

// 2^n for a bit count.
fn pow2(n UInt) UInt {
	return (1 << (n.to_int() or 0)).to_uint64() or 0
}

type JpegHuffman {
	present Bool
	mincode List[UInt]
	// The largest code of each length, or NO_CODE when no code has that length.
	maxcode List[UInt]
	valptr List[UInt]
	values List[UInt]
}

type JpegComponent {
	id, h, v, tq UInt
	// Block grid padded to whole MCUs.
	blocks_wide, blocks_high UInt
	// 64 coefficients per block, natural order, quantized until the final pass.
	coef List[Int]
	quant List[Int]
	pred Int
}

type JpegBits {
	pos, acc, count UInt
	failed Bool
	eobrun UInt
}

fn var JpegBits.bit(data Bytes) UInt {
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
	return (self.acc >>> (self.count.to_int() or 0)) & 1
}

fn var JpegBits.receive(data Bytes, n UInt) UInt {
	var v UInt = 0
	for i in 0..n {
		v = v * 2 + self.bit(data)
	}
	return v
}

// Decodes one symbol, or null after setting `failed`.
fn var JpegBits.symbol(data Bytes, table JpegHuffman) UInt? {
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

fn jpeg_extend(value, size UInt) Int {
	if size == 0 { return 0 }

	signed := value.to_int() or 0
	if value < pow2(size - 1) { return signed - (pow2(size).to_int() or 0) + 1 }

	return signed
}

fn be16(data Bytes, at UInt) UInt {
	return data.get(at).to_uint64() * 256 + data.get(at + 1).to_uint64()
}

fn build_huffman(counts, values List[UInt]) JpegHuffman! {
	var mincode = zero_words(HUFFMAN_LENGTHS + 1)
	var maxcode List[UInt] = [NO_CODE].repeated(HUFFMAN_LENGTHS + 1)
	var valptr = zero_words(HUFFMAN_LENGTHS + 1)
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

	return ok(JpegHuffman(true, mincode, maxcode, valptr, values.clone()))
}

fn empty_huffman() JpegHuffman {
	return JpegHuffman(false, List[UInt](), List[UInt](), List[UInt](), List[UInt]())
}

// The parameters of one scan: the indexes of the components it codes, its spectral
// selection `ss` through `se`, and its successive approximation bits `ah` and `al`.
type JpegScan {
	members List[UInt]
	ss, se, ah, al UInt
	progressive Bool
}

fn jpeg_block(
	data Bytes, var bits JpegBits, var comp JpegComponent, base UInt, dc,
	ac JpegHuffman, scan JpegScan
) Void {
	if not scan.progressive {
		t := bits.symbol(data, dc)

		if t == null or t > 15 {
			bits.failed = true
			return
		}

		comp.pred += jpeg_extend(bits.receive(data, t), t)
		comp.coef[base] = comp.pred

		var zi UInt = 1

		while zi < BLOCK_COEFS {
			rs := bits.symbol(data, ac)
			if rs == null { return }

			r := rs / 16
			size := rs % 16

			if size == 0 {
				if r != 15 { break }

				zi += 16
			} else {
				zi += r

				if zi > 63 {
					bits.failed = true
					return
				}

				comp.coef[base + jpeg_zigzag[zi]] = jpeg_extend(
					bits.receive(data, size), size
				)
				zi += 1
			}
		}

		return
	}

	if scan.ss == 0 {
		if scan.ah == 0 {
			t := bits.symbol(data, dc)

			if t == null or t > 15 {
				bits.failed = true
				return
			}

			comp.pred += jpeg_extend(bits.receive(data, t), t)
			comp.coef[base] = comp.pred * (pow2(scan.al).to_int() or 0)
		} else {
			if bits.bit(data) == 1 {
				comp.coef[base] = comp.coef[base] | (pow2(scan.al).to_int() or 0)
			}
		}

		return
	}

	if scan.ah == 0 {
		if bits.eobrun > 0 {
			bits.eobrun -= 1
			return
		}

		var zi UInt = scan.ss

		while zi <= scan.se {
			rs := bits.symbol(data, ac)
			if rs == null { return }

			r := rs / 16
			size := rs % 16

			if size != 0 {
				zi += r

				if zi > 63 {
					bits.failed = true
					return
				}

				comp.coef[base + jpeg_zigzag[zi]] = (
					jpeg_extend(bits.receive(data, size), size)
					* (pow2(scan.al).to_int() or 0)
				)
				zi += 1
			} else if r == 15 {
				zi += 16
			} else {
				bits.eobrun = pow2(r)
				if r > 0 { bits.eobrun += bits.receive(data, r) }
				bits.eobrun -= 1
				break
			}
		}

		return
	}

	// AC refinement.
	p1 := pow2(scan.al).to_int() or 0
	m1 := 0 - p1
	var zi UInt = scan.ss

	if bits.eobrun == 0 {
		while zi <= scan.se {
			rs := bits.symbol(data, ac)
			if rs == null { return }

			var r = rs / 16
			var value = 0

			if rs % 16 != 0 {
				value = m1
				if bits.bit(data) == 1 { value = p1 }
			} else if r != 15 {
				bits.eobrun = pow2(r)
				if r > 0 { bits.eobrun += bits.receive(data, r) }
				break
			}

			var skipping = r

			while zi <= scan.se {
				at := base + jpeg_zigzag[zi]

				if comp.coef[at] != 0 {
					if bits.bit(data) == 1 and (comp.coef[at] & p1) == 0 {
						if comp.coef[at] >= 0 {
							comp.coef[at] += p1
						} else {
							comp.coef[at] += m1
						}
					}
				} else {
					if skipping == 0 { break }

					skipping -= 1
				}

				zi += 1
			}

			if value != 0 {
				if zi > 63 {
					bits.failed = true
					return
				}

				comp.coef[base + jpeg_zigzag[zi]] = value
			}

			zi += 1
			if bits.failed { return }
		}
	}

	if bits.eobrun > 0 {
		while zi <= scan.se {
			at := base + jpeg_zigzag[zi]

			if comp.coef[at] != 0 {
				if bits.bit(data) == 1 and (comp.coef[at] & p1) == 0 {
					if comp.coef[at] >= 0 {
						comp.coef[at] += p1
					} else {
						comp.coef[at] += m1
					}
				}
			}

			zi += 1
		}

		bits.eobrun -= 1
	}
}

// Dequantizes and inverse-transforms every block of `comp` into a padded sample plane.
fn jpeg_plane(comp JpegComponent) List[UInt8] {
	stride := comp.blocks_wide * DCT_SIZE
	var plane = zeroed(stride * comp.blocks_high * DCT_SIZE)
	var tmp = [0].repeated(BLOCK_COEFS)
	var c = [0].repeated(DCT_SIZE)

	for by in 0..comp.blocks_high {
		for bx in 0..comp.blocks_wide {
			base := (by * comp.blocks_wide + bx) * BLOCK_COEFS

			// Rows: tmp[y][x] = sum_u M[x][u] * F[y][u], kept at scale 64. The matrix
			// is symmetric (row 7 - x is row x with odd columns negated), so outputs x
			// and 7 - x are an even part plus or minus an odd part: half the
			// multiplications.
			for y in 0..DCT_SIZE {
				for u in 0..DCT_SIZE {
					c[u] = comp.coef[base + y * 8 + u] * comp.quant[y * 8 + u]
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

			for x in 0..DCT_SIZE {
				for y in 0..DCT_HALF {
					var even = 0
					var odd = 0

					for k in 0..DCT_HALF {
						even += jpeg_dct_matrix[y * 8 + 2 * k] * tmp[2 * k * 8 + x]
						odd += (
							jpeg_dct_matrix[y * 8 + 2 * k + 1]
							* tmp[(2 * k + 1) * 8 + x]
						)
					}

					plane[(by * 8 + y) * stride + bx * 8 + x] = byte(
						((even + odd + 131072) >> 18) + 128
					)
					plane[(by * 8 + 7 - y) * stride + bx * 8 + x] = byte(
						((even - odd + 131072) >> 18) + 128
					)
				}
			}
		}
	}

	return plane
}

// Decodes a baseline or progressive Huffman-coded JPEG with 8-bit samples into a raster
// of 1 channel (gray) or 3 (RGB); CMYK and YCCK images are converted to RGB. Malformed
// data returns EBADMSG. An unsupported feature, such as arithmetic coding or another
// sample precision, returns ENOTSUP, and dimensions past `max_pixels` or the hard
// ceiling return EOVERFLOW.
export fn decode_jpeg(data Bytes, max_pixels UInt?) Raster! {
	n := data.length()
	if n < 4 or data.get(0).to_uint64() != 255 or data.get(1).to_uint64() != 216 {
		return error(bad("not a JPEG"))
	}

	var quants = [List[Int](), List[Int](), List[Int](), List[Int]()]
	var dc_tables = [empty_huffman(), empty_huffman(), empty_huffman(), empty_huffman()]
	var ac_tables = [empty_huffman(), empty_huffman(), empty_huffman(), empty_huffman()]
	var comps = List[JpegComponent]()
	var width UInt = 0
	var height UInt = 0
	var progressive = false
	var have_frame = false
	var have_scan = false
	var restart UInt = 0
	var adobe UInt = NO_CODE
	var jfif = false
	var hmax UInt = 1
	var vmax UInt = 1
	var mcus_x UInt = 0
	var mcus_y UInt = 0
	var at UInt = 2
	var done = false

	while not done {
		// Find the next marker, skipping fill bytes.
		if at >= n { return error(bad("truncated JPEG: missing EOI")) }
		if data.get(at).to_int() != 255 {
			return error(bad(f"expected a JPEG marker at byte {at}"))
		}

		while at < n and data.get(at).to_uint64() == 255 {
			at += 1
		}
		if at >= n { return error(bad("truncated JPEG marker")) }

		marker := data.get(at).to_uint64()
		at += 1

		if marker == 217 {
			done = true
		} else if marker == 216 {
			return error(bad("nested JPEG start marker"))
		} else if marker == 1 or (marker >= 208 and marker <= 215) or marker == 0 {
			void
		} else {
			if at + 2 > n { return error(bad("truncated JPEG segment")) }

			length := be16(data, at)
			if length < 2 or at + length > n {
				return error(bad("truncated JPEG segment"))
			}

			body := at + 2
			end := at + length

			if marker == 219 {
				var p UInt = body

				while p < end {
					precision := data.get(p).to_uint64() / 16
					id := data.get(p).to_uint64() % 16
					if id > 3 or precision > 1 {
						return error(bad("bad JPEG quantization table"))
					}

					var size UInt = 64
					if precision == 1 { size = 128 }
					if p + 1 + size > end {
						return error(bad("truncated JPEG quantization table"))
					}

					var table = [0].repeated(BLOCK_COEFS)

					for zi in 0..BLOCK_COEFS {
						var v = data.get(p + 1 + zi).to_uint64()
						if precision == 1 { v = be16(data, p + 1 + zi * 2) }
						if v == 0 { return error(bad("zero JPEG quantizer")) }

						table[jpeg_zigzag[zi]] = v.to_int() or 0
					}

					quants[id] = table
					p += 1 + size
				}

				at = end
			} else if marker == 196 {
				var p UInt = body

				while p < end {
					if p + 17 > end {
						return error(bad("truncated JPEG Huffman table"))
					}

					table_class := data.get(p).to_uint64() / 16
					id := data.get(p).to_uint64() % 16
					if table_class > 1 or id > 3 {
						return error(bad("bad JPEG Huffman table"))
					}

					var counts = List[UInt]()
					var total UInt = 0

					for zi in 0..HUFFMAN_LENGTHS {
						counts.append(data.get(p + 1 + zi).to_uint64())
						total += counts[zi]
					}

					if total > 256 or p + 17 + total > end {
						return error(bad("truncated JPEG Huffman table"))
					}

					values := (0..total).map(zi => data.get(p + 17 + zi).to_uint64())
					table := build_huffman(counts, values)?

					if table_class == 0 {
						dc_tables[id] = table
					} else {
						ac_tables[id] = table
					}

					p += 17 + total
				}

				at = end
			} else if marker == 192 or marker == 193 or marker == 194 {
				if have_frame { return error(bad("multiple JPEG frames")) }
				if length < 8 { return error(bad("truncated JPEG frame header")) }
				if data.get(body).to_uint64() != 8 {
					return error(unsupported(f"JPEG sample precision {data.get(body)}"))
				}

				height = be16(data, body + 1)
				width = be16(data, body + 3)

				count := data.get(body + 5).to_uint64()
				if height == 0 {
					return error(unsupported("JPEG with deferred height (DNL)"))
				}
				if width == 0 or (count != 1 and count != 3 and count != 4) {
					return error(
						unsupported(
							f"JPEG with {count} components or zero width"
						)
					)
				}
				if length != 8 + count * 3 {
					return error(bad("bad JPEG frame header length"))
				}

				_total := pixel_count(width, height, max_pixels)?
				progressive = marker == 194

				for i in 0..count {
					q := body + 6 + i * 3
					h := data.get(q + 1).to_uint64() / 16
					v := data.get(q + 1).to_uint64() % 16
					tq := data.get(q + 2).to_uint64()
					if h < 1 or h > 4 or v < 1 or v > 4 or tq > 3 {
						return error(bad("bad JPEG component"))
					}

					comps.append(JpegComponent(
						data.get(q).to_uint64(), h, v, tq, 0, 0, List[Int](),
						List[Int](), 0
					))
					hmax = hmax.max(h)
					vmax = vmax.max(v)
				}

				mcus_x = (width + hmax * 8 - 1) / (hmax * 8)
				mcus_y = (height + vmax * 8 - 1) / (vmax * 8)

				for i in 0..count {
					comps[i].blocks_wide = mcus_x * comps[i].h
					comps[i].blocks_high = mcus_y * comps[i].v
				}

				have_frame = true
				at = end
			} else if marker == 221 {
				if length != 4 { return error(bad("bad JPEG restart interval")) }

				restart = be16(data, body)
				at = end
			} else if marker == 238 {
				if (
					length >= 14 and data.get(body).to_uint64() == 65
					and data.get(body + 1).to_uint64() == 100
					and data.get(body + 2).to_uint64() == 111
				) {
					adobe = data.get(body + 11).to_uint64()
				}
				at = end
			} else if marker == 224 {
				jfif = true
				at = end
			} else if (
				marker == 195
				or (
					marker >= 197 and marker <= 207 and marker != 196 and marker != 200
					and marker != 204
				)
			) {
				return error(unsupported(
					f"JPEG process (marker {marker}); arithmetic and lossless coding are not supported"
				))
			} else if marker == 218 {
				if not have_frame { return error(bad("JPEG scan before frame header")) }

				ns := data.get(body).to_uint64()
				if ns < 1 or ns > 4 or length != 6 + ns * 2 {
					return error(bad("bad JPEG scan header"))
				}

				var members = List[UInt]()
				var dc_ids = List[UInt]()
				var ac_ids = List[UInt]()

				for i in 0..ns {
					q := body + 1 + i * 2
					var found UInt = NO_CODE
					for c in 0..comps.length() {
						if comps[c].id == data.get(q).to_uint64() { found = c }
					}
					if found == NO_CODE {
						return error(bad("JPEG scan names an unknown component"))
					}
					if members.contains(found) {
						return error(bad("JPEG scan repeats a component"))
					}

					members.append(found)
					dc_ids.append(data.get(q + 1).to_uint64() / 16)
					ac_ids.append(data.get(q + 1).to_uint64() % 16)
					if dc_ids[i] > 3 or ac_ids[i] > 3 {
						return error(bad("bad JPEG table selector"))
					}
				}

				tail := body + 1 + ns * 2
				var ss UInt = data.get(tail).to_uint64()
				var se = data.get(tail + 1).to_uint64()
				ah := data.get(tail + 2).to_uint64() / 16
				al := data.get(tail + 2).to_uint64() % 16

				if not progressive {
					ss = 0
					se = 63
				} else {
					if ss > se or se > 63 or ah > 13 or al > 13 {
						return error(bad("bad JPEG spectral selection"))
					}
					if ss == 0 and se != 0 {
						return error(bad("progressive DC scan with AC range"))
					}
					if ss > 0 and ns != 1 {
						return error(bad("progressive AC scan with several components"))
					}
				}

				scan := JpegScan(members.clone(), ss, se, ah, al, progressive)

				// Blocks per component this scan codes, and the allocation budget
				// check.
				var coded UInt = 0

				if ns == 1 {
					c := members[0]
					cw := (width * comps[c].h + hmax - 1) / hmax
					ch := (height * comps[c].v + vmax - 1) / vmax
					coded = ((cw + 7) / 8) * ((ch + 7) / 8)
				} else {
					for c in members {
						coded += mcus_x * mcus_y * comps[c].h * comps[c].v
					}
				}

				if coded > (n - end) * 8 + 64 {
					return error(bad("JPEG scan is longer than its data"))
				}

				for m in 0..members.length() {
					c := members[m]

					if comps[c].coef.is_empty() {
						if progressive and (ss != 0 or ah != 0) {
							return error(bad("progressive scan precedes its DC scan"))
						}
						if quants[comps[c].tq].is_empty() {
							return error(bad("JPEG uses a missing quantization table"))
						}

						comps[c].quant = quants[comps[c].tq].clone()
						comps[c].coef = jpeg_zeros(
							comps[c].blocks_wide * comps[
								c
							].blocks_high * 64
						)
					}

					needs_dc := not progressive or (ss == 0 and ah == 0)
					needs_ac := not progressive or ss > 0
					if needs_dc and not dc_tables[dc_ids[m]].present {
						return error(bad("JPEG scan uses a missing DC table"))
					}
					if needs_ac and not ac_tables[ac_ids[m]].present {
						return error(bad("JPEG scan uses a missing AC table"))
					}

					comps[c].pred = 0
				}

				var bits = JpegBits(end, 0, 0, false, 0)
				var units = mcus_x * mcus_y
				if ns == 1 { units = coded }

				var across UInt = mcus_x
				if ns == 1 {
					across = ((width * comps[members[0]].h + hmax - 1) / hmax + 7) / 8
				}

				var step_index UInt = 0

				while step_index < units {
					if restart > 0 and step_index > 0 and step_index % restart == 0 {
						// Drop the partial byte; the next two bytes must be RSTn.
						bits.count = 0
						bits.acc = 0
						if bits.pos + 1 >= n or data.get(bits.pos).to_uint64() != 255 {
							return error(bad("missing JPEG restart marker"))
						}

						rst := data.get(bits.pos + 1).to_uint64()
						if rst < 208 or rst > 215 {
							return error(bad("missing JPEG restart marker"))
						}

						bits.pos += 2
						bits.eobrun = 0
						for c in members {
							comps[c].pred = 0
						}
					}

					ux := step_index % across
					uy := step_index / across

					for m in 0..members.length() {
						c := members[m]

						if ns == 1 {
							base := (uy * comps[c].blocks_wide + ux) * 64
							jpeg_block(
								data, bits, comps[c], base, dc_tables[dc_ids[m]],
								ac_tables[ac_ids[m]], scan
							)
						} else {
							for v in 0..comps[c].v {
								for h in 0..comps[c].h {
									base := (
										(
											(
												uy * comps[c].v + v
											) * comps[c].blocks_wide
											+ ux * comps[
												c
											].h
											+ h
										)
										* 64
									)
									jpeg_block(
										data, bits, comps[c], base,
										dc_tables[dc_ids[m]], ac_tables[ac_ids[m]], scan
									)
								}
							}
						}
					}

					if bits.failed {
						return error(bad("corrupt or truncated JPEG data"))
					}

					step_index += 1
				}

				have_scan = true

				// Resume at the marker that ends the entropy data.
				at = scan_end(data, bits.pos)
			} else {
				at = end
			}
		}
	}

	if not have_frame or not have_scan { return error(bad("JPEG has no image data")) }

	// Planes, then upsample + color convert.
	planes := comps.map(c => jpeg_plane(c))
	zi := comps.length()
	spans := comps.map(
		c => [(width * c.h + hmax - 1) / hmax, (height * c.v + vmax - 1) / vmax]
	)
	var m UInt = 3
	if zi == 1 { m = 1 }

	var pixels = zeroed(width * height * m)
	ycc := (
		zi == 3
		and adobe != 0
		and not (
			comps[0].id == 82 and comps[1].id == 71 and comps[2].id == 66 and not jfif
		)
	)

	// What each component's samples need, read once instead of per pixel.
	var strides = List[UInt]()
	var h_ratios = List[UInt]()
	var v_ratios = List[UInt]()
	var exacts = List[Bool]()

	for c in comps {
		strides.append(c.blocks_wide * DCT_SIZE)
		h_ratios.append(hmax / c.h)
		v_ratios.append(vmax / c.v)
		exacts.append(hmax % c.h == 0 and vmax % c.v == 0)
	}

	var s = [0, 0, 0, 0]
	var rows = comps.map(c => [0].repeated(width))

	for y in 0..height {
		for c in 0..zi {
			jpeg_fill_row(
				planes[c], strides[c], spans[c], y, width, h_ratios[c], v_ratios[c],
				exacts[c], rows[c]
			)
		}

		for x in 0..width {
			for c in 0..zi {
				s[c] = rows[c][x]
			}

			out := (y * width + x) * m

			if zi == 1 {
				pixels[out] = byte(s[0])
			} else if zi == 3 and not ycc {
				pixels[out] = byte(s[0])
				pixels[out + 1] = byte(s[1])
				pixels[out + 2] = byte(s[2])
			} else if zi == 3 {
				pixels[out] = byte(ycc_red(s[0], s[2]))
				pixels[out + 1] = byte(ycc_green(s[0], s[1], s[2]))
				pixels[out + 2] = byte(ycc_blue(s[0], s[1]))
			} else {
				// Four components: Adobe CMYK/YCCK store inverted ink, so a stored
				// value acts as its own transmittance.
				var t0 = s[0]
				var t1 = s[1]
				var t2 = s[2]
				var tk = s[3]

				if adobe == 2 {
					t0 = 255 - ycc_red(s[0], s[2])
					t1 = 255 - ycc_green(s[0], s[1], s[2])
					t2 = 255 - ycc_blue(s[0], s[1])
				}

				if adobe == NO_CODE {
					t0 = 255 - t0
					t1 = 255 - t1
					t2 = 255 - t2
					tk = 255 - tk
				}

				pixels[out] = byte(t0 * tk / 255)
				pixels[out + 1] = byte(t1 * tk / 255)
				pixels[out + 2] = byte(t2 * tk / 255)
			}
		}
	}

	return ok(Raster(width, height, m, pixels))
}

// First offset at or after `from` that starts a marker other than a stuffed zero, fill
// or restart.
fn scan_end(data Bytes, from UInt) UInt {
	var at UInt = from

	while at + 1 < data.length() {
		b := data.get(at + 1).to_uint64()
		if (
			data.get(at).to_uint64() == 255 and b != 0 and b != 255
			and (b < 208 or b > 215)
		) {
			return at
		}

		at += 1
	}

	return data.length()
}

// The neighbour of sample `p` the triangle filter blends with: the previous one or the
// next one, held inside the plane.
fn neighbour(p UInt, previous Bool, last UInt) UInt {
	if previous { return if p == 0 { 0 } else { p - 1 } }
	return (p + 1).min(last)
}

// Fills `row` with component samples of row `y` of the full-resolution grid.
fn jpeg_fill_row(
	plane List[UInt8], stride UInt, span List[UInt], y, width, hr, vr UInt, exact Bool,
	var row List[Int]
) Void {
	if hr == 1 and vr == 1 {
		base := y * stride
		for x in 0..width {
			row[x] = plane[base + x].to_int()
		}
		return
	}

	if exact and hr == 2 and vr == 2 and span[0] > 2 {
		last_x := span[0] - 1
		last_y := span[1] - 1
		py := (y / 2).min(last_y)
		ny := neighbour(py, y % 2 == 0, last_y)
		base := py * stride
		near_base := ny * stride

		for x in 0..width {
			px := (x / 2).min(last_x)
			nx := neighbour(px, x % 2 == 0, last_x)
			here := 3 * plane[base + px].to_int() + plane[near_base + px].to_int()
			near := 3 * plane[base + nx].to_int() + plane[near_base + nx].to_int()
			row[x] = (3 * here + near + 8 - ((x % 2).to_int() or 0)) / 16
		}

		return
	}

	for x in 0..width {
		row[x] = jpeg_sample(plane, stride, span, y, x, hr, vr, exact)
	}
}

// Reads component sample (x, y) of the full-resolution grid. A 2:1 ratio uses libjpeg's
// triangle filter ("fancy" upsampling) so output matches libjpeg; other ratios
// replicate the nearest sample.
fn jpeg_sample(
	plane List[UInt8], stride UInt, span List[UInt], y, x, hr, vr UInt, exact Bool
) Int {
	// libjpeg replicates, without the triangle filter, a horizontally halved plane that
	// is two samples wide or less.
	if (
		not exact or (hr == 1 and vr == 1) or hr > 2 or vr > 2
		or (hr == 2 and span[0] <= 2)
	) {
		return plane[(y / vr.max(1)) * stride + x / hr.max(1)].to_int()
	}

	last_x := span[0] - 1
	last_y := span[1] - 1
	px := (x / hr).min(last_x)
	py := (y / vr).min(last_y)

	if vr == 1 {
		here := plane[py * stride + px].to_int()
		near := plane[py * stride + neighbour(px, x % 2 == 0, last_x)].to_int()
		return (3 * here + near + (if x % 2 == 0 { 1 } else { 2 })) / 4
	}

	ny := neighbour(py, y % 2 == 0, last_y)

	if hr == 1 {
		here := plane[py * stride + px].to_int()
		near := plane[ny * stride + px].to_int()
		return (3 * here + near + (if y % 2 == 0 { 1 } else { 2 })) / 4
	}

	nx := neighbour(px, x % 2 == 0, last_x)
	here := 3 * plane[py * stride + px].to_int() + plane[ny * stride + px].to_int()
	near := 3 * plane[py * stride + nx].to_int() + plane[ny * stride + nx].to_int()
	return (3 * here + near + (if x % 2 == 0 { 8 } else { 7 })) / 16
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
