import (
	Bytes from "@std/bytes.ms",
	decode_bmp, encode_bmp from "@std/image/bmp.ms",
	byte, byte_up, pixel_count, unsupported from "@std/image/codec.ms",
	decode_jpeg from "@std/image/jpeg.ms",
	JpegSettings, jpeg_encode from "@std/image/jpeg_encode.ms",
	decode_png, encode_png from "@std/image/png.ms",
	decode_ppm, encode_ppm from "@std/image/ppm.ms",
)

/*
Raster images as one flat, interleaved byte buffer, decoded from and encoded to PNG, JPEG, BMP and PPM/PGM.

An `Image` owns `pixels`: row-major, `channels` bytes per pixel, no padding. The byte of
channel `c` at `(x, y)` is `pixels[(y * width + x) * channels + c]`.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import ImageFormat, decode_image from "@std/image/image.ms"
import read_file from "@std/os/fs.ms"

img := decode_image(read_file("photo.jpg").wait().get())?
small := img.resize(img.width / 4, img.height / 4)?
png := small.encode(ImageFormat.Png)?
print(png.length())
```

Decoding never faults on hostile input. Malformed data is an `Error` of kind `EBADMSG`, an unsupported
feature (arithmetic-coded JPEG, RLE BMP) is `ENOTSUP`, and a size past `max_pixels` or the hard
ceiling of 2^30 pixels is `EOVERFLOW`. Headers are validated against the input length before any
pixel buffer is allocated. PNG inflation stops at the size the header implies. `max_pixels` is
optional; pass it when decoding untrusted files, because a small valid file can still describe a
large image (a compressed PNG of zeros, for example).

16-bit PNG samples keep their high byte. JPEG decoding matches libjpeg within 2 levels per channel
(fancy chroma upsampling included); EXIF orientation and ICC profiles are not interpreted.
*/

// The channels stored for each pixel.
export enum ColorMode {
	Gray  // One luminance byte per pixel, 0 black to 255 white.
	GrayAlpha  // Two bytes per pixel: luminance, then alpha (0 transparent to 255 opaque).
	Rgb  // Three bytes per pixel: red, green, blue, each 0 to 255.
	Rgba  // Red, green, blue, then alpha (not premultiplied).
}

// Returns the number of byte channels per pixel in this color mode.
fn ColorMode.channels() UInt {
	return match self {
		Gray => 1
		GrayAlpha => 2
		Rgb => 3
		Rgba => 4
	}
}

// The file formats `decode_image` recognizes and `Image.encode` writes.
export enum ImageFormat {
	Jpeg  // JPEG: baseline and progressive decode (grayscale, YCbCr, CMYK/YCCK), baseline encode.
	Png  // PNG: every color type and bit depth, Adam7 interlacing; 16-bit samples keep their high byte.
	Ppm  // Netpbm binary P5 (gray) and P6 (RGB); decode scales any maxval up to 65535 to 8 bits, encode writes 8-bit.
	Bmp  // Windows bitmap: 1, 4, 8, 24 and 32-bit uncompressed decode; 24-bit (or 32-bit with alpha) encode.
}

// A width-by-height raster. Build one with `new_image`, `decode_image`, or the
// transforms below. Example:
// `img := new_image(2, 2, ColorMode.Rgb).get(); img.pixel(0, 0)` is opaque black.
export type Image {
	// Columns, at least 1.
	width UInt
	// Rows, at least 1.
	height UInt
	// The channel layout of `pixels`.
	mode ColorMode
	// `width * height * channels` bytes, row-major.
	pixels List[UInt8]
}

// Returns the pixel at `(x, y)` as RGBA, or null outside the image. Gray modes repeat
// the luminance in red, green and blue, and modes without alpha report 255.
fn Image.pixel(x, y UInt) Rgba? {
	if x >= self.width or y >= self.height { return null }

	n := self.mode.channels()
	at := (y * self.width + x) * n
	p := self.pixels

	return match self.mode {
		Gray => Rgba(p[at].to_int(), p[at].to_int(), p[at].to_int(), 255)
		GrayAlpha => Rgba(
			p[at].to_int(), p[at].to_int(), p[at].to_int(), p[at + 1].to_int()
		)
		Rgb => Rgba(p[at].to_int(), p[at + 1].to_int(), p[at + 2].to_int(), 255)
		Rgba => Rgba(
			p[at].to_int(), p[at + 1].to_int(), p[at + 2].to_int(), p[at + 3].to_int()
		)
	}
}

