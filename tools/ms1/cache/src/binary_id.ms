// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read

// Extracts a 16-hex content identity from a compiled binary or shared library: ELF64
// NT_GNU_BUILD_ID, Mach-O LC_UUID (single + fat universal), or PE32+ RSDS CodeView
// GUID+age, falling back to SHA-256 of the file bytes when no embedded build ID is
// present.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",
	FileHandle, OpenMode, open, read_file from "@std/os/fs.ms",
	process_info from "@std/os/process.ms",
)

export CACHE_ID_LEN Int := 16
export CACHE_KEY_LEN Int := 32
HEADER_READ_CAP Int := 65536
NOTE_READ_CAP Int := 65536
MAX_ELF_PHNUM Int := 256
MAX_ELF_SHNUM Int := 1024
MAX_ELF_ENTSIZE Int := 1024
MAX_FAT_SLICES Int := 16
MAX_PE_SECTIONS Int := 128
MAX_PE_DEBUG_ENTRIES Int := 16

fn hex_nibble(n Int) UInt8 {
	if n < 10 { return (48 + n).to_uint8() or 48 }
	return (87 + n).to_uint8() or 97
}

// Encodes `data` as lowercase hexadecimal.
export fn bytes_to_hex(data &Bytes) String {
	var out = BytesBuilder()

	for i in 0..data.length().to_int_wrapping() {
		b := data.get(i.to_uint64_wrapping()).to_int()
		out.append(hex_nibble(b >> 4))
		out.append(hex_nibble(b & 15))
	}

	return out.build().decode_utf8() or ""
}

// Returns the 64-character lowercase SHA-256 hex digest of `data`.
export fn sha256_hex(data &Bytes) String {
	return bytes_to_hex(HashAlgorithm.Sha256.digest(data))
}

// Returns the first `len` hex characters of the SHA-256 digest of `data`.
export fn sha256_hex_prefix(data &Bytes, len Int) String {
	full := sha256_hex(data)
	if full.length().to_int_wrapping() <= len { return full }

	return full.view(0, len.to_uint64_wrapping()).clone()
}

fn u16_le(data &Bytes, off Int) Int {
	if off < 0 or off > (data.length() - 2).to_int_wrapping() { return -1 }

	v := data.uint16_le(off.to_uint64_wrapping())
	if v.is_error() { return -1 }

	return v.get().to_int()
}

fn u32_le(data &Bytes, off Int) Int {
	if off < 0 or off > (data.length() - 4).to_int_wrapping() { return -1 }

	v := data.uint32_le(off.to_uint64_wrapping())
	if v.is_error() { return -1 }

	return v.get().to_int()
}

fn u32_be(data &Bytes, off Int) Int {
	if off < 0 or off > (data.length() - 4).to_int_wrapping() { return -1 }

	v := data.uint32_be(off.to_uint64_wrapping())
	if v.is_error() { return -1 }

	return v.get().to_int()
}

fn u64_le(data &Bytes, off Int) Int {
	if off < 0 or off > (data.length() - 8).to_int_wrapping() { return -1 }

	v := data.int64_le(off.to_uint64_wrapping())
	if v.is_error() { return -1 }

	return v.get()
}

fn align4(n Int) Int {
	rem := n % 4
	if rem == 0 { return n }

	return n + (4 - rem)
}

fn read_chunk(h &FileHandle, off, size Int) Bytes? {
	if off < 0 or size <= 0 { return null }

	res := h.read_at(off.to_uint64_wrapping(), size.to_uint64_wrapping())
	if res.is_error() { return null }

	return res.get()
}

// Scans an ELF64 note region for NT_GNU_BUILD_ID (type 3, name "GNU\0").
fn scan_elf_notes(data &Bytes, off, size Int) Bytes? {
	if off < 0 or size <= 0 or size > data.length().to_int_wrapping() - off {
		return null
	}

	end := off + size
	var pos = off

	while end - pos >= 12 {
		namesz := u32_le(data, pos)
		descsz := u32_le(data, pos + 4)
		ntype := u32_le(data, pos + 8)
		if namesz < 0 or descsz < 0 or namesz > NOTE_READ_CAP or descsz > NOTE_READ_CAP {
			return null
		}

		name_aligned := align4(namesz)
		desc_aligned := align4(descsz)
		if name_aligned > end - (pos + 12) { return null }

		name_off := pos + 12
		desc_off := name_off + name_aligned
		if desc_aligned > end - desc_off { return null }

		next_pos := desc_off + desc_aligned
		if next_pos <= pos { return null }

		if (
			ntype == 3 and namesz == 4 and descsz > 0
			and data.get(name_off.to_uint64_wrapping()) == 71
			and data.get((name_off + 1).to_uint64_wrapping()) == 78
			and data.get((name_off + 2).to_uint64_wrapping()) == 85
			and data.get((name_off + 3).to_uint64_wrapping()) == 0
		) {
			slice := data.slice(
				desc_off.to_uint64_wrapping(), (desc_off + descsz).to_uint64_wrapping()
			)
			if slice.is_ok() { return slice.get() }
		}

		pos = next_pos
	}

	return null
}

