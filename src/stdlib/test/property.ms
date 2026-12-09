// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.random.read

import (
	Pair from "@std/collections/collections.ms",
	panic from "@std/core.ms",
	stderr from "@std/io/io.ms",
	wrapping_add, wrapping_multiply from "@std/math/bits.ms",
	max_int from "@std/math/math.ms",
	environment from "@std/os/env.ms",
	secure_int from "@std/random.ms",
	expect_fault, fail from "@std/test/test.ms",
	milliseconds, monotonic from "@std/time.ms",

	signed from "@std/internal/count.ms",
)

/*
Property-based testing for `test` blocks. A property is a function that must hold for every value a generator produces.
`check` runs it on many generated values and, on failure, shrinks the input to a small counterexample.

Generators draw integers from a `Source` that records them, so a failing input shrinks by editing the recorded
draws (deleting spans, lowering values) and replaying the generator. Every generator, including your own
built with `map`, `flat_map`, `lists` and the rest, therefore shrinks without a shrinker of its own.

Example: `check("reverse twice", lists(ints(-100, 100)), xs => expect_equal(xs.reversed().reversed(), xs))?`.
`ms test --runs N`, `--seed N` and `--fuzz DURATION` set the case count, the starting seed and a time budget.
*/

// The recorded stream of draws that a generator reads. Create one with `source`;
// generators call `draw`.
export type Source {
	// Every draw so far, in order, each within its bound.
	choices List[Int]
	// How many entries of `choices` the current generation has read.
	pos UInt
	// Pseudo-random state; fresh draws past the recorded prefix come from it.
	state Int
	// True while generating new input, false while replaying a recorded prefix (missing
	// draws read as 0).
	fresh Bool
	// Set by `filter` when it cannot satisfy its predicate; `check` discards such cases
	// instead of running them.
	invalid Bool
}

// Internal: returns the next 64 random bits as a signed Int (SplitMix64).
fn var Source.next_bits() Int {
	self.state = wrapping_add(self.state, -7046029254386353131)

	var z = self.state
	z = wrapping_multiply(z ^ (z >>> 30), -4658895280553007687)
	z = wrapping_multiply(z ^ (z >>> 27), -7723592293110705685)
	return z ^ (z >>> 31)
}

// Returns a source that generates fresh input from `seed`.
export fn source(seed Int) Source {
	return Source([], 0, seed, true, false)
}

// A generated value and the source after the draws that made it.
export type Drawn[T] {
	// The value a generator built from the draws it read.
	value T
	// The source to continue drawing from; draws already made are recorded in it.
	source Source
}

// Draws an integer from 0 through `max`, both included, and returns it with the
// advanced source; `max` must not be negative. Fresh draws favor the two ends.
// Shrinking lowers each draw toward 0, so 0 is the simplest outcome.
export fn draw(move source Source, max Int) Drawn[Int] {
	var s = source
	var value = 0

	if s.pos < s.choices.length() {
		value = s.choices[s.pos]
		if value > max {
			value = max
		}
		s.choices[s.pos] = value
	} else if s.fresh {
		bits := s.next_bits()
		positive := bits >>> 1
		edge := (bits >>> 59) % 16

		if edge == 0 {
			value = 0
		} else if edge == 1 {
			value = max
		} else if max == max_int {
			value = positive
		} else {
			value = positive % (max + 1)
		}

		s.choices.append(value)
	} else {
		s.choices.append(0)
	}

	s.pos += 1
	return Drawn(value, s)
}

// A generator of `T` values. Build one with the functions in this module and run it
// with `check`.
export type Gen[T] {
	// Reads draws from the source and builds a value.
	make fn(move Source) Drawn[T]
}

// Returns a generator that applies `transform` to every generated value.
fn Gen[T].map[B](move transform fn(T) B) Gen[B] {
	source := self.clone()
	return Gen[B](s => map_draw(source, transform, s))
}

// Generates a value, then generates again with the generator that `next` returns for
// it (dependent generation).
fn Gen[T].flat_map[B](move next fn(T) Gen[B]) Gen[B] {
	source := self.clone()
	return Gen[B](s => flat_map_draw(source, next, s))
}