// Writes `color` at `(x, y)`, converting to the image's mode (gray modes store Rec. 601
// luma of the color). Returns false, and changes nothing, outside the image.
fn var Image.set_pixel(x, y UInt, color &Rgba) Bool {
	if x >= self.width or y >= self.height { return false }

	write_rgba(
		self.pixels, (y * self.width + x) * self.mode.channels(), self.mode, color
	)
	return true
}

// Returns a copy of the pixels inside `area`. An `area` that is empty or leaves
// the image returns ERANGE.
fn Image.crop(area &Rect) Image! {
	if area.width == 0 or area.height == 0 {
		return error(Error("image: crop area is empty", kind: "ERANGE"))
	}
	if (
		area.width > self.width or area.x > self.width - area.width
		or area.height > self.height or area.y > self.height - area.height
	) {
		return error(Error("image: crop area leaves the image", kind: "ERANGE"))
	}

	n := self.mode.channels()
	row_len := area.width * n
	var out List[UInt8] = [0].repeated(area.height * row_len)
	for row in 0..area.height {
		copy_row(
			self.pixels, ((area.y + row) * self.width + area.x) * n, out, row * row_len,
			row_len
		)
	}
	return ok(Image(area.width, area.height, self.mode, out))
}

// Returns the image mirrored left to right.
fn Image.flip_horizontal() Image {
	w := self.width.to_int_wrapping()
	return transform_image(self, false, w - 1, -1, w)
}

// Returns the image mirrored top to bottom.
fn Image.flip_vertical() Image {
	n := self.mode.channels()
	row := self.width * n
	var out List[UInt8] = [0].repeated(self.pixels.length())
	for y in 0..self.height {
		copy_row(self.pixels, (self.height - 1 - y) * row, out, y * row, row)
	}
	return Image(self.width, self.height, self.mode, out)
}

// Returns the image rotated a quarter turn clockwise; the result is `height` wide and
// `width` tall.
fn Image.rotate90() Image {
	w := self.width.to_int_wrapping()
	h := self.height.to_int_wrapping()
	return transform_image(self, true, (h - 1) * w, -w, 1)
}

// Returns the image rotated a half turn.
fn Image.rotate180() Image {
	w := self.width.to_int_wrapping()
	h := self.height.to_int_wrapping()
	return transform_image(self, false, h * w - 1, -1, -w)
}

// Returns the image rotated three quarter turns clockwise, which is one quarter turn
// counter-clockwise; the result is `height` wide and `width` tall.
fn Image.rotate270() Image {
	w := self.width.to_int_wrapping()
	return transform_image(self, true, w - 1, w, -1)
}

// Returns the image converted to `target`. Gray from color uses Rec. 601 luma, gray
// expands by repeating its value into red, green and blue, and missing alpha becomes
// opaque. Dropping alpha keeps the stored color and does not composite it.
fn Image.convert(target ColorMode) Image {
	if target == self.mode {
		return Image(self.width, self.height, self.mode, self.pixels.clone())
	}

	count := self.width * self.height
	m := target.channels()
	var out List[UInt8] = [0].repeated(count * m)

	for i in 0..count {
		c := self.pixel(i % self.width, i / self.width) or Rgba(0, 0, 0, 255)
		write_rgba(out, i * m, target, c)
	}

	return Image(self.width, self.height, target, out)
}

// Appends the pixel of the scaled image at (`x`, `y`) of `width` by `height` that is
// nearest in this image.
fn Image.resample_nearest(x, y, width, height UInt, var out &List[UInt8]) Void {
	n := self.mode.channels()
	sx := x * self.width / width
	sy := y * self.height / height
	at := (sy * self.width + sx) * n
	for c in 0..n {
		out.append(self.pixels[at + c])
	}
}

// The channel `c` of the pixel at column `x`, row `y` of this image.
fn Image.channel_at(x, y, c UInt) UInt {
	return self.pixels[(y * self.width + x) * self.mode.channels() + c].to_uint64()
}

