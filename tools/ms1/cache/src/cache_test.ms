// ms: allow_effect std.clock.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	create_directory,
	exists,
	remove,
	set_times,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	timestamp from "@std/time.ms",

	binary_id, binary_id_from_bytes, sha256_hex_prefix from "./binary_id.ms",
	CacheMode,
	cache_link_lookup,
	cache_link_path,
	cache_link_store,
	cache_link_verify_bytes,
	cache_lookup,
	cache_mod_lookup,
	cache_mod_path,
	cache_mod_store,
	cache_mod_verify_bytes,
	cache_object_path,
	cache_prune,
	cache_store,
	cache_verify_bytes,
	open_cache from "./cache.ms",
)

fn push_u16_le(var b &BytesBuilder, v Int) Void {
	b.append_uint16_le(v.to_uint16() or 0)
}

fn push_u32_le(var b &BytesBuilder, v Int) Void {
	b.append_uint32_le(v.to_uint32() or 0)
}

fn push_u32_be(var b &BytesBuilder, v Int) Void {
	b.append_uint32_be(v.to_uint32() or 0)
}

fn push_u64_le(var b &BytesBuilder, v Int) Void {
	b.append_int64_le(v)
}

fn build_macho64_slice(with_uuid Bool, uuid_seed Int) Bytes {
	var macho = BytesBuilder()
	push_u32_le(macho, 4277009103)
	for _i in 0..3 { push_u32_le(macho, 0) }

	if with_uuid {
		push_u32_le(macho, 1)
		push_u32_le(macho, 24)
		push_u32_le(macho, 0)
		push_u32_le(macho, 0)
		push_u32_le(macho, 27)
		push_u32_le(macho, 24)
		for i in 0..16 { macho.append((uuid_seed + i).to_uint8() or 0) }
	} else {
		push_u32_le(macho, 1)
		push_u32_le(macho, 8)
		push_u32_le(macho, 0)
		push_u32_le(macho, 0)
		push_u32_le(macho, 1)
		push_u32_le(macho, 8)
	}

	return macho.build()
}

fn build_pe32_plus_with_rsds(multi_entry Bool, guid_age &Bytes) Bytes {
	// Layout:
	//   0x000..0x040: DOS header (e_lfanew = 0x40)
	//   0x040..0x058: PE signature + COFF header (1 section, opt_size = 240)
	//   0x058..0x148: PE32+ optional header (magic=0x20b, num_rva=16, DataDir[6]=Debug)
	//   0x148..0x170: 1 section header (.rdata: va=0x1000, raw_size=0x200, raw_ptr=0x200)
	//   0x200..0x238: debug directory (1 or 2 x 28-byte entries)
	//   0x240..0x258: "RSDS" + 20-byte GUID+age
	var pe = BytesBuilder()
	pe.append(77)
	pe.append(90)
	for _i in 0..58 { pe.append(0) }
	push_u32_le(pe, 64)

	// "PE\0\0" + COFF header (20 bytes)
	pe.append(80)
	pe.append(69)
	pe.append(0)
	pe.append(0)
	push_u16_le(pe, 34404)
	push_u16_le(pe, 1)
	push_u32_le(pe, 0)
	push_u32_le(pe, 0)
	push_u32_le(pe, 0)
	push_u16_le(pe, 240)
	push_u16_le(pe, 0)

	// Optional header (240 bytes)
	push_u16_le(pe, 523)
	for _i in 0..106 { pe.append(0) }
	push_u32_le(pe, 16)
	for _i in 0..48 { pe.append(0) }
	push_u32_le(pe, 4096)
	push_u32_le(pe, if multi_entry { 56 } else { 28 })
	for _i in 0..72 { pe.append(0) }

	// Section header (40 bytes): .rdata at va=4096, raw_size=512, raw_ptr=512
	for _i in 0..8 { pe.append(0) }
	push_u32_le(pe, 512)
	push_u32_le(pe, 4096)
	push_u32_le(pe, 512)
	push_u32_le(pe, 512)
	for _i in 0..16 { pe.append(0) }

	// Pad up to raw_ptr = 512
	while pe.length() < 512 { pe.append(0) }

	if multi_entry {
		// Entry 0: non-CodeView debug entry (type = 16)
		push_u32_le(pe, 0)
		push_u32_le(pe, 0)
		push_u32_le(pe, 0)
		push_u32_le(pe, 16)
		push_u32_le(pe, 8)
		push_u32_le(pe, 0)
		push_u32_le(pe, 0)
	}

	// CodeView entry (type = 2, size = 24, raw offset = 576 = 0x240)
	push_u32_le(pe, 0)
	push_u32_le(pe, 0)
	push_u32_le(pe, 0)
	push_u32_le(pe, 2)
	push_u32_le(pe, 24)
	push_u32_le(pe, 4160)
	push_u32_le(pe, 576)
	while pe.length() < 576 { pe.append(0) }

	// "RSDS" + GUID (16) + age (4)
	pe.append(82)
	pe.append(83)
	pe.append(68)
	pe.append(83)
	pe.append_bytes(guid_age)
	while pe.length() < 1024 { pe.append(0) }
	return pe.build()
}