fn is_elf64_le(hdr &Bytes) Bool {
	if hdr.length() < 64 { return false }
	return (
		hdr.get(0) == 127 and hdr.get(1) == 69 and hdr.get(2) == 76 and hdr.get(3) == 70
		and hdr.get(4) == 2 and hdr.get(5) == 1
	)
}

// Reads ELF64 PT_NOTE (or SHT_NOTE) NT_GNU_BUILD_ID from `data`.
fn parse_elf_build_id(data &Bytes) Bytes? {
	if not is_elf64_le(data) { return null }

	phoff := u64_le(data, 32)
	phentsize := u16_le(data, 54)
	phnum := u16_le(data, 56)

	if (
		phoff > 0 and phentsize >= 56 and phentsize <= MAX_ELF_ENTSIZE and phnum > 0
		and phnum <= MAX_ELF_PHNUM
	) {
		for i in 0..phnum {
			off_in_tbl := i * phentsize
			if (
				phoff > data.length().to_int_wrapping()
				or off_in_tbl > data.length().to_int_wrapping() - phoff
			) {
				break
			}

			p := phoff + off_in_tbl
			if 56 > data.length().to_int_wrapping() - p { break }

			if u32_le(data, p) == 4 {
				seg_off := u64_le(data, p + 8)
				seg_sz := u64_le(data, p + 32)

				if seg_off >= 0 and seg_sz > 0 and seg_sz <= NOTE_READ_CAP {
					found := scan_elf_notes(data, seg_off, seg_sz)
					if found != null { return found }
				}
			}
		}
	}

	shoff := u64_le(data, 40)
	shentsize := u16_le(data, 58)
	shnum := u16_le(data, 60)

	if (
		shoff > 0 and shentsize >= 64 and shentsize <= MAX_ELF_ENTSIZE and shnum > 0
		and shnum <= MAX_ELF_SHNUM
	) {
		for i in 0..shnum {
			off_in_tbl := i * shentsize
			if (
				shoff > data.length().to_int_wrapping()
				or off_in_tbl > data.length().to_int_wrapping() - shoff
			) {
				break
			}

			s := shoff + off_in_tbl
			if 64 > data.length().to_int_wrapping() - s { break }

			if u32_le(data, s + 4) == 7 {
				sec_off := u64_le(data, s + 24)
				sec_sz := u64_le(data, s + 32)

				if sec_off >= 0 and sec_sz > 0 and sec_sz <= NOTE_READ_CAP {
					found := scan_elf_notes(data, sec_off, sec_sz)
					if found != null { return found }
				}
			}
		}
	}

	return null
}

// Reads ELF64 PT_NOTE (or SHT_NOTE) NT_GNU_BUILD_ID via positional reads on `h`.
fn elf_build_id_from_handle(h &FileHandle, hdr &Bytes) Bytes? {
	if not is_elf64_le(hdr) { return null }

	phoff := u64_le(hdr, 32)
	phentsize := u16_le(hdr, 54)
	phnum := u16_le(hdr, 56)

	if (
		phoff > 0 and phentsize >= 56 and phentsize <= MAX_ELF_ENTSIZE and phnum > 0
		and phnum <= MAX_ELF_PHNUM
	) {
		ph_bytes := phentsize * phnum
		pht := read_chunk(h, phoff, ph_bytes)

		if pht != null and pht.length().to_int_wrapping() == ph_bytes {
			for i in 0..phnum {
				p := i * phentsize
				if u32_le(pht, p) != 4 { continue }

				seg_off := u64_le(pht, p + 8)
				seg_sz := u64_le(pht, p + 32)
				if seg_off < 0 or seg_sz <= 0 or seg_sz > NOTE_READ_CAP { continue }

				note := read_chunk(h, seg_off, seg_sz)

				if note != null {
					found := scan_elf_notes(note, 0, note.length().to_int_wrapping())
					if found != null { return found }
				}
			}
		}
	}

	shoff := u64_le(hdr, 40)
	shentsize := u16_le(hdr, 58)
	shnum := u16_le(hdr, 60)

	if (
		shoff > 0 and shentsize >= 64 and shentsize <= MAX_ELF_ENTSIZE and shnum > 0
		and shnum <= MAX_ELF_SHNUM
	) {
		sh_bytes := shentsize * shnum
		sht := read_chunk(h, shoff, sh_bytes)

		if sht != null and sht.length().to_int_wrapping() == sh_bytes {
			for i in 0..shnum {
				s := i * shentsize
				if u32_le(sht, s + 4) != 7 { continue }

				sec_off := u64_le(sht, s + 24)
				sec_sz := u64_le(sht, s + 32)
				if sec_off < 0 or sec_sz <= 0 or sec_sz > NOTE_READ_CAP { continue }

				note := read_chunk(h, sec_off, sec_sz)

				if note != null {
					found := scan_elf_notes(note, 0, note.length().to_int_wrapping())
					if found != null { return found }
				}
			}
		}
	}

	return null
}

