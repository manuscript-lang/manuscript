// ASN.1 DER reading for private-key parsing: lengths and the scalar of an ECPrivateKey.

import Bytes, BytesBuilder from "@std/bytes.ms"

V_ASN1_INTEGER := 2
V_ASN1_OCTET_STRING := 4
V_ASN1_SEQUENCE := 48

// The length of the DER SEQUENCE at the start of `der` (header included), or 0 when it
// is not well formed.
export fn first_element(der &Bytes) UInt {
	n := der.length()
	if n < 2 or der.get(0).to_int() != V_ASN1_SEQUENCE { return 0 }

	b1 := der.get(1).to_uint64()
	var len UInt = 0
	var hdr UInt = 2

	if b1 < 0x80 {
		len = b1
	} else {
		k := b1 % 128
		if k < 1 or k > 4 or n < 2 + k { return 0 }

		for i in 0..k {
			len = len * 256 + der.get(2 + i).to_uint64()
		}
		hdr = 2 + k
	}

	if len <= n - hdr { return hdr + len }

	return 0
}

// One DER element: its tag, where its content starts and how long it is, and where the
// next element starts.
export type DerTlv {
	ok Bool
	tag Int
	content_start, content_len, next UInt
}

fn read_der_tlv(bytes &Bytes, start, limit UInt) DerTlv {
	bad := DerTlv(ok: false, tag: 0, content_start: 0, content_len: 0, next: 0)
	if start + 2 > limit { return bad }

	tag := bytes.get(start).to_int()
	if (tag % 32) == 31 { return bad }

	b1 := bytes.get(start + 1).to_uint64()
	var len UInt = 0
	var hdr UInt = 2

	if b1 < 0x80 {
		len = b1
	} else {
		k := b1 % 128
		if k < 1 or k > 4 or start + 2 + k > limit { return bad }

		for i in 0..k {
			len = len * 256 + bytes.get(start + 2 + i).to_uint64()
		}
		hdr = 2 + k
	}

	cstart := start + hdr
	if cstart > limit or len > limit - cstart { return bad }

	return DerTlv(
		ok: true, tag: tag, content_start: cstart, content_len: len, next: cstart + len
	)
}

fn ver_is_one(ibytes &Bytes, ver &DerTlv) Bool {
	return (
		ver.ok and ver.tag == V_ASN1_INTEGER and ver.content_len == 1
		and ibytes.get(ver.content_start).to_int() == 1
	)
}

fn scalar_in_range(scalar &DerTlv) Bool {
	return (
		scalar.ok and scalar.tag == V_ASN1_OCTET_STRING and scalar.content_len != 0
		and scalar.content_len <= 66
	)
}

// The private scalar element of an ECPrivateKey DER of `inner_len` bytes, or a TLV that
// is not ok.
export fn ec_scalar_tlv(ibytes &Bytes, inner_len UInt) DerTlv {
	bad := DerTlv(ok: false, tag: 0, content_start: 0, content_len: 0, next: 0)
	if first_element(ibytes) != inner_len { return bad }

	seq := read_der_tlv(ibytes, 0, inner_len)
	if not seq.ok or seq.tag != V_ASN1_SEQUENCE { return bad }

	seq_end := seq.content_start + seq.content_len
	ver := read_der_tlv(ibytes, seq.content_start, seq_end)
	if not ver_is_one(ibytes, ver) { return bad }

	scalar := read_der_tlv(ibytes, ver.next, seq_end)
	if not scalar_in_range(scalar) { return bad }

	return scalar
}

export fn append_pkcs8_25519_prefix(var out &BytesBuilder, last_oid Int) Void {
	out.append(0x30)
	out.append(0x2e)
	out.append(0x02)
	out.append(0x01)
	out.append(0x00)
	out.append(0x30)
	out.append(0x05)
	out.append(0x06)
	out.append(0x03)
	out.append(0x2b)
	out.append(0x65)
	out.append(last_oid.to_uint8() or 0)
	out.append(0x04)
	out.append(0x22)
	out.append(0x04)
	out.append(0x20)
}

export fn append_spki_25519_prefix(var out &BytesBuilder, last_oid Int) Void {
	out.append(0x30)
	out.append(0x2a)
	out.append(0x30)
	out.append(0x05)
	out.append(0x06)
	out.append(0x03)
	out.append(0x2b)
	out.append(0x65)
	out.append(last_oid.to_uint8() or 0)
	out.append(0x03)
	out.append(0x21)
	out.append(0x00)
}

PKCS8_25519_PREFIX UInt := 16
SPKI_25519_PREFIX UInt := 12

export fn bytes_match_25519_pkcs8(der &Bytes, last_oid Int) Bool {
	if der.length() < PKCS8_25519_PREFIX { return false }

	var want = BytesBuilder()
	append_pkcs8_25519_prefix(want, last_oid)

	prefix := want.build()
	for i in 0..PKCS8_25519_PREFIX {
		if der.get(i) != prefix.get(i) { return false }
	}
	return true
}

export fn bytes_match_25519_spki(der &Bytes, last_oid Int) Bool {
	if der.length() < SPKI_25519_PREFIX { return false }

	var want = BytesBuilder()
	append_spki_25519_prefix(want, last_oid)

	prefix := want.build()
	for i in 0..SPKI_25519_PREFIX {
		if der.get(i) != prefix.get(i) { return false }
	}
	return true
}
