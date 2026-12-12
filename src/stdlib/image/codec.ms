/*
Shared pieces of the image codecs: error constructors, size checks, and the color mode of a channel count. Use `@std/image/image.ms`; this module is its implementation detail.
*/

import ColorMode from "@std/image/image.ms"

// The largest pixel count any decoder or constructor accepts; keeps index arithmetic
// far from overflow.
HARD_MAX_PIXELS UInt := 1073741824

// Builds an `EBADMSG` error for malformed image data.
export fn bad(message &String) Error {
	return Error(f"image: {message}", kind: "EBADMSG")
}

// Builds an `ENOTSUP` error for a valid but unsupported image feature.
export fn unsupported(message &String) Error {
	return Error(f"image: {message}", kind: "ENOTSUP")
}

// Builds an `EOVERFLOW` error for dimensions past a limit.
export fn too_big(message &String) Error {
	return Error(f"image: {message}", kind: "EOVERFLOW")
}

// Clamps `value` to 0 through 255 as a byte.
export fn byte(value Int) UInt8 {
	if value <= 0 { return 0.to_uint8() or 0 }
	if value >= 255 { return 255.to_uint8() or 0 }

	return value.to_uint8() or 0
}

// Checks dimensions against `max_pixels` and the 2^30 hard ceiling; returns the pixel
// count or `EBADMSG` or `EOVERFLOW`.
export fn pixel_count(width, height UInt, max_pixels UInt?) UInt! {
	if width == 0 or height == 0 { return error(bad("dimensions must be positive")) }
	if width > HARD_MAX_PIXELS / height {
		return error(too_big(f"{width}x{height} is too large"))
	}

	count := width * height
	limit := max_pixels
	if limit != null {
		if count > limit {
			return error(too_big(f"{width}x{height} exceeds {limit} pixels"))
		}
	}
	return ok(count)
}

// Clamps an unsigned value to a byte, 255 at most.
export fn byte_up(value UInt) UInt8 {
	if value >= 255 { return 255.to_uint8() or 0 }
	return value.to_uint8() or 0
}

// The color mode that stores `channels` bytes per pixel: 1 gray, 2 gray with alpha, 3
// RGB, anything else RGBA.
export fn color_mode(channels UInt) ColorMode {
	if channels == 1 { return ColorMode.Gray }
	if channels == 2 { return ColorMode.GrayAlpha }
	if channels == 3 { return ColorMode.Rgb }

	return ColorMode.Rgba
}