test "cache store lookup verify mismatch and empty entry rejection" {
	tmp := temporary_directory("ms-cache-test-")?
	var cache = open_cache(tmp, "0123456789abcdef", CacheMode.On, 1024 * 1024)
	key := sha256_hex_prefix("unit-a".to_bytes(), 32)
	expect_true(cache_lookup(cache, key) == null)?

	// Empty writes are rejected.
	expect_true(cache_store(cache, key, "".to_bytes()) == null)?

	payload := "object-bytes-v1".to_bytes()
	stored := cache_store(cache, key, payload)
	expect_true(stored != null)?

	hit := cache_lookup(cache, key)
	expect_true(hit == stored)?

	// A truncated 0-byte file on disk is treated as a miss.
	zero_key := sha256_hex_prefix("unit-empty".to_bytes(), 32)
	zero_path := cache_object_path(cache, zero_key)
	void create_directory(
		lexical_path(cache.obj_dir.clone()).join([zero_key.view(0, 2).clone()]).text,
		recursive: true
	)
	write_file(zero_path, "", replace: true).wait()?
	expect_true(cache_lookup(cache, zero_key) == null)?

	verify_cache := open_cache(tmp, "0123456789abcdef", CacheMode.Verify, 1024 * 1024)
	expect_true(cache_verify_bytes(verify_cache, key, payload).is_ok())?
	expect_true(
		cache_verify_bytes(
			verify_cache, key, "mutated-bytes".to_bytes()
		).is_error()
	)?
	void remove(tmp, recursive: true)
}

test "cache prune keeps pinned keys and evicts oldest" {
	tmp := temporary_directory("ms-cache-prune-")?
	var cache = open_cache(tmp, "0123456789abcdef", CacheMode.On, 150)
	k1 := sha256_hex_prefix("k1".to_bytes(), 32)
	k2 := sha256_hex_prefix("k2".to_bytes(), 32)
	k3 := sha256_hex_prefix("k3".to_bytes(), 32)

	// 80 bytes each -> 240 total > 150 cap (80% target = 120)
	chunk := "01234567890123456789012345678901234567890123456789012345678901234567890123456789".to_bytes()
	p1 := cache_store(cache, k1, chunk) or ""
	p2 := cache_store(cache, k2, chunk) or ""
	p3 := cache_store(cache, k3, chunk) or ""
	expect_true(not p1.is_empty() and not p2.is_empty() and not p3.is_empty())?

	// Set explicit mtimes: k1 oldest (pinned), k2 middle, k3 newest.
	t1 := timestamp(1000, 0)?
	t2 := timestamp(2000, 0)?
	t3 := timestamp(3000, 0)?
	void set_times(p1, t1, t1)
	void set_times(p2, t2, t2)
	void set_times(p3, t3, t3)
	cache_prune(cache, [k1.clone()])
	expect_true(exists(p1).get_or(false))?
	expect_true(not exists(p2).get_or(false))?
	expect_true(not exists(p3).get_or(false))?
	void remove(tmp, recursive: true)
}

