import (
	Bytes from "@std/bytes.ms",
	bad, pixel_count, unsupported from "@std/image/codec.ms",
	Image from "@std/image/image.ms",
	jpeg_zigzag from "@std/image/jpeg_tables.ms",

	BLOCK_COEFS, HUFFMAN_LENGTHS, JpegBits, JpegComponent, JpegHuffman, JpegScan,
	NO_CODE, build_huffman, empty_huffman, jpeg_raster from "@std/internal/jpeg.ms",
)

// A scan header: the scan and the Huffman table selectors of each member component.
type JpegScanHeader {
	scan JpegScan
	dc_ids, ac_ids List[UInt]
}

// The quantization table of 64 entries (bytes or, with `precision` 1, 16-bit values) at
// `at`, in natural order.
fn jpeg_quant_table(data &Bytes, at, precision UInt) List[Int]! {
	var table = [0].repeated(BLOCK_COEFS)

	for zi in 0..BLOCK_COEFS {
		v := if precision == 1 {
			data.uint16_be(at + zi * 2)?.to_uint64()
		} else {
			data.get(at + zi).to_uint64()
		}
		if v == 0 { return error(bad("zero JPEG quantizer")) }

		table[jpeg_zigzag[zi]] = v.to_int() or 0
	}

	return ok(table)
}

// Whether `marker` stands alone, with no length or body: TEM, RSTn and the padding 0.
fn is_standalone_marker(marker UInt) Bool {
	return marker == 1 or (marker >= 208 and marker <= 215) or marker == 0
}

// Blocks a lone component codes along one axis, not padded to whole MCUs.
fn single_blocks(pixels, factor, max_factor UInt) UInt {
	return ((pixels * factor + max_factor - 1) / max_factor + 7) / 8
}

// The length of the segment whose length field is at `at`, checked against the data.
fn segment_length(data &Bytes, at UInt) UInt! {
	if at + 2 > data.length() { return error(bad("truncated JPEG segment")) }

	length := data.uint16_be(at)?.to_uint64()
	if length < 2 or at + length > data.length() {
		return error(bad("truncated JPEG segment"))
	}

	return ok(length)
}

// What the segments read so far define.
type JpegDecoder {
	quants List[List[Int]] = [[], [], [], []]
	dc_tables List[JpegHuffman] = [empty_huffman()].repeated(4)
	ac_tables List[JpegHuffman] = [empty_huffman()].repeated(4)
	comps List[JpegComponent] = []
	width, height UInt = 0
	progressive, have_frame, have_scan Bool = false
	restart UInt = 0
	adobe UInt = NO_CODE
	jfif Bool = false
	hmax, vmax UInt = 1
	mcus_x, mcus_y UInt = 0
}

// A DQT segment: one or more tables.
fn var JpegDecoder.read_quant(data &Bytes, body, end UInt) Void! {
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

		self.quants[id] = jpeg_quant_table(data, p + 1, precision)?
		p += 1 + size
	}
}

// A DHT segment: one or more tables.
fn var JpegDecoder.read_huffman(data &Bytes, body, end UInt) Void! {
	var p UInt = body

	while p < end {
		if p + 17 > end { return error(bad("truncated JPEG Huffman table")) }

		table_class := data.get(p).to_uint64() / 16
		id := data.get(p).to_uint64() % 16
		if table_class > 1 or id > 3 { return error(bad("bad JPEG Huffman table")) }

		counts := (0..HUFFMAN_LENGTHS).map(zi => data.get(p + 1 + zi).to_uint64())
		total := counts.sum()
		if total > 256 or p + 17 + total > end {
			return error(bad("truncated JPEG Huffman table"))
		}

		values := (0..total).map(zi => data.get(p + 17 + zi).to_uint64())
		table := build_huffman(counts, values)?

		if table_class == 0 { self.dc_tables[id] = table } else { self.ac_tables[id] = table }

		p += 17 + total
	}
}

// Checks the frame header at `body` and records the size; returns the component count.
fn var JpegDecoder.frame_header(data &Bytes, body, length UInt) UInt! {
	if length < 8 { return error(bad("truncated JPEG frame header")) }
	if data.get(body) != 8 {
		return error(unsupported(f"JPEG sample precision {data.get(body)}"))
	}

	self.height = data.uint16_be(body + 1).get_or(0).to_uint64()
	self.width = data.uint16_be(body + 3).get_or(0).to_uint64()

	count := data.get(body + 5).to_uint64()
	if self.height == 0 {
		return error(unsupported("JPEG with deferred height (DNL)"))
	}
	if self.width == 0 or (count != 1 and count != 3 and count != 4) {
		return error(unsupported(f"JPEG with {count} components or zero width"))
	}
	if length != 8 + count * 3 { return error(bad("bad JPEG frame header length")) }

	return ok(count)
}