// Reads Mach-O 64-bit LC_UUID (0x1b) starting at `base`.
fn parse_macho64_uuid(data &Bytes, base Int) Bytes? {
	if base < 0 or base > (data.length() - 32).to_int_wrapping() { return null }

	// MH_MAGIC_64 = 0xfeedfacf
	if u32_le(data, base) != 4277009103 { return null }

	ncmds := u32_le(data, base + 16)
	sizeofcmds := u32_le(data, base + 20)
	if ncmds <= 0 or sizeofcmds <= 0 { return null }

	cmds_start := base + 32
	avail := data.length().to_int_wrapping() - cmds_start
	scan_len := if sizeofcmds < avail { sizeofcmds } else { avail }
	limit := cmds_start + scan_len
	var pos = cmds_start

	for _i in 0..ncmds {
		if limit - pos < 8 { return null }

		cmd := u32_le(data, pos)
		cmdsize := u32_le(data, pos + 4)
		if cmdsize < 8 or cmdsize > limit - pos { return null }

		if cmd == 27 and cmdsize >= 24 {
			// LC_UUID = 0x1b (27)
			slice := data.slice(
				(pos + 8).to_uint64_wrapping(), (pos + 24).to_uint64_wrapping()
			)
			if slice.is_ok() { return slice.get() }
		}

		pos += cmdsize
	}

	return null
}

// Reads Mach-O single or fat universal UUID(s) from `data`.
// Fails the whole universal binary if any slice lacks LC_UUID.
fn parse_macho_build_id(data &Bytes) Bytes? {
	if data.length() < 32 { return null }

	single := parse_macho64_uuid(data, 0)
	if single != null { return single }

	// Fat universal header (big-endian magic 0xcafebabe = 3405691582).
	if u32_be(data, 0) != 3405691582 { return null }

	nfat := u32_be(data, 4)
	if (
		nfat <= 0 or nfat > MAX_FAT_SLICES
		or 8 + nfat * 20 > data.length().to_int_wrapping()
	) {
		return null
	}

	var combined = BytesBuilder()

	for i in 0..nfat {
		entry := 8 + i * 20
		slice_off := u32_be(data, entry + 8)
		u := parse_macho64_uuid(data, slice_off)
		if u == null { return null }

		combined.append_bytes(u)
	}

	return combined.build()
}

fn macho_uuid_from_handle(h &FileHandle, base Int) Bytes? {
	buf := read_chunk(h, base, HEADER_READ_CAP)
	if buf == null { return null }

	return parse_macho64_uuid(buf, 0)
}

fn macho_build_id_from_handle(h &FileHandle, hdr &Bytes) Bytes? {
	if hdr.length() < 32 { return null }
	if u32_le(hdr, 0) == 4277009103 {
		return macho_uuid_from_handle(h, 0)
	}
	if u32_be(hdr, 0) != 3405691582 { return null }

	nfat := u32_be(hdr, 4)
	if nfat <= 0 or nfat > MAX_FAT_SLICES { return null }

	fat_bytes := 8 + nfat * 20
	fat := if hdr.length().to_int_wrapping() >= fat_bytes {
		hdr.clone()
	} else {
		read_chunk(h, 0, fat_bytes) or "".to_bytes()
	}
	if fat.length().to_int_wrapping() < fat_bytes { return null }

	var combined = BytesBuilder()

	for i in 0..nfat {
		slice_off := u32_be(fat, 8 + i * 20 + 8)
		u := macho_uuid_from_handle(h, slice_off)
		if u == null { return null }

		combined.append_bytes(u)
	}

	return combined.build()
}

