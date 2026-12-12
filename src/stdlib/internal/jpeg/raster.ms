import (
	byte, color_mode from "@std/image/codec.ms",
	Image from "@std/image/image.ms",
	jpeg_dct_matrix from "@std/image/jpeg_tables.ms",

	BLOCK_COEFS, JpegComponent, NO_CODE from "@std/internal/jpeg/entropy.ms",
)

DCT_SIZE UInt := 8
DCT_HALF UInt := 4

// Inverse-transforms the rows of the block at coefficient offset `base`:
// tmp[y][x] = sum_u M[x][u] * F[y][u], kept at scale 64. The matrix is symmetric (row
// 7 - x is row x with odd columns negated), so outputs x and 7 - x are an even part
// plus or minus an odd part: half the multiplications. `c` is scratch for one row.
fn jpeg_idct_rows(comp &JpegComponent, base UInt, var tmp, c &List[Int]) Void {
	for y in 0..DCT_SIZE {
		for u in 0..DCT_SIZE {
			c[u] = comp.coef[base + y * 8 + u] * comp.quant[y * 8 + u]
		}

		for x in 0..DCT_HALF {
			var even = 0
			var odd = 0

			for k in 0..DCT_HALF {
				even += jpeg_dct_matrix[x * 8 + 2 * k] * c[2 * k]
				odd += jpeg_dct_matrix[x * 8 + 2 * k + 1] * c[2 * k + 1]
			}

			tmp[y * 8 + x] = (even + odd + 32) >> 6
			tmp[y * 8 + 7 - x] = (even - odd + 32) >> 6
		}
	}
}

// Inverse-transforms the columns of `tmp` into the 8x8 samples at (`ox`, `oy`) of
// `plane`, `stride` samples wide.
fn jpeg_idct_columns(tmp &List[Int], var plane &List[UInt8], stride, ox, oy UInt) Void {
	for x in 0..DCT_SIZE {
		for y in 0..DCT_HALF {
			var even = 0
			var odd = 0

			for k in 0..DCT_HALF {
				even += jpeg_dct_matrix[y * 8 + 2 * k] * tmp[2 * k * 8 + x]
				odd += jpeg_dct_matrix[y * 8 + 2 * k + 1] * tmp[(2 * k + 1) * 8 + x]
			}

			plane[(oy + y) * stride + ox + x] = byte(
				((even + odd + 131072) >> 18) + 128
			)
			plane[(oy + 7 - y) * stride + ox + x] = byte(
				((even - odd + 131072) >> 18) + 128
			)
		}
	}
}

// Dequantizes and inverse-transforms every block of `comp` into a padded sample plane.
fn jpeg_plane(comp &JpegComponent) List[UInt8] {
	stride := comp.blocks_wide * DCT_SIZE
	var plane List[UInt8] = [0].repeated(stride * comp.blocks_high * DCT_SIZE)
	var tmp = [0].repeated(BLOCK_COEFS)
	var c = [0].repeated(DCT_SIZE)

	for by in 0..comp.blocks_high {
		for bx in 0..comp.blocks_wide {
			base := (by * comp.blocks_wide + bx) * BLOCK_COEFS
			jpeg_idct_rows(comp, base, tmp, c)
			jpeg_idct_columns(tmp, plane, stride, bx * DCT_SIZE, by * DCT_SIZE)
		}
	}

	return plane
}

// The neighbour of sample `p` the triangle filter blends with: the previous one or the
// next one, held inside the plane.
fn neighbour(p UInt, previous Bool, last UInt) UInt {
	if previous { return if p == 0 { 0 } else { p - 1 } }
	return (p + 1).min(last)
}

// One component's samples and how they stretch over the full-resolution grid.
type JpegSamples {
	plane List[UInt8]
	stride UInt
	// The component's width and height in samples.
	span List[UInt]
	// Grid pixels per sample, horizontally and vertically.
	hr, vr UInt
	// Whether the ratios divide the sampling factors evenly.
	exact Bool
}

// Whether `sample` copies the nearest sample instead of filtering. libjpeg replicates,
// without the triangle filter, a horizontally halved plane that is two samples wide or
// less.
fn JpegSamples.replicates() Bool {
	if not self.exact or self.hr > 2 or self.vr > 2 { return true }
	if self.hr == 1 and self.vr == 1 { return true }

	return self.hr == 2 and self.span[0] <= 2
}