// Adds the component whose frame header entry starts at `q`.
fn var JpegDecoder.add_component(data &Bytes, q UInt) Void! {
	id := data.get(q).to_uint64()
	if self.component_index(id) != NO_CODE {
		return error(bad("duplicate JPEG component id"))
	}

	h := data.get(q + 1).to_uint64() / 16
	v := data.get(q + 1).to_uint64() % 16
	tq := data.get(q + 2).to_uint64()
	if h < 1 or h > 4 or v < 1 or v > 4 or tq > 3 {
		return error(bad("bad JPEG component"))
	}

	self.comps.append(JpegComponent(id, h, v, tq, 0, 0, List[Int](), List[Int](), 0))
	self.hmax = self.hmax.max(h)
	self.vmax = self.vmax.max(v)
}

// An SOF segment. Only one frame is allowed.
fn var JpegDecoder.read_frame(
	data &Bytes, marker, body, length UInt, max_pixels UInt?
) Void! {
	if self.have_frame { return error(bad("multiple JPEG frames")) }

	count := self.frame_header(data, body, length)?
	void pixel_count(self.width, self.height, max_pixels)?
	self.progressive = marker == 194
	for i in 0..count {
		self.add_component(data, body + 6 + i * 3)?
	}
	self.mcus_x = (self.width + self.hmax * 8 - 1) / (self.hmax * 8)
	self.mcus_y = (self.height + self.vmax * 8 - 1) / (self.vmax * 8)

	for i in 0..count {
		self.comps[i].blocks_wide = self.mcus_x * self.comps[i].h
		self.comps[i].blocks_high = self.mcus_y * self.comps[i].v
	}

	self.have_frame = true
}

// Segments that only record a table or a flag: DQT, DHT, DRI, Adobe APP14 and JFIF.
fn var JpegDecoder.read_misc(data &Bytes, marker, body, length UInt) Void! {
	match marker.to_int_wrapping() {
		219 => return self.read_quant(data, body, body + length - 2)
		196 => return self.read_huffman(data, body, body + length - 2)
		221 => return self.read_restart_interval(data, body, length)
		238 => self.read_adobe(data, body, length)
		224 => self.jfif = true
		_ => return ok()
	}
}

// Reads the restart interval of a DRI segment.
fn var JpegDecoder.read_restart_interval(data &Bytes, body, length UInt) Void! {
	if length != 4 { return error(bad("bad JPEG restart interval")) }

	self.restart = data.uint16_be(body)?.to_uint64()
}

// Reads the colour transform of an Adobe APP14 segment; other APP14 segments are
// ignored.
fn var JpegDecoder.read_adobe(data &Bytes, body, length UInt) Void {
	if length < 14 or data.view(body, body + 3) != "Ado".view_bytes() { return }

	self.adobe = data.get(body + 11).to_uint64()
}

// The index of the component with frame id `id`, or NO_CODE; the last of several wins.
fn JpegDecoder.component_index(id UInt) UInt {
	var found UInt = NO_CODE
	for c in 0..self.comps.length() {
		if self.comps[c].id == id { found = c }
	}
	return found
}