// Reads PE32+ CodeView RSDS GUID+age from the debug directory of `data`.
fn parse_pe_build_id(data &Bytes) Bytes? {
	if data.length() < 64 { return null }
	if data.get(0) != 77 or data.get(1) != 90 { return null }

	pe_off := u32_le(data, 60)
	if pe_off < 0 or pe_off > (data.length() - 24).to_int_wrapping() { return null }

	// "PE\0\0"
	if (
		data.get(pe_off.to_uint64_wrapping()) != 80
		or data.get((pe_off + 1).to_uint64_wrapping()) != 69
		or data.get((pe_off + 2).to_uint64_wrapping()) != 0
		or data.get((pe_off + 3).to_uint64_wrapping()) != 0
	) {
		return null
	}

	nsections := u16_le(data, pe_off + 6)
	opt_size := u16_le(data, pe_off + 20)
	opt_off := pe_off + 24
	if (
		nsections <= 0 or nsections > MAX_PE_SECTIONS or opt_size < 168
		or opt_size > data.length().to_int_wrapping() - opt_off
	) {
		return null
	}

	// PE32+ magic = 0x20b (523)
	if u16_le(data, opt_off) != 523 { return null }

	num_rva := u32_le(data, opt_off + 108)
	if num_rva <= 6 { return null }

	// DataDirectory[6] = Debug Directory (offset 112 + 6*8 = 160 in PE32+ optional
	// header)
	dbg_rva := u32_le(data, opt_off + 160)
	dbg_size := u32_le(data, opt_off + 164)
	if dbg_rva <= 0 or dbg_size < 28 { return null }

	sec_table := opt_off + opt_size

	for i in 0..nsections {
		if i * 40 > data.length().to_int_wrapping() - sec_table { break }

		s := sec_table + i * 40
		if 40 > data.length().to_int_wrapping() - s { break }

		vaddr := u32_le(data, s + 12)
		raw_size := u32_le(data, s + 16)
		raw_ptr := u32_le(data, s + 20)
		if vaddr < 0 or raw_size < 28 or raw_ptr < 0 { continue }
		if dbg_rva < vaddr or dbg_rva - vaddr > raw_size - 28 { continue }

		rel := dbg_rva - vaddr
		avail := raw_size - rel
		limit := if dbg_size < avail { dbg_size } else { avail }
		if (
			raw_ptr > data.length().to_int_wrapping()
			or rel > data.length().to_int_wrapping() - raw_ptr
		) {
			continue
		}

		dbg_off := raw_ptr + rel
		file_avail := data.length().to_int_wrapping() - dbg_off
		clamped := if limit < file_avail { limit } else { file_avail }
		var entries = clamped / 28
		if entries > MAX_PE_DEBUG_ENTRIES { entries = MAX_PE_DEBUG_ENTRIES }

		for j in 0..entries {
			e := dbg_off + j * 28

			// IMAGE_DEBUG_TYPE_CODEVIEW = 2
			if u32_le(data, e + 12) != 2 { continue }

			cv_size := u32_le(data, e + 16)
			cv_off := u32_le(data, e + 24)
			if (
				cv_size < 24 or cv_off <= 0
				or cv_off > (data.length() - 24).to_int_wrapping()
			) {
				continue
			}

			// "RSDS"
			if (
				data.get(cv_off.to_uint64_wrapping()) == 82
				and data.get((cv_off + 1).to_uint64_wrapping()) == 83
				and data.get((cv_off + 2).to_uint64_wrapping()) == 68
				and data.get((cv_off + 3).to_uint64_wrapping()) == 83
			) {
				slice := data.slice(
					(cv_off + 4).to_uint64_wrapping(),
					(cv_off + 24).to_uint64_wrapping()
				)
				if slice.is_ok() { return slice.get() }
			}
		}
	}

	return null
}