// Component sample (x, y) of the full-resolution grid, filtered along x. `px` and `py`
// are the covering sample.
fn JpegSamples.across(x, px, py UInt) Int {
	here := self.plane[py * self.stride + px].to_int()
	nx := neighbour(px, x % 2 == 0, self.span[0] - 1)
	near := self.plane[py * self.stride + nx].to_int()
	return (3 * here + near + (if x % 2 == 0 { 1 } else { 2 })) / 4
}

// Component sample (x, y) of the full-resolution grid, filtered along y.
fn JpegSamples.down(y, px, py UInt) Int {
	ny := neighbour(py, y % 2 == 0, self.span[1] - 1)
	here := self.plane[py * self.stride + px].to_int()
	near := self.plane[ny * self.stride + px].to_int()
	return (3 * here + near + (if y % 2 == 0 { 1 } else { 2 })) / 4
}

// Component sample (x, y) of the full-resolution grid, filtered along both axes.
fn JpegSamples.both(x, y, px, py UInt) Int {
	ny := neighbour(py, y % 2 == 0, self.span[1] - 1)
	nx := neighbour(px, x % 2 == 0, self.span[0] - 1)
	stride := self.stride
	here := (
		3 * self.plane[py * stride + px].to_int()
		+ self.plane[ny * stride + px].to_int()
	)
	near := (
		3 * self.plane[py * stride + nx].to_int()
		+ self.plane[ny * stride + nx].to_int()
	)
	return (3 * here + near + (if x % 2 == 0 { 8 } else { 7 })) / 16
}

// Reads component sample (x, y) of the full-resolution grid. A 2:1 ratio uses libjpeg's
// triangle filter ("fancy" upsampling) so output matches libjpeg; other ratios
// replicate the nearest sample.
fn JpegSamples.sample(y, x UInt) Int {
	if self.replicates() {
		return (
			self
			.plane[(y / self.vr.max(1)) * self.stride + x / self.hr.max(1)]
			.to_int()
		)
	}

	px := (x / self.hr).min(self.span[0] - 1)
	py := (y / self.vr).min(self.span[1] - 1)
	if self.vr == 1 { return self.across(x, px, py) }
	if self.hr == 1 { return self.down(y, px, py) }

	return self.both(x, y, px, py)
}

// Fills `row` with component samples of row `y`, `width` pixels wide.
fn JpegSamples.fill_row(y, width UInt, var row &List[Int]) Void {
	if self.hr == 1 and self.vr == 1 {
		base := y * self.stride
		for x in 0..width {
			row[x] = self.plane[base + x].to_int()
		}
		return
	}

	if self.exact and self.hr == 2 and self.vr == 2 and self.span[0] > 2 {
		self.fill_row_fancy(y, width, row)
		return
	}

	for x in 0..width {
		row[x] = self.sample(y, x)
	}
}

// `fill_row` for 2:1 chroma in both directions, with the per-row work hoisted.
fn JpegSamples.fill_row_fancy(y, width UInt, var row &List[Int]) Void {
	last_x := self.span[0] - 1
	last_y := self.span[1] - 1
	py := (y / 2).min(last_y)
	ny := neighbour(py, y % 2 == 0, last_y)
	base := py * self.stride
	near_base := ny * self.stride

	for x in 0..width {
		px := (x / 2).min(last_x)
		odd_x := (x % 2).to_int() or 0
		nx := neighbour(px, x % 2 == 0, last_x)
		here := 3 * self.plane[base + px].to_int() + self.plane[near_base + px].to_int()
		near := 3 * self.plane[base + nx].to_int() + self.plane[near_base + nx].to_int()
		row[x] = (3 * here + near + 8 - odd_x) / 16
	}
}

fn ycc_red(y, cr Int) Int {
	return y + ((91881 * (cr - 128) + 32768) >> 16)
}

fn ycc_green(y, cb, cr Int) Int {
	return y - ((22554 * (cb - 128) + 46802 * (cr - 128) + 32768) >> 16)
}

fn ycc_blue(y, cb Int) Int {
	return y + ((116130 * (cb - 128) + 32768) >> 16)
}

