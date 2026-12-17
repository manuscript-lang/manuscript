// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	hex_decode from "@std/data/encoding.ms",
	Chroma,
	ColorMode,
	ImageFormat,
	JpegOptions,
	Rect,
	Rgba,
	decode_image,
	new_image from "@std/image/image.ms",
	decode_ppm from "@std/image/ppm.ms",
	expect_equal, expect_error, fail from "@std/test/test.ms",

	jpeg_vectors from "./support/image-jpeg-vectors.ms",
	vectors from "./support/image-png-vectors.ms",
)

test "ppm round trip" {
	var img = new_image(3, 2, ColorMode.Rgb).get()
	img.set_pixel(1, 1, Rgba(10, 20, 30))

	data := img.encode(ImageFormat.Ppm).get()
	back := decode_image(data).get()
	expect_equal(back.width, 3)?
	expect_equal(back.pixels.length(), 18)?
	expect_equal((back.pixel(1, 1) or panic("called get() on null")).green, 20)?
}

test "bmp round trip" {
	var img = new_image(5, 3, ColorMode.Rgba).get()
	img.set_pixel(4, 2, Rgba(1, 2, 3, 200))

	back := decode_image(img.encode(ImageFormat.Bmp).get()).get()
	expect_equal((back.pixel(4, 2) or panic("called get() on null")).alpha, 200)?
	expect_equal((back.pixel(0, 0) or panic("called get() on null")).alpha, 255)?
}

fn expect_pixel(hex &String, red, green, blue Int) Void! {
	px := (
		decode_image(hex_decode(hex, null).get()).get().pixel(0, 0)
		or panic("called get() on null")
	)
	return expect_equal([px.red, px.green, px.blue], [red, green, blue])
}

test "ppm two-byte samples use both bytes and scale by maxval" {
	// P6 1x1 with maxval 256 and 1023 white, and maxval 65535 interior levels.
	expect_pixel("50360a3120310a3235360a010001000100", 255, 255, 255)?
	expect_pixel("50360a3120310a313032330a03ff03ff03ff", 255, 255, 255)?
	expect_pixel("50360a3120310a36353533350a7fff00008000", 127, 0, 128)?

	// P5 with maxval 65535: gray fills all channels.
	expect_pixel("50350a3120310a36353533350a ffff".replace(" ", ""), 255, 255, 255)?
	expect_pixel("50350a3120310a3235350a80", 128, 128, 128)?
}

test "bmp alpha survives with explicit masks" {
	var img = new_image(3, 2, ColorMode.Rgba).get()
	img.set_pixel(0, 0, Rgba(10, 20, 30, 0))
	img.set_pixel(1, 0, Rgba(10, 20, 30, 1))
	img.set_pixel(2, 0, Rgba(10, 20, 30, 128))

	data := img.encode(ImageFormat.Bmp).get()

	// BITMAPV4HEADER, BI_BITFIELDS, pixels at 122.
	expect_equal(data.get(14).to_int(), 108)?
	expect_equal(data.get(30).to_int(), 3)?
	expect_equal(data.get(10).to_int(), 122)?

	back := decode_image(data).get()
	expect_equal((back.pixel(0, 0) or panic("called get() on null")).alpha, 0)?
	expect_equal((back.pixel(1, 0) or panic("called get() on null")).alpha, 1)?
	expect_equal((back.pixel(2, 0) or panic("called get() on null")).alpha, 128)?
	expect_equal((back.pixel(0, 1) or panic("called get() on null")).alpha, 255)?
	expect_equal((back.pixel(2, 0) or panic("called get() on null")).green, 20)?
}