// The member components and table selectors of the SOS header at `body`.
fn JpegDecoder.scan_members(data &Bytes, body, ns UInt) JpegScanHeader! {
	var members = List[UInt]()
	var dc_ids = List[UInt]()
	var ac_ids = List[UInt]()

	for i in 0..ns {
		q := body + 1 + i * 2
		found := self.component_index(data.get(q).to_uint64())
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

	return ok(
		JpegScanHeader(
			JpegScan(members, 0, 63, 0, 0, self.progressive), dc_ids, ac_ids
		)
	)
}

// Reads a progressive scan's spectral selection and approximation bits at `tail`.
fn var JpegDecoder.read_spectral(
	data &Bytes, tail UInt, var head &JpegScanHeader
) Void! {
	if not self.progressive { return ok(void) }

	ss := data.get(tail).to_uint64()
	se := data.get(tail + 1).to_uint64()
	ah := data.get(tail + 2).to_uint64() / 16
	al := data.get(tail + 2).to_uint64() % 16
	if ss > se or se > 63 or ah > 13 or al > 13 {
		return error(bad("bad JPEG spectral selection"))
	}
	if ss == 0 and se != 0 { return error(bad("progressive DC scan with AC range")) }
	if ss > 0 and head.scan.members.length() != 1 {
		return error(bad("progressive AC scan with several components"))
	}

	head.scan.ss = ss
	head.scan.se = se
	head.scan.ah = ah
	head.scan.al = al
}

// The SOS header at `body`, with its length checked.
fn var JpegDecoder.scan_header(data &Bytes, body, length UInt) JpegScanHeader! {
	if not self.have_frame { return error(bad("JPEG scan before frame header")) }
	if length < 6 or body >= data.length() {
		return error(bad("bad JPEG scan header"))
	}

	ns := data.get(body).to_uint64()
	if ns < 1 or ns > 4 or length != 6 + ns * 2 {
		return error(bad("bad JPEG scan header"))
	}

	var head = self.scan_members(data, body, ns)?
	self.read_spectral(data, body + 1 + ns * 2, head)?
	return ok(head)
}

// Blocks a lone component codes, not padded to whole MCUs.
fn JpegDecoder.single_blocks_wide(c UInt) UInt {
	return single_blocks(self.width, self.comps[c].h, self.hmax)
}

fn JpegDecoder.single_blocks_high(c UInt) UInt {
	return single_blocks(self.height, self.comps[c].v, self.vmax)
}

// Blocks the scan codes in total.
fn JpegDecoder.coded_blocks(members &List[UInt]) UInt {
	if members.length() == 1 {
		return self.single_blocks_wide(members[0]) * self.single_blocks_high(members[0])
	}

	per_mcu := members.map(c => self.comps[c].h * self.comps[c].v).sum()
	return self.mcus_x * self.mcus_y * per_mcu
}

// Allocates the coefficients of component `c` on its first scan; a progressive image
// has to start with a DC scan.
fn var JpegDecoder.allocate_member(head &JpegScanHeader, c UInt) Void! {
	if self.progressive and (head.scan.ss != 0 or head.scan.ah != 0) {
		return error(bad("progressive scan precedes its DC scan"))
	}
	if self.quants[self.comps[c].tq].is_empty() {
		return error(bad("JPEG uses a missing quantization table"))
	}

	self.comps[c].quant = self.quants[self.comps[c].tq].clone()
	self.comps[c].coef = [0].repeated(
		self.comps[c].blocks_wide * self.comps[c].blocks_high * BLOCK_COEFS
	)
}

// Allocates member `m`'s coefficients on its first scan and checks the tables it needs.
fn var JpegDecoder.ready_member(head &JpegScanHeader, m UInt) Void! {
	c := head.scan.members[m]
	if self.comps[c].coef.is_empty() { self.allocate_member(head, c)? }

	needs_dc := not self.progressive or (head.scan.ss == 0 and head.scan.ah == 0)
	needs_ac := not self.progressive or head.scan.ss > 0
	if needs_dc and self.dc_tables[head.dc_ids[m]].mincode.is_empty() {
		return error(bad("JPEG scan uses a missing DC table"))
	}
	if needs_ac and self.ac_tables[head.ac_ids[m]].mincode.is_empty() {
		return error(bad("JPEG scan uses a missing AC table"))
	}

	self.comps[c].pred = 0
}

// Handles a restart point: drops the partial byte, consumes the RSTn marker, and resets
// the predictions.
fn var JpegDecoder.restart_at(data &Bytes, var bits &JpegBits) Void! {
	bits.count = 0
	bits.acc = 0
	if bits.pos >= data.length() or data.get(bits.pos) != 0xFF {
		return error(bad("missing JPEG restart marker"))
	}

	while bits.pos < data.length() and data.get(bits.pos) == 0xFF {
		bits.pos += 1
	}
	if bits.pos >= data.length() {
		return error(bad("missing JPEG restart marker"))
	}

	rst := data.get(bits.pos)
	if rst < 0xD0 or rst > 0xD7 { return error(bad("missing JPEG restart marker")) }

	bits.pos += 1
	bits.eobrun = 0
	for c in bits.scan.members {
		self.comps[c].pred = 0
	}
}

// Decodes the blocks of the scan's unit (MCU, or lone-component block) at (`ux`, `uy`).
fn var JpegDecoder.decode_unit(
	data &Bytes, var bits &JpegBits, head &JpegScanHeader, ux, uy UInt
) Void {
	single := head.scan.members.length() == 1

	for m in 0..head.scan.members.length() {
		c := head.scan.members[m]
		wide := self.comps[c].blocks_wide
		rows UInt := if single { 1 } else { self.comps[c].v }
		cols UInt := if single { 1 } else { self.comps[c].h }

		for v in 0..rows {
			for h in 0..cols {
				base := ((uy * rows + v) * wide + ux * cols + h) * BLOCK_COEFS
				bits.block(
					data, self.comps[c], base, self.dc_tables[head.dc_ids[m]],
					self.ac_tables[head.ac_ids[m]]
				)
			}
		}
	}
}

// Decodes `units` units in `across` columns, honoring restart intervals.
fn var JpegDecoder.decode_units(
	data &Bytes, var bits &JpegBits, head &JpegScanHeader, units, across UInt
) Void! {
	for step in 0..units {
		if self.restart > 0 and step > 0 and step % self.restart == 0 {
			self.restart_at(data, bits)?
		}
		self.decode_unit(data, bits, head, step % across, step / across)
		if bits.failed { return error(bad("corrupt or truncated JPEG data")) }
	}
}

// An SOS segment and its entropy-coded data; returns where the data ends.
fn var JpegDecoder.read_scan(data &Bytes, body, end, length UInt) UInt! {
	head := self.scan_header(data, body, length)?
	members := head.scan.members
	single := members.length() == 1
	coded := self.coded_blocks(members)
	if (
		not (self.progressive and head.scan.ss > 0)
		and coded > (data.length() - end) * 8 + 64
	) {
		return error(bad("JPEG scan is longer than its data"))
	}

	for m in 0..members.length() {
		self.ready_member(head, m)?
	}

	var bits = JpegBits(end, 0, 0, false, 0, head.scan.clone())
	units := if single { coded } else { self.mcus_x * self.mcus_y }
	across := if single { self.single_blocks_wide(members[0]) } else { self.mcus_x }
	self.decode_units(data, bits, head, units, across)?
	self.have_scan = true
	return ok(scan_end(data, bits.pos))
}

// Handles the segment of `marker` whose length field is at `at`; returns where the next
// marker starts.
fn var JpegDecoder.segment(data &Bytes, marker, at UInt, max_pixels UInt?) UInt! {
	if marker == 216 { return error(bad("nested JPEG start marker")) }
	if is_standalone_marker(marker) { return ok(at) }

	length := segment_length(data, at)?
	body := at + 2
	end := at + length
	if marker == 218 { return self.read_scan(data, body, end, length) }

	if marker >= 192 and marker <= 194 {
		self.read_frame(data, marker, body, length, max_pixels)?
	}
	if jpeg_unsupported(marker) {
		return error(unsupported(
			f"JPEG process (marker {marker}); arithmetic and lossless coding are not supported"
		))
	}

	self.read_misc(data, marker, body, length)?
	return ok(end)
}

// Whether `marker` starts an arithmetic-coded, lossless or otherwise unsupported frame.
fn jpeg_unsupported(marker UInt) Bool {
	if marker == 195 { return true }
	return marker >= 197 and marker <= 207 and marker != 200 and marker != 204
}

// The marker at `at`, skipping fill bytes, and where its segment starts:
// `[marker, next]`.
fn jpeg_next_marker(data &Bytes, from UInt) List[UInt]! {
	var at UInt = from
	if at >= data.length() { return error(bad("truncated JPEG: missing EOI")) }
	if data.get(at) != 255 {
		return error(bad(f"expected a JPEG marker at byte {at}"))
	}

	while at < data.length() and data.get(at) == 255 {
		at += 1
	}
	if at >= data.length() { return error(bad("truncated JPEG marker")) }

	return ok([data.get(at).to_uint64(), at + 1])
}

fn components_ready(comps &List[JpegComponent]) Bool {
	for comp in comps {
		if comp.coef.is_empty() or comp.quant.is_empty() { return false }
	}
	return true
}

// Decodes a baseline or progressive Huffman-coded JPEG with 8-bit samples into a raster
// of 1 channel (gray) or 3 (RGB); CMYK and YCCK images are converted to RGB. Malformed
// data returns EBADMSG. An unsupported feature, such as arithmetic coding or another
// sample precision, returns ENOTSUP, and dimensions past `max_pixels` or the hard
// ceiling return EOVERFLOW.
export fn decode_jpeg(data &Bytes, max_pixels UInt?) Image! {
	if data.length() < 4 or data.uint16_be(0).get_or(0) != 0xFFD8 {
		return error(bad("not a JPEG"))
	}

	var decoder = JpegDecoder()
	var at UInt = 2

	while true {
		found := jpeg_next_marker(data, at)?
		if found[0] == 217 { break }

		at = decoder.segment(data, found[0], found[1], max_pixels)?
	}

	if not decoder.have_frame or not decoder.have_scan {
		return error(bad("JPEG has no image data"))
	}
	if not components_ready(decoder.comps) {
		return error(bad("JPEG missing component scan data"))
	}

	return ok(jpeg_raster(
		decoder.comps, decoder.width, decoder.height, decoder.adobe, decoder.jfif
	))
}

// First offset at or after `from` that starts a marker other than a stuffed zero, fill
// or restart.
fn scan_end(data &Bytes, from UInt) UInt {
	var at UInt = from

	while at + 1 < data.length() {
		b := data.get(at + 1).to_uint64()
		if (data.get(at) == 255 and b != 0 and b != 255 and (b < 208 or b > 215)) {
			return at
		}

		at += 1
	}

	return data.length()
}