// Appends the pixel of the scaled image at (`x`, `y`) of `width` by `height`, blended
// from the four nearest source pixels.
fn Image.resample_bilinear(x, y, width, height UInt, var out &List[UInt8]) Void {
	// Sample centers, in 1/256ths, clamped to the source.
	num_x := (2 * x + 1) * self.width
	num_y := (2 * y + 1) * self.height
	center_x := (num_x / width) * 128 + ((num_x % width) * 128) / width
	center_y := (num_y / height) * 128 + ((num_y % height) * 128) / height
	var fx UInt = 0
	var fy UInt = 0
	if center_x > 128 { fx = center_x - 128 }
	if center_y > 128 { fy = center_y - 128 }

	x0 := (fx / 256).min(self.width - 1)
	y0 := (fy / 256).min(self.height - 1)
	x1 := (x0 + 1).min(self.width - 1)
	y1 := (y0 + 1).min(self.height - 1)
	var wx UInt = 0
	var wy UInt = 0
	if x0 != x1 { wx = fx % 256 }
	if y0 != y1 { wy = fy % 256 }

	for c in 0..self.mode.channels() {
		top := self.channel_at(x0, y0, c) * (256 - wx) + self.channel_at(x1, y0, c) * wx
		bottom := (
			self.channel_at(x0, y1, c) * (256 - wx) + self.channel_at(x1, y1, c) * wx
		)
		out.append(byte_up((top * (256 - wy) + bottom * wy + 32768) / 65536))
	}
}

// Scales to `width` by `height` with `method` and returns a new image. A non-positive
// size returns EINVAL, as `new_image` does, and a pixel count past `max_pixels` or the
// 2^30 hard ceiling returns EOVERFLOW.
fn Image.resize(
	width, height UInt, method Resampling = Resampling.Bilinear, max_pixels UInt?
) Image! {
	if width == 0 or height == 0 {
		return error(Error("image: dimensions must be positive", kind: "EINVAL"))
	}

	count := pixel_count(width, height, max_pixels)?
	n := self.mode.channels()
	var out = List[UInt8](reserve: count * n)

	for y in 0..height {
		for x in 0..width {
			match method {
				Nearest => self.resample_nearest(x, y, width, height, out)
				Bilinear => self.resample_bilinear(x, y, width, height, out)
			}
		}
	}

	return ok(Image(width, height, self.mode, out))
}

// Encodes this image as `format`. JPEG uses the default `JpegOptions`; call
// `encode_jpeg` to set quality or chroma. JPEG and PPM cannot store alpha and return
// EINVAL for `GrayAlpha` and `Rgba` images; convert them first.
fn Image.encode(format ImageFormat) Bytes! {
	return match format {
		Jpeg => self.encode_jpeg(JpegOptions())
		Png => encode_png(self.width, self.height, self.mode.channels(), self.pixels)
		Ppm => encode_ppm(self.width, self.height, self.mode.channels(), self.pixels)
		Bmp => encode_bmp(self.width, self.height, self.mode.channels(), self.pixels)
	}
}

// Encodes baseline JPEG: gray stays gray, and Rgb uses YCbCr with the chosen chroma
// resolution. Alpha images, a `quality` outside 1 through 100, and a
// `restart_interval` outside 0 through 65535 return EINVAL; convert or composite alpha
// images first. A width or height above 65535 returns EOVERFLOW.
fn Image.encode_jpeg(options &JpegOptions = JpegOptions()) Bytes! {
	return jpeg_encode(
		self.width,
		self.height,
		self.mode.channels(),
		self.pixels,
		JpegSettings(
			quality: options.quality, quarter: options.chroma == Chroma.Quarter,
			restart_interval: options.restart_interval
		),
	)
}

fn transform_image(img &Image, swap Bool, start, dx, dy Int) Image {
	out_w := if swap { img.height } else { img.width }
	out_h := if swap { img.width } else { img.height }
	if out_w == 0 or out_h == 0 { return Image(out_w, out_h, img.mode, []) }

	n := img.mode.channels()
	var out = List[UInt8](reserve: img.pixels.length())

	for y in 0..out_h {
		var idx = start + y.to_int_wrapping() * dy

		for _x in 0..out_w {
			at := idx.to_uint64_wrapping() * n
			for c in 0..n { out.append(img.pixels[at + c]) }
			idx += dx
		}
	}

	return Image(out_w, out_h, img.mode, out)
}

fn write_rgba(var pixels &List[UInt8], at UInt, mode ColorMode, color &Rgba) Void {
	r := color.red.max(0).min(255)
	g := color.green.max(0).min(255)
	b := color.blue.max(0).min(255)
	luma := (r * 299 + g * 587 + b * 114) / 1000

	match mode {
		Gray => { pixels[at] = byte(luma) }
		GrayAlpha => {
			pixels[at] = byte(luma)
			pixels[at + 1] = byte(color.alpha)
		}
		Rgb => {
			pixels[at] = byte(color.red)
			pixels[at + 1] = byte(color.green)
			pixels[at + 2] = byte(color.blue)
		}
		Rgba => {
			pixels[at] = byte(color.red)
			pixels[at + 1] = byte(color.green)
			pixels[at + 2] = byte(color.blue)
			pixels[at + 3] = byte(color.alpha)
		}
	}
}