// Reads PE32+ CodeView RSDS GUID+age via positional reads on `h`.
fn pe_build_id_from_handle(h &FileHandle, hdr &Bytes) Bytes? {
	if hdr.length() < 64 or hdr.get(0) != 77 or hdr.get(1) != 90 { return null }

	pe_off := u32_le(hdr, 60)
	if pe_off < 0 { return null }

	pe := read_chunk(h, pe_off, 512)
	if pe == null or pe.length() < 192 { return null }
	if (pe.get(0) != 80 or pe.get(1) != 69 or pe.get(2) != 0 or pe.get(3) != 0) {
		return null
	}

	nsections := u16_le(pe, 6)
	opt_size := u16_le(pe, 20)
	if (
		nsections <= 0 or nsections > MAX_PE_SECTIONS or opt_size < 168
		or opt_size > HEADER_READ_CAP
	) {
		return null
	}
	if u16_le(pe, 24) != 523 { return null }

	num_rva := u32_le(pe, 24 + 108)
	if num_rva <= 6 { return null }

	dbg_rva := u32_le(pe, 24 + 160)
	dbg_size := u32_le(pe, 24 + 164)
	if dbg_rva <= 0 or dbg_size < 28 { return null }

	sec_bytes := nsections * 40
	secs := read_chunk(h, pe_off + 24 + opt_size, sec_bytes)
	if secs == null or secs.length().to_int_wrapping() != sec_bytes { return null }

	for i in 0..nsections {
		s := i * 40
		vaddr := u32_le(secs, s + 12)
		raw_size := u32_le(secs, s + 16)
		raw_ptr := u32_le(secs, s + 20)
		if vaddr < 0 or raw_size < 28 or raw_ptr < 0 { continue }
		if dbg_rva < vaddr or dbg_rva - vaddr > raw_size - 28 { continue }

		rel := dbg_rva - vaddr
		avail := raw_size - rel
		limit := if dbg_size < avail { dbg_size } else { avail }
		var entries = limit / 28
		if entries > MAX_PE_DEBUG_ENTRIES { entries = MAX_PE_DEBUG_ENTRIES }

		dir_buf := read_chunk(h, raw_ptr + rel, entries * 28)
		if dir_buf == null { continue }

		for j in 0..entries {
			e := j * 28
			if 28 > dir_buf.length().to_int_wrapping() - e { break }
			if u32_le(dir_buf, e + 12) != 2 { continue }

			cv_size := u32_le(dir_buf, e + 16)
			cv_off := u32_le(dir_buf, e + 24)
			if cv_size < 24 or cv_off <= 0 { continue }

			cv := read_chunk(h, cv_off, 24)
			if cv == null or cv.length() < 24 { continue }

			if (
				cv.get(0) == 82 and cv.get(1) == 83 and cv.get(2) == 68
				and cv.get(3) == 83
			) {
				slice := cv.slice(4, 24)
				if slice.is_ok() { return slice.get() }
			}
		}
	}

	return null
}

// Computes the 16-hex binary ID directly from raw executable/library bytes.
export fn binary_id_from_bytes(data &Bytes) String {
	elf := parse_elf_build_id(data)
	if elf != null { return sha256_hex_prefix(elf, CACHE_ID_LEN) }

	macho := parse_macho_build_id(data)
	if macho != null { return sha256_hex_prefix(macho, CACHE_ID_LEN) }

	pe := parse_pe_build_id(data)
	if pe != null { return sha256_hex_prefix(pe, CACHE_ID_LEN) }

	return sha256_hex_prefix(data, CACHE_ID_LEN)
}

// Computes a 16-hex content identity for the executable or shared library at `path`,
// reading only headers/notes/UUID/RSDS and falling back to hashing the whole file
// only when no embedded build ID exists.
export fn binary_id(path &String) String? {
	if path.is_empty() { return null }

	var embedded Bytes? = null

	if h := open(path, OpenMode.Read) {
		hdr := read_chunk(h, 0, 256)

		if hdr != null {
			embedded = elf_build_id_from_handle(h, hdr)
			if embedded == null { embedded = macho_build_id_from_handle(h, hdr) }
			if embedded == null { embedded = pe_build_id_from_handle(h, hdr) }
		}

		void h.close()
	} else {
		return null
	}

	found := embedded
	if found != null { return sha256_hex_prefix(found, CACHE_ID_LEN) }

	raw := read_file(path).wait()
	if raw.is_error() { return null }

	return sha256_hex_prefix(raw.get(), CACHE_ID_LEN)
}

// Computes a 16-hex content identity for the currently running compiler binary.
export fn compiler_id(fallback_tag &String) String {
	info := process_info()

	if info.is_ok() {
		id := binary_id(info.get().executable)
		if id != null { return id }
	}

	return sha256_hex_prefix(fallback_tag.to_bytes(), CACHE_ID_LEN)
}