test "bmp bit fields decode independent layouts and reject malformed masks" {
	// Reversed channel order with alpha in a 108-byte header.
	reversed := (
		decode_image(
			hex_decode(
				"424d7e000000000000007a0000006c0000000100000001000000010020000300000004000000130b0000130b00000000000000000000ff00000000ff00000000ff00000000ff000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000a141e28",
				null,
			).get()
		)
		.get()
		.pixel(0, 0)
		or panic("called get() on null")
	)
	expect_equal(
		[reversed.red, reversed.green, reversed.blue, reversed.alpha], [10, 20, 30, 40]
	)?

	// Three masks after a 40-byte header leave the image without alpha.
	plain := (
		decode_image(
			hex_decode(
				"424d460000000000000042000000280000000100000001000000010020000300000004000000130b0000130b000000000000000000000000ff0000ff0000ff0000001e140a00",
				null,
			).get()
		)
		.get()
		.pixel(0, 0)
		or panic("called get() on null")
	)
	expect_equal([plain.red, plain.green, plain.blue, plain.alpha], [10, 20, 30, 255])?

	rejected := [
		// Red, green and blue share bits.
		"424d7e000000000000007a0000006c0000000100000001000000010020000300000004000000130b0000130b00000000000000000000ff000000ff000000ff000000000000ff0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001020304",
		// Alpha shares bits with green.
		"424d7e000000000000007a0000006c0000000100000001000000010020000300000004000000130b0000130b000000000000000000000000ff0000ff0000ff00000000ff00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001020304",
		// No green mask.
		"424d7e000000000000007a0000006c0000000100000001000000010020000300000004000000130b0000130b000000000000000000000000ff0000000000ff000000000000ff0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001020304",
		// Non-contiguous green mask.
		"424d7e000000000000007a0000006c0000000100000001000000010020000300000004000000130b0000130b000000000000000000000000ff0000550000ff000000000000ff0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001020304",
		// A 40-byte header cut inside its masks.
		"424d460000000000000042000000280000000100000001000000010020000300000004000000130b0000130b000000000000000000000000ff0000ff",
	]
	for hex in rejected {
		expect_equal(decode_image(hex_decode(hex, null).get()).is_ok(), false)?
	}
}

test "bmp fully transparent image stays transparent" {
	var img = new_image(1, 1, ColorMode.Rgba).get()
	img.set_pixel(0, 0, Rgba(1, 2, 3, 0))

	back := decode_image(img.encode(ImageFormat.Bmp).get()).get()
	expect_equal((back.pixel(0, 0) or panic("called get() on null")).alpha, 0)?
}

test "bmp 24-bit rgb is unchanged" {
	var img = new_image(3, 2, ColorMode.Rgb).get()
	img.set_pixel(2, 1, Rgba(9, 8, 7))

	data := img.encode(ImageFormat.Bmp).get()
	expect_equal(data.get(14).to_int(), 40)?
	expect_equal(
		(decode_image(data).get().pixel(2, 1) or panic("called get() on null")).blue, 7
	)?
}

test "bmp legacy 32-bit with zero fourth bytes is opaque" {
	// 1x1, BI_RGB, 32-bit, pixel B=30 G=20 R=10 A=0.
	data := hex_decode(
		"424d3a0000000000000036000000280000000100000001000000010020000000000004000000130b0000130b000000000000000000001e140a00",
		null,
	).get()
	px := decode_image(data).get().pixel(0, 0) or panic("called get() on null")
	expect_equal([px.red, px.green, px.blue, px.alpha], [10, 20, 30, 255])?
}

test "truncated rejected" {
	data := new_image(4, 4, ColorMode.Rgb).get().encode(ImageFormat.Ppm).get()
	cut := data.slice(0, data.length() - 1).get()
	expect_equal(decode_image(cut).is_ok(), false)?

	// A direct decode checks the magic bytes itself; resize rejects a bad size as an
	// argument error.
	expect_equal(decode_ppm("P7 1 1 255 xxx".to_bytes(), null).err().kind, "EBADMSG")?

	image := new_image(2, 2, ColorMode.Rgb).get()
	expect_equal(image.resize(0, 2).err().kind, "EINVAL")?
}