test "cache prune keeps latest two generations" {
	tmp := temporary_directory("ms-cache-gen-")?
	g1 := lexical_path(tmp.clone()).join(["1111111111111111"]).text
	g2 := lexical_path(tmp.clone()).join(["2222222222222222"]).text
	void create_directory(g1, recursive: true)
	void create_directory(g2, recursive: true)

	t1 := timestamp(1000, 0)?
	t2 := timestamp(2000, 0)?
	void set_times(g1, t1, t1)
	void set_times(g2, t2, t2)

	c := open_cache(tmp, "3333333333333333", CacheMode.On, 1024 * 1024)
	cache_prune(c, [])
	expect_true(not exists(g1).get_or(false))?
	expect_true(exists(g2).get_or(false))?
	expect_true(
		exists(
			lexical_path(tmp.clone()).join(["3333333333333333"]).text
		).get_or(false)
	)?
	void remove(tmp, recursive: true)
}

test "elf64 macho64 fat macho and pe32+ build id extraction" {
	tmp := temporary_directory("ms-binid-")?

	// Synthetic ELF64 with one PT_NOTE carrying NT_GNU_BUILD_ID = [0xaa, 0xbb, 0xcc,
	// 0xdd].
	var elf = BytesBuilder()
	elf.append(127)
	elf.append(69)
	elf.append(76)
	elf.append(70)
	elf.append(2)
	elf.append(1)
	for _i in 0..26 { elf.append(0) }
	push_u64_le(elf, 64)
	push_u64_le(elf, 0)
	push_u32_le(elf, 0)
	push_u16_le(elf, 64)
	push_u16_le(elf, 56)
	push_u16_le(elf, 1)
	push_u16_le(elf, 0)
	push_u16_le(elf, 0)
	push_u16_le(elf, 0)

	// Program header at offset 64 (56 bytes): PT_NOTE at offset 120, size 20.
	push_u32_le(elf, 4)
	push_u32_le(elf, 0)
	push_u64_le(elf, 120)
	push_u64_le(elf, 0)
	push_u64_le(elf, 0)
	push_u64_le(elf, 20)
	push_u64_le(elf, 20)
	push_u64_le(elf, 4)

	// Note at offset 120: namesz=4, descsz=4, type=3, "GNU\0", [0xaa,0xbb,0xcc,0xdd]
	push_u32_le(elf, 4)
	push_u32_le(elf, 4)
	push_u32_le(elf, 3)
	elf.append(71)
	elf.append(78)
	elf.append(85)
	elf.append(0)

	var note_bytes = BytesBuilder()
	note_bytes.append(170)
	note_bytes.append(187)
	note_bytes.append(204)
	note_bytes.append(221)

	nb := note_bytes.build()
	elf.append_bytes(nb)

	elf_bytes := elf.build()
	elf_expected := sha256_hex_prefix(nb, 16)
	expect_equal(binary_id_from_bytes(elf_bytes), elf_expected)?

	elf_path := lexical_path(tmp.clone()).join(["test.elf"]).text
	write_file(elf_path, elf_bytes, replace: true).wait()?
	expect_equal(binary_id(elf_path) or "", elf_expected)?

	// Synthetic single Mach-O 64 with LC_UUID.
	macho := build_macho64_slice(true, 1)
	var uuid1 = BytesBuilder()
	for i in 0..16 { uuid1.append((1 + i).to_uint8() or 0) }

	ub1 := uuid1.build()
	expect_equal(binary_id_from_bytes(macho), sha256_hex_prefix(ub1, 16))?

	// Fat universal Mach-O with two slices: both have UUIDs -> hash concatenation.
	slice2 := build_macho64_slice(true, 33)
	var uuid2 = BytesBuilder()
	for i in 0..16 { uuid2.append((33 + i).to_uint8() or 0) }

	ub2 := uuid2.build()
	var fat = BytesBuilder()
	push_u32_be(fat, 3405691582)
	push_u32_be(fat, 2)

	// Fat arch 0: offset 64, size macho.length()
	push_u32_be(fat, 0)
	push_u32_be(fat, 0)
	push_u32_be(fat, 64)
	push_u32_be(fat, macho.length().to_int_wrapping())
	push_u32_be(fat, 0)

	// Fat arch 1: offset 256, size slice2.length()
	push_u32_be(fat, 0)
	push_u32_be(fat, 0)
	push_u32_be(fat, 256)
	push_u32_be(fat, slice2.length().to_int_wrapping())
	push_u32_be(fat, 0)
	while fat.length() < 64 { fat.append(0) }
	fat.append_bytes(macho)
	while fat.length() < 256 { fat.append(0) }
	fat.append_bytes(slice2)

	var combined_uuids = BytesBuilder()
	combined_uuids.append_bytes(ub1)
	combined_uuids.append_bytes(ub2)

	fat_bytes := fat.build()
	fat_expected := sha256_hex_prefix(combined_uuids.build(), 16)
	expect_equal(binary_id_from_bytes(fat_bytes), fat_expected)?

	fat_path := lexical_path(tmp.clone()).join(["test.fat"]).text
	write_file(fat_path, fat_bytes, replace: true).wait()?
	expect_equal(binary_id(fat_path) or "", fat_expected)?

	// Fat universal Mach-O where slice 2 lacks LC_UUID -> must fall back to whole-file
	// SHA-256 rather than hashing only slice 1's UUID.
	no_uuid_slice := build_macho64_slice(false, 0)
	var bad_fat = BytesBuilder()
	push_u32_be(bad_fat, 3405691582)
	push_u32_be(bad_fat, 2)
	push_u32_be(bad_fat, 0)
	push_u32_be(bad_fat, 0)
	push_u32_be(bad_fat, 64)
	push_u32_be(bad_fat, macho.length().to_int_wrapping())
	push_u32_be(bad_fat, 0)
	push_u32_be(bad_fat, 0)
	push_u32_be(bad_fat, 0)
	push_u32_be(bad_fat, 256)
	push_u32_be(bad_fat, no_uuid_slice.length().to_int_wrapping())
	push_u32_be(bad_fat, 0)
	while bad_fat.length() < 64 { bad_fat.append(0) }
	bad_fat.append_bytes(macho)
	while bad_fat.length() < 256 {
		bad_fat.append(0)
	}
	bad_fat.append_bytes(no_uuid_slice)

	bad_fat_bytes := bad_fat.build()
	expect_equal(
		binary_id_from_bytes(bad_fat_bytes), sha256_hex_prefix(bad_fat_bytes, 16)
	)?

	// PE32+ single-entry and multi-entry debug directory with RSDS GUID+age.
	var guid_age = BytesBuilder()
	for i in 0..20 { guid_age.append((100 + i).to_uint8() or 0) }

	ga := guid_age.build()
	pe_expected := sha256_hex_prefix(ga, 16)
	pe_single := build_pe32_plus_with_rsds(false, ga)
	expect_equal(binary_id_from_bytes(pe_single), pe_expected)?

	pe_multi := build_pe32_plus_with_rsds(true, ga)
	expect_equal(binary_id_from_bytes(pe_multi), pe_expected)?

	pe_path := lexical_path(tmp.clone()).join(["test.exe"]).text
	write_file(pe_path, pe_multi, replace: true).wait()?
	expect_equal(binary_id(pe_path) or "", pe_expected)?
	void remove(tmp, recursive: true)
}

