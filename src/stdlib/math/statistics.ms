import (
	BigRat, rat_of_float, rat_of_int from "@std/math/big.ms",
	frexp, ldexp, sqrt from "@std/math/math.ms",

	signed from "@std/internal/runtime/count.ms",
)

/*
Summary statistics over a `List[Float]`, in binary64 arithmetic.
An operation that needs more data than it was given returns null: the mean of an empty list, the sample variance of one value.
A request that has no answer returns null or an empty list: a percentile outside 0 to 100, mismatched list lengths, a bin count below 1, fewer than two quantile parts.
`statistics.mean([1.0, 2.0, 6.0])` is `3.0`.
*/

// Equal-width counts over a range of values, from `bin_counts`.
// (`@std/data/histogram.ms` has the recording `Histogram`.)
export type BinCounts {
	// The least value counted, which is the lower edge of the first bin.
	low Float
	// The greatest value counted, which is the upper edge of the last bin.
	high Float
	// The number of values in each bin; the last bin includes `high`.
	counts List[Int]
}

// The least-squares line `y = slope * x + intercept` fitted by `linear_regression`.
export type Regression {
	// The change in `y` per unit of `x`.
	slope Float
	// The value of `y` at `x = 0`.
	intercept Float
}

// Returns the arithmetic mean, or null for an empty list.
// Example: `mean([1.0, 2.0, 6.0])` is `3.0`.
export fn mean(values &List[Float]) Float? {
	if values.is_empty() { return null }

	sum := values.sum()
	ordinary := sum / values.length().to_float()
	if sum.is_finite() { return ordinary }

	// Keep the existing NaN/infinity behavior; only a finite-input overflow needs
	// repair.
	for value in values {
		if not value.is_finite() { return ordinary }
	}

	// Exact accumulation preserves small cancellation residuals that scaling would
	// discard.
	var total = rat_of_int(0)

	for value in values {
		// A finite Float always converts, so this branch only skips what cannot occur.
		term := rat_of_float(value)
		if term != null {
			total = total.add(term)
		}
	}

	if average := total.divide(rat_of_int(signed(values.length()))) {
		result := average.to_float()
		if result != null { return result }
	}

	// The exact average of finite inputs lies between their finite extrema, so this
	// return is only reached for input the checks above already sent to `ordinary`.
	return ordinary
}

// Returns the median, the middle value of the sorted list or the mean of the two middle
// values, or null for an empty list. Example: `median([5.0, 1.0, 3.0, 2.0])` is `2.5`.
export fn median(values &List[Float]) Float? {
	if values.is_empty() { return null }

	ordered := values.sorted()
	middle := ordered.length() / 2
	if ordered.length() % 2 == 1 { return ordered[middle] }

	low := ordered[middle - 1]
	high := ordered[middle]
	sum := low + high

	// Only overflowing finite sums need halves; halving tiny values would lose
	// precision.
	if not sum.is_finite() and low.is_finite() and high.is_finite() {
		return low / 2.0 + high / 2.0
	}

	return sum / 2.0
}

// Returns the most frequent value, or null for an empty list. When several values are
// equally frequent the least one wins. Example: `mode([2.0, 1.0, 2.0, 1.0, 3.0])` is
// `1.0`.
export fn mode(values &List[Float]) Float? {
	if values.is_empty() { return null }

	ordered := values.sorted()
	var best = ordered[0]
	var best_count UInt = 0
	var run_start UInt = 0

	for i in 1..ordered.length() + 1 {
		if i == ordered.length() or ordered[i] != ordered[run_start] {
			if i - run_start > best_count {
				best = ordered[run_start]
				best_count = i - run_start
			}

			run_start = i
		}
	}

	return best
}

// The sum of squared deviations from the mean as `squares * 2^(2 * exponent)`, so a
// representable variance never overflows or underflows on the way.
type Moments {
	squares Float
	exponent Int
}

// Returns the sum of squared deviations from the mean, or null for an empty list or any
// nonfinite value (which then follows plain Float rules). Values are scaled by a power
// of two to at most 1 in magnitude and shifted by the first value, then summed with
// compensation, so a large common offset keeps its variation.
fn centered_moments(values &List[Float]) Moments? {
	if values.is_empty() { return null }

	var scale = 0.0

	for value in values {
		if not value.is_finite() { return null }

		scale = scale.max(value.abs())
	}

	if scale == 0.0 { return Moments(squares: 0.0, exponent: 0) }

	exponent := frexp(scale).exponent
	origin := ldexp(values[0], -exponent)
	var total = DeviationSum()
	for value in values {
		total.add(ldexp(value, -exponent) - origin)
	}

	center := total.value() / values.length().to_float()
	var squares = DeviationSum()

	for value in values {
		delta := (ldexp(value, -exponent) - origin) - center
		squares.add(delta * delta)
	}

	return Moments(squares: squares.value(), exponent: exponent)
}

