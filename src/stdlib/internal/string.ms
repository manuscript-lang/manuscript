export extern fn msrt_string_from_scalars(values List[Int]) String!

export extern fn msrt_string_fields(hold text String) List[&String]

// Ensures `text` owns a buffer with room for at least `bytes` total UTF-8 bytes.
export extern fn msrt_string_reserve(var text String, bytes Int) Void

// Normalizes `text` using a form code (0 NFC, 1 NFD, 2 NFKC, 3 NFKD).
export extern fn msrt_string_normalize_kind(
	text String,
	kind Int,
	max_bytes Int?,
) String!

// Byte offset of the first scalar of `text` that occurs in `set`, or null.
export extern fn msrt_string_index_any(text, set String) Int?

// Text without the scalars of `set` at the start and, as selected, the end.
export extern fn msrt_string_trim_chars(
	text,
	set String,
	from_start,
	from_end Bool,
) String
