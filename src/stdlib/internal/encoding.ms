import Bytes, BytesBuilder from "@std/bytes.ms"

export extern fn msrt_bytes_builder_with_capacity(capacity UInt) BytesBuilder

export extern fn msstd_encoding_base64_encode(data Bytes, url_safe, padded Bool) String

export extern fn msstd_encoding_base64_decode(
	text String,
	url_safe Bool,
	max_bytes Int?,
) Bytes!

export extern fn msstd_encoding_base64_decode_unpadded(
	text String,
	url_safe Bool,
	max_bytes Int?,
) Bytes!