// Returns the sum of squared distances from the mean divided by `divisor`, or null for
// an empty list.
fn spread_variance(values &List[Float], divisor UInt) Float? {
	moments := centered_moments(values)

	if moments != null {
		result := moments.squares / divisor.to_float()
		return ldexp(ldexp(result, moments.exponent), moments.exponent)
	}

	// Nonfinite input follows Float rules around the plain mean.
	center := mean(values)

	if center != null {
		total := values.map(value => (value - center) * (value - center)).sum()
		return total / divisor.to_float()
	}

	return null
}

// Returns the population variance (divide by n), or null for an empty list.
// Example: `population_variance([1.0, 2.0, 3.0, 4.0])` is `1.25`.
export fn population_variance(values &List[Float]) Float? {
	return spread_variance(values, values.length())
}

// Returns the sample variance (divide by n - 1), or null when the list has fewer than
// two values. Example: `variance([1.0, 2.0, 3.0, 4.0])` is `1.6666666666666667`.
export fn variance(values &List[Float]) Float? {
	if values.length() < 2 { return null }
	return spread_variance(values, values.length() - 1)
}

// Returns the population standard deviation, or null for an empty list.
export fn population_stdev(values &List[Float]) Float? {
	spread_squared := population_variance(values)
	if spread_squared != null {
		return deviation_from_variance(values, spread_squared, 0)
	}

	return null
}

// Returns the sample standard deviation, or null when the list has fewer than two
// values. Example: `stdev([2.0, 4.0, 4.0, 4.0, 5.0, 5.0, 7.0, 9.0])` is about `2.138`.
export fn stdev(values &List[Float]) Float? {
	spread_squared := variance(values)
	if spread_squared != null {
		return deviation_from_variance(values, spread_squared, 1)
	}

	return null
}

// The greatest absolute value, or null when any value is not finite.
fn greatest_finite_magnitude(values &List[Float]) Float? {
	var scale = 0.0

	for value in values {
		if not value.is_finite() { return null }

		scale = scale.max(value.abs())
	}

	return scale
}

// The deviation of `values` after scaling them by 2^-exponent so squares cannot
// underflow.
fn scaled_deviation(values &List[Float], exponent Int, correction UInt) Float {
	origin := ldexp(values[0], -exponent)
	var total = DeviationSum()
	for value in values {
		total.add(ldexp(value, -exponent) - origin)
	}

	center := total.value() / values.length().to_float()
	var squares = DeviationSum()

	for value in values {
		delta := (ldexp(value, -exponent) - origin) - center
		squares.add(delta * delta)
	}

	return sqrt(squares.value() / (values.length() - correction).to_float())
}

// Preserve ordinary rounding; avoid requiring the squared result to fit for extreme
// finite inputs.
fn deviation_from_variance(
	values &List[Float], spread_squared Float, correction UInt
) Float {
	ordinary := sqrt(spread_squared)
	if spread_squared.is_finite() and spread_squared >= 2.2250738585072014e-308 {
		return ordinary
	}

	scale := greatest_finite_magnitude(values)
	if scale == null { return ordinary }
	if scale == 0.0 { return 0.0 }

	exponent := frexp(scale).exponent
	normalized := scaled_deviation(values, exponent, correction)
	result := ldexp(normalized, exponent)

	// Population deviation cannot exceed the greatest input magnitude.
	if correction == 0 { return result.min(scale) }
	if normalized == 0.0 { return 0.0 }

	// Sample deviation is at most sqrt(2) times scale. Only these extreme inputs
	// can cross Float's overflow midpoint; decide that boundary exactly.
	if scale > 1.7976931348623157e308 / 2.0 {
		if sample_deviation_overflows(values) { return 1.0 / 0.0 }
		return result.min(1.7976931348623157e308)
	}

	return result
}

fn sample_deviation_overflows(values &List[Float]) Bool {
	var total = rat_of_int(0)
	var squares = rat_of_int(0)

	for value in values {
		term := rat_of_float(value)

		if term != null {
			total = total.add(term)
			squares = squares.add(term.multiply(term))
		}
	}

	count := rat_of_int(signed(values.length()))
	numerator := squares.multiply(count).subtract(total.multiply(total))

	// Round-to-nearest overflows at MAX + half its upward ulp, including the tie.
	maximum := rat_of_float(1.7976931348623157e308)

	if maximum != null {
		half_ulp := rat_of_float(ldexp(1.0, 970))

		if half_ulp != null {
			midpoint := maximum.add(half_ulp)
			bound := midpoint.multiply(
				midpoint
			).multiply(count).multiply(rat_of_int(signed(values.length()) - 1))
			return numerator.compare(bound) >= 0
		}
	}

	return false
}

