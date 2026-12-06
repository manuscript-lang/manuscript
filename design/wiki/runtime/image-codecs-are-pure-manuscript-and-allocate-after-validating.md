[Wiki](../index.md) › [Runtime](index.md)

# Image codecs are pure Manuscript and allocate only after validating the header

Decision: `@std/image/image.mn` (types, transforms, format dispatch) and the codec modules `ppm.mn`, `bmp.mn`, `png.mn`, `jpeg.mn`, `jpeg_encode.mn` implement PNG, JPEG, BMP and PPM in Manuscript on top of `Bytes`, `BytesBuilder`, `archive.mn` zlib and `checksum.mn` crc32; no Rust and no crate. Limits stay optional (`max_pixels Int? = none`).

Verified: a decoder compares the header's implied size with the real input before it allocates (PPM/BMP raster length, PNG inflate budget equal to the header-implied size, JPEG blocks per scan at most 8 bits of remaining data), rejects oversized dimensions at the header (PNG at IHDR), and returns `EBADMSG`, `ENOTSUP` or `EOVERFLOW`. Mutation fuzzing (`image-fuzz.mn`, 15k inputs, PNG CRCs repaired so mutations get past the gate) found no faults; hostile-header cases are fixed tests. JPEG output stays within 2 levels of libjpeg, which needs libjpeg's triangle ("fancy") chroma upsampling, not replication (error 29 without it).

Apply when: adding a decoder or format to the image module, or any binary parser fed untrusted bytes.
Evidence: [image.mn](../../../src/stdlib/image/image.mn), [image tests](../../../tests/lang/stdlib/image.mn), [fuzz](../../../tests/lang/stdlib/image-fuzz.mn), vector generators beside them (Pillow and an independent PNG writer).
Verify: `mn test tests/lang/stdlib/image.mn` and `image-fuzz.mn`.

Layout: modules cannot import each other cyclically and have no re-exports, so codecs import only `codec.mn` (the `Raster` they return, error and size helpers) and never `image.mn`; `image.mn` converts `Raster` to `Image` and passes `width, height, channels, pixels` to encoders so a borrowed `Image` is not copied.

Pitfalls found while writing it: exported names `decode` and `encode` made the checker suggest this module's import in unrelated golden diagnostics, so exports carry the format domain (`decode_image`); a stored `Bytes` field moves the whole input, so pass the input to methods instead of keeping it in a reader struct; `put16` helpers are little-endian for BMP and JPEG needs `put16_be`.