test "cache mod bucket store lookup verify and combined obj/mod LRU prune" {
	tmp := temporary_directory("ms-cache-mod-")?
	var cache = open_cache(tmp, "0123456789abcdef", CacheMode.On, 150)

	// Opening the cache creates gen_dir lazily (no empty obj/ directory yet).
	expect_true(not exists(cache.obj_dir).get_or(true))?

	mk := sha256_hex_prefix("mod-a".to_bytes(), 32)
	expect_true(cache_mod_lookup(cache, mk) == null)?
	expect_true(not cache_mod_store(cache, mk, "".to_bytes()))?

	chunk := "01234567890123456789012345678901234567890123456789012345678901234567890123456789".to_bytes()
	expect_true(cache_mod_store(cache, mk, chunk))?
	expect_true(not exists(cache.obj_dir).get_or(true))?

	hit := cache_mod_lookup(cache, mk)
	expect_true(hit != null and hit == chunk)?

	vcache := open_cache(tmp, "0123456789abcdef", CacheMode.Verify, 150)
	expect_true(cache_mod_verify_bytes(vcache, mk, chunk).is_ok())?
	expect_true(cache_mod_verify_bytes(vcache, mk, "different".to_bytes()).is_error())?

	// Combined LRU prune across mod/ and obj/: 3 x 80 = 240 > 150 (target 120). mk
	// (mod, oldest, unpinned), ok1 (obj, middle, pinned), mk2 (mod, newest, unpinned).
	ok1 := sha256_hex_prefix("obj-1".to_bytes(), 32)
	mk2 := sha256_hex_prefix("mod-b".to_bytes(), 32)
	p_obj := cache_store(cache, ok1, chunk) or ""
	expect_true(not p_obj.is_empty())?
	expect_true(cache_mod_store(cache, mk2, chunk))?

	p_mk := cache_mod_path(cache, mk)
	p_mk2 := cache_mod_path(cache, mk2)
	t1 := timestamp(1000, 0)?
	t2 := timestamp(2000, 0)?
	t3 := timestamp(3000, 0)?
	void set_times(p_mk, t1, t1)
	void set_times(p_obj, t2, t2)
	void set_times(p_mk2, t3, t3)
	cache_prune(cache, [ok1.clone()])
	expect_true(not exists(p_mk).get_or(true))?
	expect_true(exists(p_obj).get_or(false))?
	expect_true(not exists(p_mk2).get_or(true))?
	void remove(tmp, recursive: true)
}