test "png decodes every independent vector" {
	for v in vectors() {
		img := decode_image(hex_decode(v.png, null).get()).get()
		expect_equal(img.width, v.width)?
		expect_equal(img.height, v.height)?

		for y in 0..v.height {
			for x in 0..v.width {
				at := (y * v.width + x) * 4
				c := img.pixel(x, y) or panic("called get() on null")
				expect_equal(
					[c.red, c.green, c.blue, c.alpha], v.rgba.slice(at, at + 4).get()
				)?
			}
		}
	}
}

test "png encode decodes back" {
	var img = new_image(7, 5, ColorMode.Rgba).get()
	for y in 0..5 {
		for x in 0..7 {
			img.set_pixel(
				x.to_uint64() or 0, y.to_uint64() or 0,
				Rgba(x * 30, y * 50, (x * y) % 256, 255 - x)
			)
		}
	}

	back := decode_image(img.encode(ImageFormat.Png).get()).get()
	expect_equal(back.pixels, img.pixels)?
}

test "jpeg decodes libjpeg vectors within tolerance" {
	for v in jpeg_vectors() {
		img := decode_image(hex_decode(v.jpeg, null).get()).get()
		expect_equal(img.width, v.width)?
		expect_equal(img.height, v.height)?
		expect_equal(img.mode.channels(), v.channels)?

		var worst = 0

		for i in 0..v.pixels.length() {
			d := img.pixels[i].to_int() - v.pixels[i]
			a := if d < 0 { 0 - d } else { d }
			if a > worst { worst = a }
		}

		if worst > v.tolerance {
			fail(f"{v.name}: max error {worst} > {v.tolerance}")?
		}
	}
}

test "jpeg encode round trips close to the source" {
	var img = new_image(37, 29, ColorMode.Rgb).get()
	for y in 0..29 {
		for x in 0..37 {
			img.set_pixel(
				x.to_uint64() or 0, y.to_uint64() or 0,
				Rgba(x * 6, y * 8, 128 + (x - y) * 2)
			)
		}
	}

	for chroma in [Chroma.Full, Chroma.Quarter] {
		intervals List[UInt] := [0, 3]

		for interval in intervals {
			data := img.encode_jpeg(
				JpegOptions(
					quality: 95, chroma: chroma, restart_interval: interval
				)
			).get()
			back := decode_image(data).get()
			expect_equal(back.width, 37)?

			var worst = 0

			for i in 0..img.pixels.length() {
				d := img.pixels[i].to_int() - back.pixels[i].to_int()
				a := if d < 0 { 0 - d } else { d }
				if a > worst { worst = a }
			}

			if worst > 16 { fail(f"worst error {worst} for interval {interval}")? }
		}
	}
}

test "jpeg gray round trip and alpha rejection" {
	var img = new_image(9, 9, ColorMode.Gray).get()
	for i in 0..9 {
		img.set_pixel(i.to_uint64() or 0, i.to_uint64() or 0, Rgba(250, 250, 250))
	}

	back := decode_image(img.encode_jpeg(JpegOptions(quality: 100)).get()).get()
	expect_equal(back.mode.channels(), 1)?
	expect_equal(new_image(2, 2, ColorMode.Rgba).get().encode_jpeg().is_ok(), false)?
}

test "crop rejects areas wider or taller than image and gray set_pixel clamps channels" {
	img := new_image(4, 4, ColorMode.Rgb).get()
	wide_err := expect_error(img.crop(Rect(0, 0, 10, 2)))?
	expect_equal(wide_err.kind, "ERANGE")?
	tall_err := expect_error(img.crop(Rect(0, 0, 2, 10)))?
	expect_equal(tall_err.kind, "ERANGE")?

	var gray = new_image(2, 1, ColorMode.Gray).get()
	gray.set_pixel(0, 0, Rgba(-100, 300, 0))
	gray.set_pixel(1, 0, Rgba(1000000000000000000, -1000000000000000000, 300))
	expect_equal(gray.pixel(0, 0), Rgba(149, 149, 149, 255))?
	expect_equal(gray.pixel(1, 0), Rgba(105, 105, 105, 255))?
}
// expect-exit: 0
// expect-tests: passed=15 failed=0