// Keeps only the values for which `keep` is true. After 50 consecutive rejections the
// case is marked invalid and discarded.
fn Gen[T].filter(move keep fn(T) Bool) Gen[T] {
	source := self.clone()
	return Gen[T](s => filter_draw(source, keep, s))
}

// Generates one value from this generator and one from `other`, and combines them
// with `combine`.
fn Gen[T].zip[B, C](other Gen[B], move combine fn(T, B) C) Gen[C] {
	owner := self.clone()
	partner := other.clone()
	return Gen[C](s => zip_draw(owner, partner, combine, s))
}

// Generates integers from `low` through `high`, both included, shrinking toward the
// value nearest 0. When the range spans 0, a sign draw comes first and the magnitude
// after it. `high - low` must fit in Int.
export fn ints(low, high Int) Gen[Int] {
	return Gen[Int](s => ints_draw(s, low, high))
}

fn ints_draw(move s Source, low, high Int) Drawn[Int] {
	if low >= 0 {
		drawn := draw(s, high - low)
		value := drawn.value
		return Drawn(low + value, drawn.source)
	}

	if high <= 0 {
		drawn2 := draw(s, high - low)
		value := drawn2.value
		return Drawn(high - value, drawn2.source)
	}

	drawn3 := draw(s, 1)
	sign := drawn3.value

	if sign == 0 {
		drawn4 := draw(drawn3.source, high)
		value := drawn4.value
		return Drawn(value, drawn4.source)
	}

	drawn5 := draw(drawn3.source, 0 - low)
	value := drawn5.value
	return Drawn(0 - value, drawn5.source)
}

// Generates `true` and `false`, shrinking toward `false`.
export fn bools() Gen[Bool] {
	return Gen[Bool](s => bool_draw(s))
}

fn bool_draw(move s Source) Drawn[Bool] {
	drawn := draw(s, 1)
	value := drawn.value
	return Drawn(value == 1, drawn.source)
}

// Generates floats from `low` through `high` at 2^-53 resolution, shrinking toward
// `low`. The bounds may be as far apart as the largest finite Floats.
export fn floats(low, high Float) Gen[Float] {
	return Gen[Float](s => float_draw(s, low, high))
}

fn float_draw(move s Source, low, high Float) Drawn[Float] {
	drawn := draw(s, 9007199254740992)
	value := drawn.value
	fraction := value.to_float() / 9007199254740992.0
	span := high - low
	if span - span != 0.0 {
		// The span overflows: weigh the ends instead of scaling the distance between
		// them.
		return Drawn(low * (1.0 - fraction) + high * fraction, drawn.source)
	}

	return Drawn(low + span * fraction, drawn.source)
}

// Always generates a copy of `value`, consuming no draws, so it never shrinks.
export fn constant[T Clonable](value T) Gen[T] {
	own := value.clone()
	return Gen[T](s => Drawn(own.clone(), s))
}

// Generates one of `values`, shrinking toward the first. `values` must not be empty.
export fn element_of[T Clonable](values List[T]) Gen[T] {
	own := values.clone()
	return Gen[T](s => element_draw(own, s))
}

fn element_draw[T Clonable](values List[T], move s Source) Drawn[T] {
	drawn := draw(s, signed(values.length()) - 1)
	value := drawn.value
	return Drawn(values[value.to_uint64() or 0].clone(), drawn.source)
}

// Generates by picking one of `gens`, shrinking toward the first. `gens` must not be
// empty.
export fn one_of[T](gens List[Gen[T]]) Gen[T] {
	own := gens.clone()
	return Gen[T](s => one_draw(own, s))
}

fn one_draw[T](gens List[Gen[T]], move s Source) Drawn[T] {
	drawn := draw(s, signed(gens.length()) - 1)
	value := drawn.value
	return gens[value.to_uint64() or 0].make(drawn.source)
}