test "cache link bucket store lookup verify and combined LRU prune" {
	tmp := temporary_directory("ms-cache-link-")?
	var cache = open_cache(tmp, "0123456789abcdef", CacheMode.On, 150)
	expect_true(not exists(cache.link_dir).get_or(true))?

	lk := sha256_hex_prefix("link-a".to_bytes(), 32)
	expect_true(cache_link_lookup(cache, lk) == null)?
	expect_true(not cache_link_store(cache, lk, "".to_bytes()))?

	chunk := "01234567890123456789012345678901234567890123456789012345678901234567890123456789".to_bytes()
	expect_true(cache_link_store(cache, lk, chunk))?

	hit := cache_link_lookup(cache, lk)
	expect_true(hit != null and hit == chunk)?

	// CacheMode.Verify and CacheMode.Off must never return a hit from lookup.
	vcache := open_cache(tmp, "0123456789abcdef", CacheMode.Verify, 150)
	expect_true(cache_link_lookup(vcache, lk) == null)?
	expect_true(cache_link_verify_bytes(vcache, lk, chunk).is_ok())?
	expect_true(cache_link_verify_bytes(vcache, lk, "different".to_bytes()).is_error())?

	ocache := open_cache(tmp, "0123456789abcdef", CacheMode.Off, 150)
	expect_true(cache_link_lookup(ocache, lk) == null)?

	// Combined LRU prune sweeps unpinned .mslink alongside .o and preserves pinned
	// .mslink.
	ok1 := sha256_hex_prefix("obj-link-1".to_bytes(), 32)
	lk2 := sha256_hex_prefix("link-b".to_bytes(), 32)
	p_obj := cache_store(cache, ok1, chunk) or ""
	expect_true(not p_obj.is_empty())?
	expect_true(cache_link_store(cache, lk2, chunk))?

	p_lk := cache_link_path(cache, lk)
	p_lk2 := cache_link_path(cache, lk2)
	t1 := timestamp(1000, 0)?
	t2 := timestamp(2000, 0)?
	t3 := timestamp(3000, 0)?
	void set_times(p_lk, t1, t1)
	void set_times(p_obj, t2, t2)
	void set_times(p_lk2, t3, t3)
	cache_prune(cache, [lk2.clone()])
	expect_true(not exists(p_lk).get_or(true))?
	expect_true(not exists(p_obj).get_or(true))?
	expect_true(exists(p_lk2).get_or(false))?
	void remove(tmp, recursive: true)
}
