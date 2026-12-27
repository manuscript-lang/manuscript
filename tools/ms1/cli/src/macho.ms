// 64-bit little-endian Mach-O object and BSD archive symbol & __debug_info scanner
// (mirrors src/compiler/link/macho.c).
import Bytes from "@std/bytes.ms"

export type MachoSymbols {
	defined List[String]
	undefined List[String]
	debug Bool = false
}

export fn new_macho_symbols() MachoSymbols {
	return MachoSymbols(
		defined: List[String](), undefined: List[String](), debug: false
	)
}

fn within(length, at, size Int) Bool {
	return at >= 0 and size >= 0 and at <= length and size <= length - at
}

fn read_u32_le(data &Bytes, at Int) Int {
	b0 := data[at].to_int()
	b1 := data[at + 1].to_int()
	b2 := data[at + 2].to_int()
	b3 := data[at + 3].to_int()
	return b0 + b1 * 256 + b2 * 65536 + b3 * 16777216
}

fn is_zero_u64(data &Bytes, at Int) Bool {
	for i in 0..8 {
		if data[at + i] != 0 { return false }
	}
	return true
}

fn matches_debug_info_name(data &Bytes, at Int) Bool {
	// "__debug_info\0" (13 bytes)
	expected := "__debug_info".to_bytes()
	for i in 0..12 {
		if data[at + i] != expected[i] { return false }
	}
	return data[at + 12] == 0
}

fn note_debug_sections(
	data &Bytes, base, command, size Int, var out &MachoSymbols
) Void {
	// LC_SEGMENT_64: nsects at offset 64, header size 72, section_64 size 80.
	sections := read_u32_le(data, base + command + 64)

	for index in 0..sections {
		if 72 + (index + 1) * 80 > size { break }

		at := base + command + 72 + index * 80
		if matches_debug_info_name(data, at) {
			out.debug = true
		}
	}
}

fn note_symbol(
	data &Bytes, base, entry, strings, string_size Int, var out &MachoSymbols
) Void {
	name := read_u32_le(data, base + entry)
	sym_type := data[base + entry + 4].to_int()

	// Global iff (type & N_STAB(0xe0)) == 0 && (type & (N_EXT(0x01) | N_PEXT(0x10))) ==
	// N_EXT
	is_global := ((sym_type & 224) == 0 and (sym_type & 17) == 1 and name < string_size)
	if not is_global { return }

	var length = 0
	while name + length < string_size and data[base + strings + name + length] != 0 {
		length += 1
	}
	if length == 0 { return }

	sym := data.view(
		(base + strings + name).to_uint64_wrapping(),
		(base + strings + name + length).to_uint64_wrapping()
	).decode_utf8()
	if sym == null { return }

	// Undefined iff (type & N_TYPE(0x0e)) == 0 && n_value == 0
	is_undef := (sym_type & 14) == 0 and is_zero_u64(data, base + entry + 8)

	if is_undef {
		out.undefined.append(sym.clone())
	} else {
		out.defined.append(sym.clone())
	}
}

fn note_symbol_table(
	data &Bytes, base, length, command Int, var out &MachoSymbols
) Void {
	sym_off := read_u32_le(data, base + command + 8)
	sym_count := read_u32_le(data, base + command + 12)
	str_off := read_u32_le(data, base + command + 16)
	str_size := read_u32_le(data, base + command + 20)
	if (
		not within(length, sym_off, sym_count * 16)
		or not within(length, str_off, str_size)
	) {
		return
	}

	for index in 0..sym_count {
		note_symbol(data, base, sym_off + index * 16, str_off, str_size, out)
	}
}

fn read_macho_object(data &Bytes, base, length Int, var out &MachoSymbols) Void {
	// MH_MAGIC_64 = 0xfeedfacf = 4277009103; header size = 32
	if length < 32 or read_u32_le(data, base) != 4277009103 { return }

	commands := read_u32_le(data, base + 16)
	var at = 32

	for _index in 0..commands {
		if not within(length, at, 8) { return }

		cmd := read_u32_le(data, base + at)
		sz := read_u32_le(data, base + at + 4)
		if sz < 8 or not within(length, at, sz) { return }

		if cmd == 25 and sz >= 72 {
			note_debug_sections(data, base, at, sz, out)
		} else if cmd == 2 and sz >= 24 {
			note_symbol_table(data, base, length, at, out)
		}

		at += sz
	}
}

fn parse_decimal(data &Bytes, start, count Int) Int {
	var value = 0

	for i in 0..count {
		b := data[start + i]
		if b < b'0' or b > b'9' { break }

		value = value * 10 + (b.to_int() - 48)
	}

	return value
}

fn starts_with_bytes_at(data &Bytes, at Int, prefix &Bytes) Bool {
	plen := prefix.length()
	if not within(data.length().to_int_wrapping(), at, plen.to_int_wrapping()) {
		return false
	}

	for i in 0..plen {
		if data[at + i.to_int_wrapping()] != prefix[i] { return false }
	}
	return true
}

// Scans a 64-bit Mach-O object or BSD archive (`!<arch>\n`) and appends global defined
// and undefined symbols (and `__debug_info` presence) to `out`.
export fn collect_macho_symbols(data &Bytes, var out &MachoSymbols) Void {
	magic := "!<arch>\n".to_bytes()

	if not data.starts_with(magic) {
		read_macho_object(data, 0, data.length().to_int_wrapping(), out)
		return
	}

	bsd_long := "#1/".to_bytes()
	total := data.length()
	var at = magic.length()

	while within(total.to_int_wrapping(), at.to_int_wrapping(), 60) {
		size := parse_decimal(data, (at + 48).to_int_wrapping(), 10)
		body := at + 60
		if not within(total.to_int_wrapping(), body.to_int_wrapping(), size) { return }

		skip := if starts_with_bytes_at(data, at.to_int_wrapping(), bsd_long) {
			parse_decimal(data, (at + 3).to_int_wrapping(), 13)
		} else {
			0
		}
		if skip <= size {
			read_macho_object(data, body.to_int_wrapping() + skip, size - skip, out)
		}
		at = (body.to_int_wrapping() + size + (size % 2)).to_uint64_wrapping()
	}
}