// Compensated summation on the bounded fallback coordinates.
type DeviationSum {
	total, correction Float = 0.0
}

fn var DeviationSum.add(value Float) Void {
	next := self.total + value

	if self.total.abs() >= value.abs() {
		self.correction += (self.total - next) + value
	} else {
		self.correction += (value - next) + self.total
	}

	self.total = next
}

fn DeviationSum.value() Float {
	return self.total + self.correction
}

/*
Returns the value `percent` percent of the way through the sorted list, interpolating linearly between neighbors, or null for an empty list or a `percent` outside 0 to 100 (NaN included).
`percent` runs from 0.0 (the least value) to 100.0 (the greatest).
Example: `percentile([1.0, 2.0, 3.0, 4.0, 5.0], 25.0)` is `2.0`.
*/
export fn percentile(values &List[Float], percent Float) Float? {
	if not (percent >= 0.0 and percent <= 100.0) { return null }
	if values.is_empty() { return null }

	return percentile_sorted(values.sorted(), percent)
}

// Interpolates the percentile of an already sorted, non-empty list. The rank is
// `percent * (n - 1) / 100`, so an integer percent at an exact rank is not displaced by
// an earlier rounding of `percent / 100`.
fn percentile_sorted(ordered &List[Float], percent Float) Float {
	position := percent * (ordered.length() - 1).to_float() / 100.0
	below := (position.truncate_to_int() or 0).to_uint64() or 0
	return interpolate_sorted(ordered, below, position - below.to_float())
}

// Blends the neighbours at `below` and `below + 1` by `fraction` in 0 through 1.
fn interpolate_sorted(ordered &List[Float], below UInt, fraction Float) Float {
	if below + 1 >= ordered.length() { return ordered[ordered.length() - 1] }

	low := ordered[below]
	high := ordered[below + 1]

	// An exact position or equal neighbors return the neighbor; interpolating would
	// turn `inf - inf` or `inf * 0` into NaN.
	if fraction == 0.0 or low == high { return low }

	// A lone infinite neighbor stays the result of the weighted blend.
	if not low.is_finite() and high != -low { return low }

	span := high - low

	// Finite opposite-sign endpoints can overflow their difference, not their weighted
	// mean. Keep the original formula for finite spans to preserve small/subnormal
	// rounding.
	if not span.is_finite() and low.is_finite() and high.is_finite() {
		return low * (1.0 - fraction) + high * fraction
	}

	return low + span * fraction
}

/*
Returns the `parts - 1` cut points that divide the sorted values into `parts` groups of equal probability, using the same interpolation as `percentile`.
An empty list, or a `parts` below 2, gives an empty list.
Example: `quantiles([1.0, 2.0, 3.0, 4.0, 5.0], 4)` is `[2.0, 3.0, 4.0]`.
*/
export fn quantiles(values &List[Float], parts UInt) List[Float] {
	var cuts List[Float] = []
	if values.is_empty() or parts < 2 { return cuts }

	ordered := values.sorted()

	// The rank `i * (n - 1) / parts` is split in integers, so cut points at exact ranks
	// return the element.
	span := ordered.length() - 1

	for i in 1..parts {
		numerator := i * span
		cuts.append(interpolate_sorted(
			ordered, numerator / parts,
			(numerator % parts).to_float() / parts.to_float()
		))
	}

	return cuts
}

/*
Counts the values into `bins` equal-width bins between the least and greatest value, or returns null for an empty list or a `bins` below 1.
Values equal to the greatest value fall in the last bin, so an infinite greatest value does. When every value is equal they all fall in the first bin.
When the range is infinite, the finite values fall in the first bin.
Example: `if bins := bin_counts([1.0, 2.0, 2.0, 3.0], 2): print(bins.counts)` prints `[1, 3]`.
*/
export fn bin_counts(values &List[Float], bins UInt) BinCounts? {
	if bins < 1 or values.is_empty() { return null }

	low := values.min() or 0.0
	high := values.max() or 0.0
	if needs_exact_bins(values, low, high, bins) {
		return BinCounts(
			low: low, high: high, counts: exact_bin_counts(values, low, high, bins)
		)
	}

	return BinCounts(
		low: low, high: high, counts: float_bin_counts(values, low, high, bins)
	)
}