// One RGBA sample, each channel 0 to 255.
export type Rgba {
	// Red level, 0 to 255; writes clamp.
	red Int
	// Green level, 0 to 255; writes clamp.
	green Int
	// Blue level, 0 to 255; writes clamp.
	blue Int
	// Opacity, 0 transparent to 255 opaque (the default).
	alpha Int = 255
}

// Chroma resolution of an encoded JPEG.
export enum Chroma {
	Full  // 4:4:4, no subsampling.
	Quarter  // 4:2:0, chroma at half width and height (smaller files).
}

// Settings for `Image.encode_jpeg`.
export type JpegOptions {
	// 1 (smallest file) to 100 (best quality); outside that range `Image.encode_jpeg`
	// returns EINVAL.
	quality UInt = 85
	// Chroma resolution for color images; gray images ignore it.
	chroma Chroma = Chroma.Quarter
	// MCUs (minimum coded units, the blocks the encoder processes together) between
	// restart markers, 0 through 65535, or 0 for none. Markers let readers recover from
	// damage.
	restart_interval UInt = 0
}

// A rectangle in pixels: top-left corner and size.
export type Rect {
	// Column of the left edge, counted from 0.
	x UInt
	// Row of the top edge, counted from 0.
	y UInt
	// Columns covered; at least 1.
	width UInt
	// Rows covered; at least 1.
	height UInt
}

// How `resize` samples the source.
export enum Resampling {
	Nearest  // Fastest; keeps hard edges.
	Bilinear  // Weighted average of the four nearest pixels.
}

// Creates an opaque black image: alpha modes are fully opaque. A non-positive size
// returns EINVAL, and a pixel count past `max_pixels` or the 2^30 hard ceiling returns
// EOVERFLOW.
export fn new_image(width, height UInt, mode ColorMode, max_pixels UInt?) Image! {
	if width == 0 or height == 0 {
		return error(Error("image: dimensions must be positive", kind: "EINVAL"))
	}

	count := pixel_count(width, height, max_pixels)?
	n := mode.channels()
	var pixels List[UInt8] = [0].repeated(count * n)
	if mode == ColorMode.GrayAlpha or mode == ColorMode.Rgba {
		for i in 0..count {
			pixels[i * n + n - 1] = byte(255)
		}
	}
	return ok(Image(width, height, mode, pixels))
}

// ---- format detection ----

// Names the format of `data` from its leading bytes, or null when it is not JPEG, PNG,
// BMP or binary PPM/PGM (P5 or P6).
export fn detect_image_format(data &Bytes) ImageFormat? {
	if data.length() < 2 { return null }
	return format_of_magic(data.get(0), data.get(1))
}

// The format whose first two bytes are `a` and `b`, or null.
fn format_of_magic(a, b UInt8) ImageFormat? {
	if a == 0xFF and b == 0xD8 { return ImageFormat.Jpeg }
	if a == 0x89 and b == b'P' { return ImageFormat.Png }
	if a == b'B' and b == b'M' { return ImageFormat.Bmp }
	if a == b'P' and (b == b'5' or b == b'6') { return ImageFormat.Ppm }

	return null
}

// Decodes any supported format, detected from the leading bytes with
// `detect_image_format`; an unrecognized format returns ENOTSUP. `max_pixels` rejects
// larger images with EOVERFLOW before allocating the decoded pixel buffer.
export fn decode_image(data &Bytes, max_pixels UInt?) Image! {
	format := detect_image_format(data)
	if format != null {
		return match format {
			Jpeg => decode_jpeg(data, max_pixels)
			Png => decode_png(data, max_pixels)
			Ppm => decode_ppm(data, max_pixels)
			Bmp => decode_bmp(data, max_pixels)
		}
	}

	return error(unsupported("unrecognized image format"))
}

// Copies `count` bytes of `from` starting at `start` over `into` starting at `at`.
fn copy_row(from &List[UInt8], start UInt, var into &List[UInt8], at, count UInt) Void {
	var done UInt = 0

	while done + 32 <= count {
		lanes Simd[UInt8, 32] := from.load(start + done)
		into.store(at + done, lanes)
		done += 32
	}

	while done < count {
		into.set(at + done, from[start + done])
		done += 1
	}
}