// How the components become output channels.
type JpegColor {
	count UInt
	// Whether three components are YCbCr.
	ycc Bool
	// The Adobe transform byte, or `NO_CODE` without an Adobe marker.
	adobe UInt
}

// Stores the pixel with component samples `s` at `at`: one channel for gray, three for
// the rest.
fn JpegColor.store(var pixels &List[UInt8], at UInt, s &List[Int]) Void {
	if self.count == 1 {
		pixels[at] = byte(s[0])
	} else if self.count == 3 and self.ycc {
		pixels[at] = byte(ycc_red(s[0], s[2]))
		pixels[at + 1] = byte(ycc_green(s[0], s[1], s[2]))
		pixels[at + 2] = byte(ycc_blue(s[0], s[1]))
	} else if self.count == 3 {
		pixels[at] = byte(s[0])
		pixels[at + 1] = byte(s[1])
		pixels[at + 2] = byte(s[2])
	} else {
		self.store_cmyk(pixels, at, s)
	}
}

// Four components: Adobe CMYK/YCCK store inverted ink, so a stored value acts as its
// own transmittance.
fn JpegColor.store_cmyk(var pixels &List[UInt8], at UInt, s &List[Int]) Void {
	var t0 = s[0]
	var t1 = s[1]
	var t2 = s[2]
	var tk = s[3]

	if self.adobe == 2 {
		t0 = 255 - ycc_red(s[0], s[2])
		t1 = 255 - ycc_green(s[0], s[1], s[2])
		t2 = 255 - ycc_blue(s[0], s[1])
	}

	if self.adobe == NO_CODE {
		t0 = 255 - t0
		t1 = 255 - t1
		t2 = 255 - t2
		tk = 255 - tk
	}

	pixels[at] = byte(t0 * tk / 255)
	pixels[at + 1] = byte(t1 * tk / 255)
	pixels[at + 2] = byte(t2 * tk / 255)
}

// Whether three components are YCbCr: unless Adobe says RGB, or the ids spell "RGB"
// without a JFIF marker.
fn jpeg_is_ycc(comps &List[JpegComponent], adobe UInt, jfif Bool) Bool {
	if comps.length() != 3 or adobe == 0 { return false }
	return not (
		comps[0].id == 82 and comps[1].id == 71 and comps[2].id == 66 and not jfif
	)
}

// The samples of each component with their stretch over the `hmax` by `vmax` grid.
fn jpeg_samples(
	comps &List[JpegComponent], width, height, hmax, vmax UInt
) List[JpegSamples] {
	return comps.map(
		c => JpegSamples(
			jpeg_plane(c), c.blocks_wide * DCT_SIZE,
			[(width * c.h + hmax - 1) / hmax, (height * c.v + vmax - 1) / vmax],
			hmax / c.h, vmax / c.v, hmax % c.h == 0 and vmax % c.v == 0
		)
	)
}

/*
Converts decoded components to pixels: dequantizes and inverse-transforms each, upsamples
subsampled ones like libjpeg, and converts YCbCr, CMYK and YCCK to gray (one component)
or RGB. `adobe` is the Adobe transform byte, or `NO_CODE` without one; `jfif` says a JFIF marker
was present.
*/
export fn jpeg_raster(
	comps &List[JpegComponent], width, height, adobe UInt, jfif Bool
) Image {
	var hmax UInt = 1
	var vmax UInt = 1

	for c in comps {
		hmax = hmax.max(c.h)
		vmax = vmax.max(c.v)
	}

	samples := jpeg_samples(comps, width, height, hmax, vmax)
	count := comps.length()
	color := JpegColor(count, jpeg_is_ycc(comps, adobe, jfif), adobe)
	var m UInt = 3
	if count == 1 { m = 1 }

	var pixels List[UInt8] = [0].repeated(width * height * m)
	var s = [0, 0, 0, 0]
	var rows = comps.map(c => [0].repeated(width))

	for y in 0..height {
		for c in 0..count {
			samples[c].fill_row(y, width, rows[c])
		}

		for x in 0..width {
			for c in 0..count {
				s[c] = rows[c][x]
			}
			color.store(pixels, (y * width + x) * m, s)
		}
	}

	return Image(width, height, color_mode(m), pixels)
}