// Whether the bin width is so small it is subnormal, so floating-point binning would
// lose boundaries: only a finite range of finite values qualifies.
fn needs_exact_bins(values &List[Float], low, high Float, bins UInt) Bool {
	if low >= high or not low.is_finite() or not high.is_finite() { return false }

	// A range beyond the Float maximum is measured in halves so the width stays finite.
	width := bin_width(low, high, bins)
	if width >= 2.2250738585072014e-308 { return false }

	return values.all(value => value.is_finite())
}

// The width of one of `bins` bins over [low, high]; the range is measured in halves
// when it exceeds the Float maximum or an end is infinite.
fn bin_width(low, high Float, bins UInt) Float {
	halved := not (high - low).is_finite()
	if halved { return (high / 2.0 - low / 2.0) / bins.to_float() }

	return (high - low) / bins.to_float()
}

// The bin of `value` by floating-point arithmetic.
fn bin_of(value, low, high, width Float, bins UInt) UInt {
	if low < high and value >= high { return bins - 1 }
	if width <= 0.0 or not width.is_finite() { return 0 }

	halved := not (high - low).is_finite()
	origin := if halved { low / 2.0 } else { low }
	scaled := if halved { value / 2.0 } else { value }
	bin := (((scaled - origin) / width).truncate_to_int() or 0).to_uint64() or 0
	if bin >= bins { return bins - 1 }

	return bin
}

fn float_bin_counts(values &List[Float], low, high Float, bins UInt) List[Int] {
	width := bin_width(low, high, bins)
	var counts = [0].repeated(bins)

	for value in values {
		bin := bin_of(value, low, high, width, bins)
		counts.set(bin, counts[bin] + 1)
	}

	return counts
}

// A subnormal width loses bin boundaries. Classify exact binary64 inputs instead.
fn exact_bin_counts(values &List[Float], low, high Float, bins UInt) List[Int] {
	origin := finite_bin_rat(low)
	span := finite_bin_rat(high).subtract(origin)
	var counts = [0].repeated(bins)

	if multiplier := rat_of_int(signed(bins)).divide(span) {
		for value in values {
			bin := exact_bin_of(value, high, origin, multiplier, bins)
			counts.set(bin, counts[bin] + 1)
		}

		return counts
	}

	return counts
}

// The bin of one value; an index too large for Int belongs in the last bin.
fn exact_bin_of(value, high Float, origin, multiplier &BigRat, bins UInt) UInt {
	if value >= high { return bins - 1 }

	position := finite_bin_rat(value).subtract(origin).multiply(multiplier)
	hit := position.floor().to_int()
	if hit == null { return bins - 1 }

	return hit.to_uint64() or bins - 1
}

fn finite_bin_rat(value Float) BigRat {
	return rat_of_float(value) or rat_of_int(0)
}

// The sums of deviation products (`xy`) and squares (`xx`, `yy`) of two paired lists,
// with each list's mean.
type Spread {
	xy, xx, yy, mean_x, mean_y Float
}

// Returns the `Spread` of two lists, or null when their lengths differ or there are
// fewer than two pairs.
fn spread(xs, ys &List[Float]) Spread? {
	if xs.length() != ys.length() or xs.length() < 2 { return null }

	mean_x := mean(xs) or 0.0
	mean_y := mean(ys) or 0.0
	var xy = 0.0
	var xx = 0.0
	var yy = 0.0

	for i in 0..xs.length() {
		dx := xs[i] - mean_x
		dy := ys[i] - mean_y
		xy += dx * dy
		xx += dx * dx
		yy += dy * dy
	}

	return Spread(xy: xy, xx: xx, yy: yy, mean_x: mean_x, mean_y: mean_y)
}

/*
Returns the Pearson correlation of paired values, from -1.0 to 1.0, or null when there are fewer than two pairs or either list has no spread.
Lists of different lengths return null.
Example: `correlation([1.0, 2.0, 3.0], [2.0, 4.0, 6.0])` is `1.0`.
*/
export fn correlation(xs, ys &List[Float]) Float? {
	// Correlation is unchanged by scaling each list, so power-of-two scaling keeps
	// every square and product in range.
	s := spread(unit_scaled(xs), unit_scaled(ys))

	if s != null {
		if s.xx == 0.0 or s.yy == 0.0 { return null }

		// One square root of the product is correctly rounded, so perfectly linear data
		// gives exactly 1.0; the product of two roots is not. The roots are the
		// fallback when the product would lose its precision to underflow.
		product := s.xx * s.yy
		root := if product >= 2.2250738585072014e-308 {
			sqrt(product)
		} else {
			sqrt(s.xx) * sqrt(s.yy)
		}
		return (s.xy / root).max(-1.0).min(1.0)
	}

	return null
}

