// conform: tags=testing,tier-stdlib
// conform: phase=test

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ArchiveEntry, ArchiveFormat, pack, unpack from "@std/io/archive.ms",
	expect_equal, expect_error from "@std/test/test.ms",
)

test "ZIP unpack handles archive comments containing PK\\x05\\x06 and rejects trailing garbage" {
	entries := [ArchiveEntry("note.txt", "hello zip".to_bytes(), directory: false)]
	packed := pack(entries, ArchiveFormat.Zip)?

	// Build a comment containing a decoy EOCD signature (PK\x05\x06) with 0-length
	// comment followed by extra bytes so a naive single-hit or > len scan breaks.
	var comment_buf = BytesBuilder()
	comment_buf.append_bytes("prefix ".to_bytes())
	comment_buf.append_bytes(Bytes([b'P', b'K', 5, 6]))
	for i in 0..18 {
		comment_buf.append(0)
	}
	comment_buf.append_bytes(" trailing".to_bytes())

	comment := comment_buf.build()

	// Replace the real EOCD's 2-byte comment length (last 2 bytes of packed) and append
	// comment.
	var with_comment = BytesBuilder()
	with_comment.append_bytes(packed.view(0, packed.length() - 2))

	clen := comment.length()
	with_comment.append((clen & 255).to_uint8() or 0)
	with_comment.append(((clen >> 8) & 255).to_uint8() or 0)
	with_comment.append_bytes(comment)

	archive := with_comment.build()
	got := unpack(archive, ArchiveFormat.Zip)?
	expect_equal(got, entries)?

	// Trailing garbage beyond the declared EOCD comment length must be rejected.
	var trailing = BytesBuilder()
	trailing.append_bytes(packed)
	trailing.append_bytes("extra".to_bytes())

	err := expect_error(unpack(trailing.build(), ArchiveFormat.Zip))?
	expect_equal(err.kind.clone() or "", "EBADMSG")?
}