fn map_draw[A, B](gen Gen[A], transform fn(A) B, move s Source) Drawn[B] {
	drawn := gen.make(s)
	return Drawn(transform(drawn.value), drawn.source)
}

fn flat_map_draw[A, B](gen Gen[A], next fn(A) Gen[B], move s Source) Drawn[B] {
	drawn := gen.make(s)
	return next(drawn.value).make(drawn.source)
}

fn filter_draw[T](gen Gen[T], keep fn(T) Bool, move s Source) Drawn[T] {
	var cursor = s
	var tries = 0

	while true {
		drawn := gen.make(cursor)
		tries += 1
		if keep(drawn.value) { return Drawn(drawn.value, drawn.source) }

		if tries >= 50 {
			var rejected = drawn.source
			rejected.invalid = true
			return Drawn(drawn.value, rejected)
		}

		cursor = drawn.source
	}
}

fn zip_draw[A, B, C](
	first Gen[A],
	second Gen[B],
	combine fn(A, B) C,
	move s Source
) Drawn[C] {
	drawn := first.make(s)

	// The first value is read after the second draw, so the source it left is copied
	// rather than moved out of `drawn`.
	drawn2 := second.make(drawn.source.clone())
	return Drawn(combine(drawn.value, drawn2.value), drawn2.source)
}

// Generates a value or `null`, shrinking toward `null`.
export fn optionals[T](move gen Gen[T]) Gen[T?] {
	return Gen[T?](s => optional_draw(gen, s))
}

fn optional_draw[T](gen Gen[T], move s Source) Drawn[T?] {
	drawn := draw(s, 3)
	flag := drawn.value
	if flag == 0 { return Drawn(null, drawn.source) }

	drawn2 := gen.make(drawn.source)
	return Drawn(drawn2.value, drawn2.source)
}

// Generates lists of `min_length` through `max_length` elements, shrinking toward fewer
// and simpler elements.
export fn lists[T](
	move gen Gen[T], min_length UInt = 0, max_length UInt = 20
) Gen[List[T]] {
	return Gen[List[T]](s => list_draw(gen, min_length, max_length, s))
}

fn list_draw[T](gen Gen[T], min_length, max_length UInt, move s Source) Drawn[List[T]] {
	var items = List[T]()
	var cursor = s

	while items.length() < min_length {
		drawn := gen.make(cursor)
		items.append(drawn.value)
		cursor = drawn.source
	}

	// Each further element is preceded by a continue flag so that deleting an element's
	// draws removes the element.
	while items.length() < max_length {
		drawn2 := draw(cursor, 3)
		flag := drawn2.value

		if flag == 0 {
			cursor = drawn2.source
			break
		}

		drawn3 := gen.make(drawn2.source)
		items.append(drawn3.value)
		cursor = drawn3.source
	}

	return Drawn(items, cursor)
}

// Generates strings of up to `max_length` characters drawn from `alphabet`, shrinking
// toward shorter text of its first characters. `alphabet` must not be empty.
export fn strings(
	alphabet String = "abcdefghijklmnopqrstuvwxyz0123456789 ", max_length UInt = 20
) Gen[String] {
	var letters = List[String]()
	letters.extend(alphabet.chars())
	return lists(element_of(letters), 0, max_length).map(cs => cs.join(""))
}

// Generates a 2-element `Pair`.
export fn pairs[A, B](move first Gen[A], move second Gen[B]) Gen[Pair[A, B]] {
	return first.zip(second, (a, b) => Pair(a, b))
}

// Run settings. `ms test` fills them from `--runs`, `--seed` and `--fuzz` through
// environment variables.
export type Settings {
	// Cases to run when not fuzzing.
	runs Int
	// Time budget in milliseconds; above 0, cases run until it expires instead of
	// stopping at `runs`.
	fuzz_milliseconds Int
	// First case seed, or null for a random one that failures report.
	seed Int?
}