// Returns the values multiplied by the power of two that brings the greatest magnitude
// into [0.5, 1); lists with a nonfinite value or only zeros are unchanged.
fn unit_scaled(values &List[Float]) List[Float] {
	var scale = 0.0

	for value in values {
		if not value.is_finite() { return values.clone() }

		scale = scale.max(value.abs())
	}

	if scale == 0.0 { return values.clone() }

	exponent := frexp(scale).exponent
	return values.map(value => ldexp(value, -exponent))
}

/*
Returns the least-squares line through paired values, or null when there are fewer than two pairs or the `xs` are all equal.
Lists of different lengths return null.
Example: `linear_regression([1.0, 2.0, 3.0], [3.0, 5.0, 7.0])` has slope `2.0` and intercept `1.0`.
*/
export fn linear_regression(xs, ys &List[Float]) Regression? {
	s := spread(xs, ys)

	if s != null {
		if (
			well_conditioned(s.mean_x, s.xx, xs.length(), false)
			and well_conditioned(s.mean_y, s.yy, ys.length(), true)
		) {
			slope := s.xy / s.xx
			return Regression(slope: slope, intercept: s.mean_y - slope * s.mean_x)
		}

		x_exponent := unit_exponent(xs)

		if x_exponent != null {
			y_exponent := unit_exponent(ys)
			if y_exponent != null {
				return finite_regression(xs, ys, x_exponent, y_exponent)
			}
		}

		// Nonfinite input follows Float rules around the plain means.
		if s.xx == 0.0 { return null }

		slope := s.xy / s.xx
		return Regression(slope: slope, intercept: s.mean_y - slope * s.mean_x)
	}

	return null
}

/*
Whether the plain sum of squared deviations `squares` around `mean` is trustworthy: it neither overflowed nor lost precision to
underflow, and the spread is not lost against a large common offset (mean square deviation above 2^-20 of the squared mean).
A flat list (`allow_flat`) has no spread to lose. Anything else, including nonfinite input, takes the scaled path or plain Float rules.
*/
fn well_conditioned(mean, squares Float, count UInt, allow_flat Bool) Bool {
	if squares == 0.0 { return allow_flat and mean.is_finite() }
	if not (squares >= 1e-250 and squares <= 1e250) { return false }

	return squares > mean * mean * count.to_float() * 9.5367431640625e-7
}

// The exponent that brings the greatest magnitude into [0.5, 1), or null when a value
// is not finite; zeros give 0.
fn unit_exponent(values &List[Float]) Int? {
	var scale = 0.0

	for value in values {
		if not value.is_finite() { return null }

		scale = scale.max(value.abs())
	}

	if scale == 0.0 { return 0 }

	return frexp(scale).exponent
}

// Values scaled by a power of two, as offsets from the first one and then from their
// center.
type Centered {
	origin, center Float
	deviations List[Float]
}

fn centered(values &List[Float], exponent Int) Centered {
	origin := ldexp(values[0], -exponent)
	var total = DeviationSum()
	for value in values {
		total.add(ldexp(value, -exponent) - origin)
	}

	center := total.value() / values.length().to_float()
	deviations := values.map(value => (ldexp(value, -exponent) - origin) - center)
	return Centered(origin: origin, center: center, deviations: deviations)
}

/*
Each list is scaled by its own power of two and measured from its first value, so squares and products stay in range and a large common
offset keeps its variation; the deviations are then scaled again, summed with compensation, and the units are restored at the end.
*/
fn finite_regression(xs, ys &List[Float], x_exponent, y_exponent Int) Regression? {
	x := centered(xs, x_exponent)
	y := centered(ys, y_exponent)
	x_unit := unit_exponent(x.deviations) or 0
	y_unit := unit_exponent(y.deviations) or 0
	var xx = DeviationSum()
	var xy = DeviationSum()

	for i in 0..xs.length() {
		a := ldexp(x.deviations[i], -x_unit)
		b := ldexp(y.deviations[i], -y_unit)
		xx.add(a * a)
		xy.add(a * b)
	}

	if xx.value() == 0.0 { return null }

	ratio := xy.value() / xx.value()
	scaled_slope := ldexp(ratio, y_unit - x_unit)
	scaled_intercept := (
		(y.origin - scaled_slope * x.origin) + (y.center - scaled_slope * x.center)
	)
	return Regression(
		slope: ldexp(ratio, y_unit - x_unit + y_exponent - x_exponent),
		intercept: ldexp(scaled_intercept, y_exponent)
	)
}
