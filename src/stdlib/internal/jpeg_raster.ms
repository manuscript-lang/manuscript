import (
	Raster, byte, max_of, min_of, zeroed from "@std/image/codec.ms",
	jpeg_clamp, jpeg_dct_matrix from "@std/image/jpeg_tables.ms",

	JpegComponent from "@std/internal/jpeg_entropy.ms",
)

// Inverse-transforms the rows of the block at coefficient offset `base`:
// tmp[y][x] = sum_u M[x][u] * F[y][u], kept at scale 64. The matrix is symmetric (row
// 7 - x is row x with odd columns negated), so outputs x and 7 - x are an even part
// plus or minus an odd part: half the multiplications. `c` is scratch for one row.
fn jpeg_idct_rows(comp JpegComponent, base Int, var tmp, c List[Int]) Void {
	for y in 0..8 {
		for u in 0..8 {
			c[u] = comp.coef[base + y * 8 + u] * comp.quant[y * 8 + u]
		}

		for x in 0..4 {
			var even = 0
			var odd = 0

			for k in 0..4 {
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
fn jpeg_idct_columns(tmp List[Int], var plane List[UInt8], stride, ox, oy Int) Void {
	for x in 0..8 {
		for y in 0..4 {
			var even = 0
			var odd = 0

			for k in 0..4 {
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
fn jpeg_plane(comp JpegComponent) List[UInt8] {
	stride := comp.blocks_wide * 8
	var plane = zeroed(stride * comp.blocks_high * 8)
	var tmp = [0].repeated(64)
	var c = [0].repeated(8)

	for by in 0..comp.blocks_high {
		for bx in 0..comp.blocks_wide {
			base := (by * comp.blocks_wide + bx) * 64
			jpeg_idct_rows(comp, base, tmp, c)
			jpeg_idct_columns(tmp, plane, stride, bx * 8, by * 8)
		}
	}

	return plane
}

// One component's samples and how they stretch over the full-resolution grid.
type JpegSamples {
	plane List[UInt8]
	stride Int
	// The component's width and height in samples.
	span List[Int]
	// Grid pixels per sample, horizontally and vertically.
	hr, vr Int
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
fn JpegSamples.across(x, px, py Int) Int {
	here := self.plane[py * self.stride + px].to_int()
	near := (
		self
		.plane[
			py * self.stride + jpeg_clamp(
				if x % 2 == 0 { px - 1 } else { px + 1 }, self.span[0] - 1
			)
		]
		.to_int()
	)
	return (3 * here + near + (if x % 2 == 0 { 1 } else { 2 })) / 4
}

// Component sample (x, y) of the full-resolution grid, filtered along y.
fn JpegSamples.down(y, px, py Int) Int {
	ny := jpeg_clamp(if y % 2 == 0 { py - 1 } else { py + 1 }, self.span[1] - 1)
	here := self.plane[py * self.stride + px].to_int()
	near := self.plane[ny * self.stride + px].to_int()
	return (3 * here + near + (if y % 2 == 0 { 1 } else { 2 })) / 4
}

// Component sample (x, y) of the full-resolution grid, filtered along both axes.
fn JpegSamples.both(x, y, px, py Int) Int {
	ny := jpeg_clamp(if y % 2 == 0 { py - 1 } else { py + 1 }, self.span[1] - 1)
	nx := jpeg_clamp(if x % 2 == 0 { px - 1 } else { px + 1 }, self.span[0] - 1)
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
fn JpegSamples.sample(y, x Int) Int {
	if self.replicates() {
		return (
			self
			.plane[
				(y / max_of(self.vr, 1)) * self.stride + x / max_of(
					self.hr, 1
				)
			]
			.to_int()
		)
	}

	px := min_of(x / self.hr, self.span[0] - 1)
	py := min_of(y / self.vr, self.span[1] - 1)
	if self.vr == 1 { return self.across(x, px, py) }
	if self.hr == 1 { return self.down(y, px, py) }

	return self.both(x, y, px, py)
}

// Fills `row` with component samples of row `y`, `width` pixels wide.
fn JpegSamples.fill_row(y, width Int, var row List[Int]) Void {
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
fn JpegSamples.fill_row_fancy(y, width Int, var row List[Int]) Void {
	last_x := self.span[0] - 1
	last_y := self.span[1] - 1
	py := min_of(y / 2, last_y)
	odd_y := y % 2
	ny := jpeg_clamp(py + 2 * odd_y - 1, last_y)
	base := py * self.stride
	near_base := ny * self.stride

	for x in 0..width {
		px := min_of(x / 2, last_x)
		odd_x := x % 2
		nx := jpeg_clamp(px + 2 * odd_x - 1, last_x)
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
	count Int
	// Whether three components are YCbCr.
	ycc Bool
	// The Adobe transform byte, or -1 without an Adobe marker.
	adobe Int
}

// Stores the pixel with component samples `s` at `at`: one channel for gray, three for
// the rest.
fn JpegColor.store(var pixels List[UInt8], at Int, s List[Int]) Void {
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
fn JpegColor.store_cmyk(var pixels List[UInt8], at Int, s List[Int]) Void {
	var t0 = s[0]
	var t1 = s[1]
	var t2 = s[2]
	var tk = s[3]

	if self.adobe == 2 {
		t0 = 255 - ycc_red(s[0], s[2])
		t1 = 255 - ycc_green(s[0], s[1], s[2])
		t2 = 255 - ycc_blue(s[0], s[1])
	}

	if self.adobe < 0 {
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
fn jpeg_is_ycc(comps List[JpegComponent], adobe Int, jfif Bool) Bool {
	if comps.length() != 3 or adobe == 0 { return false }
	return not (
		comps[0].id == 82 and comps[1].id == 71 and comps[2].id == 66 and not jfif
	)
}

// The samples of each component with their stretch over the `hmax` by `vmax` grid.
fn jpeg_samples(
	comps List[JpegComponent], width, height, hmax, vmax Int
) List[JpegSamples] {
	return comps.map(
		c => JpegSamples(
			jpeg_plane(c), c.blocks_wide * 8,
			[(width * c.h + hmax - 1) / hmax, (height * c.v + vmax - 1) / vmax],
			hmax / c.h, vmax / c.v, hmax % c.h == 0 and vmax % c.v == 0
		)
	)
}

/*
Converts decoded components to pixels: dequantizes and inverse-transforms each, upsamples
subsampled ones like libjpeg, and converts YCbCr, CMYK and YCCK to gray (one component)
or RGB. `adobe` is the Adobe transform byte, or -1 without one; `jfif` says a JFIF marker
was present.
*/
export fn jpeg_raster(
	comps List[JpegComponent], width, height, adobe Int, jfif Bool
) Raster {
	var hmax = 1
	var vmax = 1

	for c in comps {
		hmax = max_of(hmax, c.h)
		vmax = max_of(vmax, c.v)
	}

	samples := jpeg_samples(comps, width, height, hmax, vmax)
	count := comps.length()
	color := JpegColor(count, jpeg_is_ycc(comps, adobe, jfif), adobe)
	m := if count == 1 { 1 } else { 3 }
	var pixels = zeroed(width * height * m)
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

	return Raster(width, height, m, pixels)
}