// Returns the run settings, with `runs` as the default case count, after applying the
// `ms test` flag overrides (`MS_TEST_RUNS`, `MS_TEST_SEED`, `MS_TEST_FUZZ_MS`).
export fn settings(runs Int = 100) Settings {
	var found = Settings(runs, 0, null)
	environment := environment().get_or(Map[String, String]())
	text := environment.get("MS_TEST_RUNS")
	if text != null {
		found.runs = text.parse_int() or runs
	}

	text := environment.get("MS_TEST_SEED")
	if text != null {
		found.seed = text.parse_int()
	}

	text := environment.get("MS_TEST_FUZZ_MS")
	if text != null {
		found.fuzz_milliseconds = text.parse_int() or 0
	}
	return found
}

// Internal: the result of running one case: the replayed source, and the failure when
// the property did not hold.
type Outcome {
	source Source
	failure Error?
}

fn run_case[T](gen Gen[T], property fn(T) Void!, move s Source) Outcome {
	drawn := gen.make(s)
	value := drawn.value
	if drawn.source.invalid { return Outcome(drawn.source, null) }

	/*
    The property runs under `expect_fault` so a fault becomes a failing case that shrinks like an error.
    It faults with `property_failed` when the property returns an error; that message is then read in full by rerunning
    on a regenerated value, because the faulted run may have consumed `value` (Windows runs it in this process).
    */
	faulted := expect_fault(() => run_property(property, value))
	if faulted.is_error() { return Outcome(drawn.source, null) }

	message := faulted.get_or("")
	if message != property_failed {
		return Outcome(drawn.source, Error(f"fault: {message}"))
	}

	replayed := Source(drawn.source.choices.take(drawn.source.pos), 0, 0, false, false)
	drawn2 := gen.make(replayed)
	again := drawn2.value
	outcome := property(again)
	return Outcome(drawn.source, outcome.err().clone())
}

property_failed := "property returned an error"

fn run_property[T](property fn(T) Void!, value T) Void {
	if property(value).is_error() {
		panic(property_failed)
	}
}

// Internal: the order that guarantees shrinking terminates: fewer draws first, then
// lexicographically smaller.
fn simpler(candidate, current List[Int]) Bool {
	if candidate.length() != current.length() {
		return candidate.length() < current.length()
	}

	for i in 0..candidate.length() {
		if candidate[i] != current[i] { return candidate[i] < current[i] }
	}
	return false
}

fn replay[T](gen Gen[T], property fn(T) Void!, choices List[Int]) Outcome {
	return run_case(gen, property, Source(choices.clone(), 0, 0, false, false))
}

// Tries `candidate`; returns the used draws when it still fails and is simpler than
// `current`.
fn attempt[T](
	gen Gen[T],
	property fn(T) Void!,
	candidate,
	current List[Int]
) List[Int]? {
	outcome := replay(gen, property, candidate)
	if outcome.failure == null { return null }

	used := outcome.source.choices.take(outcome.source.pos)
	if not simpler(used, current) { return null }

	return used
}

// The state of one shrinking run: the smallest failing choices found so far and the
// replays spent.
type Shrinker[T] {
	best List[Int]
	spent, budget Int
	progress Bool
}

// Replays `candidate` and keeps it when it still fails with simpler choices.
fn var Shrinker[T].try(gen Gen[T], property fn(T) Void!, candidate List[Int]) Void {
	self.spent += 1

	used := attempt(gen, property, candidate, self.best)
	if used == null { return }

	self.best = used
	self.progress = true
}

// Whether the replay budget is not yet used up.
fn Shrinker[T].has_budget() Bool {
	return self.spent < self.budget
}

// Tries deleting each span of `size` choices, from the end.
fn var Shrinker[T].delete_spans(gen Gen[T], property fn(T) Void!, size UInt) Void {
	if self.best.length() < size { return }

	// Counts down from the last start without going below zero.
	var from = self.best.length() - size + 1

	while from > 0 and self.has_budget() {
		from -= 1

		start := from
		self.try(
			gen, property, self.best.take(start).concat(self.best.drop(start + size))
		)
	}
}

