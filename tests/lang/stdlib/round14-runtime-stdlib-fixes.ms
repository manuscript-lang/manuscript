// conform: tags=stdlib,tier-stdlib
// conform: phase=test

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	base64_decoded from "@std/data/encoding_stream.ms",
	ArchiveFormat, tar_entries, unpack from "@std/io/archive.ms",
	from_list from "@std/io/streams.ms",
	verify_certificates_with_roots from "@std/net/tls.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",
	timestamp from "@std/time.ms",

	certificate from "./support/certificates.ms",
)

// --- 1. Base64Decoding non-ASCII input returns EBADMSG instead of UTF-8 slice panic ---
test "base64_decoded rejects non-ASCII input cleanly without panicking" {
	for bad in [["aébc"], ["é", "é"], ["🎉a"], ["a", "ébc"]] {
		var dec = base64_decoded(from_list(bad))
		var saw_err = false
		var err_kind = ""

		while true {
			step := dec.next()

			if step.is_error() {
				saw_err = true
				err_kind = step.err().kind or ""
				break
			}

			if step.get() == null { break }
		}

		expect_true(saw_err)?
		expect_equal(err_kind, "EBADMSG")?
	}
}

// --- 2. Streaming tar_entries enforces MAX_SPECIAL on extension headers and MAX_MEMBER_BYTES on PAX override ---
fn make_tar_block(name, size_octal &String, kind_byte UInt8) Bytes {
	var raw = List[UInt8]()
	for k in 0..512 { raw.append(0) }

	nb := name.view_bytes()
	for i in 0..nb.length() { raw[i] = nb[i] }

	sb := size_octal.view_bytes()
	for i in 0..sb.length() { raw[124 + i] = sb[i] }
	raw[156] = kind_byte

	ustar := "ustar".view_bytes()
	for i in 0..ustar.length() { raw[257 + i] = ustar[i] }
	raw[263] = 48
	raw[264] = 48
	for i in 148..156 { raw[i.to_uint64() or 0] = 32 }

	var sum UInt = 0
	for i in 0..512 { sum += raw[i.to_uint64() or 0].to_int().to_uint64() or 0 }

	var v = sum

	for j in 0..6 {
		idx := (153 - j).to_uint64() or 0
		raw[idx] = (48 + (v % 8)).to_uint8() or 48
		v /= 8
	}

	raw[154] = 0
	raw[155] = 32
	return Bytes(raw)
}

test "tar_entries rejects oversized extension header and oversized PAX size override" {
	// GNU LongName ('L' = 76) with 2 MiB size (octal 00010000000 = 2097152 > 1 MiB
	// MAX_SPECIAL)
	big_ext := make_tar_block("././@LongLink", "00010000000", 76)
	var s1 = tar_entries(from_list([big_ext]))
	e1 := expect_error(s1.next())?
	expect_equal(e1.kind, "EBADMSG")?

	// PAX header ('x' = 120) with `size=2147483648` (2 GiB >= MAX_MEMBER_BYTES)
	// followed by regular file
	pax_body := "20 size=2147483648\n"
	pax_hdr := make_tar_block("PaxHeader/a", "00000000023", 120)
	var pad_b = BytesBuilder()
	pad_b.append_bytes(pax_hdr)
	pad_b.append_bytes(pax_body.view_bytes())
	for k in pax_body.length()..512 { pad_b.append(0) }
	pad_b.append_bytes(make_tar_block("a.txt", "00000000000", 48))

	var s2 = tar_entries(from_list([pad_b.build()]))
	e2 := expect_error(s2.next())?
	expect_equal(e2.kind, "EBADMSG")?
}

// --- 3. Zip64 missing uncompressed size is rejected ---
fn push_u16le(var b &BytesBuilder, v UInt) Void {
	b.append((v & 255).to_uint8() or 0)
	b.append(((v >> 8) & 255).to_uint8() or 0)
}

fn push_u32le(var b &BytesBuilder, v UInt) Void {
	b.append((v & 255).to_uint8() or 0)
	b.append(((v >> 8) & 255).to_uint8() or 0)
	b.append(((v >> 16) & 255).to_uint8() or 0)
	b.append(((v >> 24) & 255).to_uint8() or 0)
}

test "zip unpack rejects entry with 0xFFFFFFFF uncompressed size and no zip64 extra field" {
	var b = BytesBuilder()

	// Local file header (30 + 1 = 31 bytes)
	push_u32le(b, 0x04034b50)
	push_u16le(b, 20)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u32le(b, 0)
	push_u32le(b, 0)
	push_u32le(b, 0xffffffff)
	push_u16le(b, 1)
	push_u16le(b, 0)
	b.append(97)

	// Central directory header (46 + 1 = 47 bytes) at offset 31
	push_u32le(b, 0x02014b50)
	push_u16le(b, 20)
	push_u16le(b, 20)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u32le(b, 0)
	push_u32le(b, 0)
	push_u32le(b, 0xffffffff)
	push_u16le(b, 1)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u32le(b, 0)
	push_u32le(b, 0)
	b.append(97)

	// EOCD (22 bytes)
	push_u32le(b, 0x06054b50)
	push_u16le(b, 0)
	push_u16le(b, 0)
	push_u16le(b, 1)
	push_u16le(b, 1)
	push_u32le(b, 47)
	push_u32le(b, 31)
	push_u16le(b, 0)

	err := expect_error(unpack(b.build(), ArchiveFormat.Zip))?
	expect_equal(err.kind, "EBADMSG")?
}

// --- 4. TLS verification accepts duplicate root certificates in PEM bundle ---
test "verify_certificates_with_roots accepts duplicate root certificates" {
	now := expect_ok(timestamp(seconds: 1893456000, nanoseconds: 0))?
	dup_roots := certificate() + "\n" + certificate()
	void expect_ok(
		verify_certificates_with_roots(
			certificate(), dup_roots, "stdlib.test", now
		)
	)?
}