// Tries lowering the choice at `index` to zero, half, and one less.
fn var Shrinker[T].lower(gen Gen[T], property fn(T) Void!, index UInt) Void {
	current := self.best[index]

	for target in [0, current / 2, current - 1] {
		if target < 0 or target >= self.best[index] or not self.has_budget() {
			continue
		}

		var candidate = self.best.clone()
		candidate[index] = target
		self.try(gen, property, candidate)
	}
}

// Shrinks failing `choices`: deletes spans, then lowers values, until a full pass makes
// no progress or `budget` replays run.
fn shrink[T](
	gen Gen[T],
	property fn(T) Void!,
	choices List[Int],
	budget Int
) List[Int] {
	var run = Shrinker[T](
		best: choices.clone(), spent: 0, budget: budget, progress: true
	)

	while run.progress and run.has_budget() {
		run.progress = false

		sizes List[UInt] := [8, 4, 2, 1]
		for size in sizes {
			run.delete_spans(gen, property, size)
		}

		var index UInt = 0

		while index < run.best.length() and run.has_budget() {
			run.lower(gen, property, index)
			index += 1
		}
	}

	return run.best
}

// The first seed of a run: the option, else the command line's, else a fresh random
// one.
fn base_seed(options PropertyOptions, config Settings) Int! {
	given := options.seed or config.seed
	if given != null { return ok(given) }

	return secure_int(0, max_int)
}

// Settings for `check`: how many cases to generate (default 100) and an optional fixed
// seed that replays a failing run.
export type PropertyOptions {
	// Number of generated cases (default 100).
	runs Int = 100
	// Fixes the random seed to replay a failure; `null` picks a fresh seed.
	seed Int? = null
}

/*
Runs `property` on generated values and fails, naming a shrunk counterexample, when it returns an error.
A property returns a `Result`, like a test assertion; write it with `expect_*` calls and `?`.
A fault (`panic`) inside a property counts as a failing case and shrinks like an error.
*/
export fn check[T](
	name String,
	gen Gen[T],
	property fn(T) Void!,
	options PropertyOptions = PropertyOptions()
) Void! {
	config := settings(options.runs)
	base := base_seed(options, config)?
	fuzzing := config.fuzz_milliseconds > 0
	if fuzzing {
		// Printed first so an interrupted run can still be replayed.
		(
			stderr()
			.write(
				f"fuzzing property '{name}' from seed {base} (rerun with --seed {base})\n"
			)
			.get()
		)
	}

	deadline := monotonic().shift(milliseconds(config.fuzz_milliseconds))
	var case_index = 0
	var executed = 0
	var discarded = 0

	while (
		(fuzzing and monotonic().compare(deadline) < 0)
		or (not fuzzing and executed < config.runs)
	) {
		case_seed := wrapping_add(base, case_index)
		case_index += 1

		outcome := run_case(gen, property, source(case_seed))

		if outcome.source.invalid {
			discarded += 1
			if discarded > 10 * config.runs + 1000 {
				return fail(
					f"property '{name}': {discarded} generated cases were discarded by filter; loosen the filter"
				)
			}

			continue
		}

		executed += 1

		message := outcome.failure
		if message != null {
			return report(
				name,
				gen,
				property,
				Failure(
					source: outcome.source.clone(), message: message.clone(),
					seed: case_seed, executed: executed
				),
			)
		}
	}
}

// A failing generated case: what drew it, why it failed, and where it came from.
type Failure {
	source Source
	message Error
	seed, executed Int
}

fn report[T](name String, gen Gen[T], property fn(T) Void!, found Failure) Void! {
	failing := found.source
	seed := found.seed
	executed := found.executed
	used := failing.choices.take(failing.pos)
	small := shrink(gen, property, used, 2000)
	final := replay(gen, property, small)
	drawn := gen.make(Source(small.clone(), 0, 0, false, false))
	shown := drawn.value
	reason := final.failure.clone() or found.message.clone()

	// The failure keeps the details of the assertion that failed, which name its source
	// position.
	return error(Error(f"""
    property '{name}' failed after {executed} cases (case seed {seed}; rerun with --seed {seed})
    counterexample: {shown}
    {reason.message}
    """, kind: "EIO", details: reason.details.clone()))
}
