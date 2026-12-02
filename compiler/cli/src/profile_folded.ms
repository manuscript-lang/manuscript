// What `ms run --profile` does with the stacks the runtime wrote: read the folded text,
// rank the functions, render the text report and encode the pprof protobuf
// (src/cli/profile_folded.c).
import Bytes, BytesBuilder from "@std/bytes.ms"

export DEFAULT_HZ := 99
export DEFAULT_TOP := 20
LOW_SAMPLES := 100

// One distinct stack: function ids, outermost first, and how often it was sampled.
export type Stack {
	frames List[Int]
	count Int
}

// Sampled stacks. Function ids index `names`; equal stacks are summed in the order
// they were first seen.
export type FoldedProfile {
	hz, total Int
	names List[String]
	stacks List[Stack]
}

// A function's samples: its own (`flat`) and those of every stack it appears in
// (`cum`, counted once per stack).
export type TopEntry {
	function, flat, cum Int
}

fn positive_count(text String) Int? {
	if text.is_empty() or text.length() > 18 { return null }

	var value = 0

	for byte in text.view_bytes().values() {
		if byte < 48 or byte > 57 { return null }

		value = value * 10 + (byte.to_int() - 48)
	}

	if value == 0 { return null }

	return value
}

fn line_error(number Int, what, line String) Error {
	return Error(f"line {number}: {what} \"{line}\"")
}

// The count after the last space of a line, and the stack before it.
type Sample {
	stack String
	count Int
}

fn read_sample(line String) Sample? {
	space := line.last_index_of(" ")
	if space == null or space == 0 { return null }

	count := positive_count(line.slice(space + 1, line.length()))
	if count == null { return null }

	return Sample(line.slice(0, space), count)
}

// `# hz=<n>` is the only comment that means anything.
fn read_hz(comment String, current Int) Int? {
	body := comment.slice(1, comment.length()).trim()
	if not body.starts_with("hz=") { return current }

	return positive_count(body.slice(3, body.length()).trim())
}

fn function_id(var profile FoldedProfile, var ids Map[String, Int], name String) Int {
	known := ids.get(name)
	if known != null { return known }

	profile.names.append(name.clone())
	ids.add(name.clone(), profile.names.length() - 1)
	return profile.names.length() - 1
}

// Reads the runtime's folded text: `frame;frame count` lines, `#` comments and the
// header `# hz=<n>`. A malformed line is an error naming its number.
export fn parse_folded(text String) FoldedProfile! {
	var profile = FoldedProfile(DEFAULT_HZ, 0, [], [])
	var ids = Map[String, Int]()
	var seen = Map[String, Int]()
	var number = 0

	for raw in text.split("\n") {
		number += 1

		line := raw.trim_end()
		if line.trim().is_empty() { continue }

		if line.starts_with("#") {
			hz := read_hz(line, profile.hz)
			if hz == null { return error(line_error(number, "invalid hz header", line)) }

			profile.hz = hz
			continue
		}

		sample := read_sample(line)
		if sample == null {
			return error(
				line_error(
					number,
					"expected '<frame>;<frame> <count>', got",
					line,
				)
			)
		}

		parts := sample.stack.split(";")
		if parts.any(part => part.is_empty()) {
			return error(
				line_error(
					number,
					"expected '<frame>;<frame> <count>', got",
					line,
				)
			)
		}

		known := seen.get(sample.stack)

		if known == null {
			frames := parts.map(part => function_id(profile, ids, part))
			profile.stacks.append(Stack(frames, sample.count))
			seen.add(sample.stack.clone(), profile.stacks.length() - 1)
		} else {
			profile.stacks[known].count += sample.count
		}

		profile.total += sample.count
	}

	return ok(profile)
}

// Nanoseconds between two samples.
export fn period_nanos(profile FoldedProfile) Int {
	return 1000000000 / (if profile.hz == 0 { 1 } else { profile.hz })
}

// `part` of `total` in hundredths of a percent (`4545` is 45.45%), rounded to nearest.
export fn percent_hundredths(part, total Int) Int {
	if total == 0 { return 0 }
	return (part * 10000 + total / 2) / total
}

// The functions ordered by flat samples, then cumulative, then name.
export fn top_functions(profile FoldedProfile) List[TopEntry] {
	count := profile.names.length()
	var flat = (0..count).map(_id => 0)
	var cum = (0..count).map(_id => 0)

	for stack in profile.stacks {
		if stack.frames.is_empty() { continue }

		leaf := stack.frames[stack.frames.length() - 1]
		flat[leaf] += stack.count

		// A recursive frame counts once per stack.
		var counted = List[Int]()

		for function in stack.frames {
			if counted.contains(function) { continue }

			counted.append(function)
			cum[function] += stack.count
		}
	}

	entries := (0..count).map(id => TopEntry(id, flat[id], cum[id]))
	return entries.sorted((a, b) => by_rank(a, b, profile.names))
}

// Busiest first: flat samples, then cumulative, then the function name.
fn by_rank(a, b TopEntry, names List[String]) Int {
	if a.flat != b.flat { return b.flat - a.flat }
	if a.cum != b.cum { return b.cum - a.cum }

	return names[a.function].compare(names[b.function])
}

fn left_pad(text String, width Int) String {
	return f"{" ".repeat(if text.length() < width { width - text.length() } else { 0 })}{text}"
}

// `45.45` for 4545 hundredths.
fn percent_text(hundredths Int) String {
	rest := hundredths % 100
	return f"{hundredths / 100}.{rest / 10}{rest % 10}"
}

// The text report of the `top` busiest functions.
export fn render_top(profile FoldedProfile, entries List[TopEntry], top Int) String {
	total := profile.total
	shown := if entries.length() < top { entries.length() } else { top }
	centiseconds := (total * period_nanos(profile) + 5000000) / 10000000
	var out = f"Showing top {shown} of {entries.length()} functions ({total} samples, {profile.hz} Hz, {percent_text(centiseconds)}s)\n"
	out += f"{left_pad("flat", 8)}{left_pad(" flat%", 8)}{left_pad(" cum", 9)}{left_pad(" cum%", 8)}  function\n"

	for index in 0..shown {
		entry := entries[index]
		flat := left_pad(percent_text(percent_hundredths(entry.flat, total)), 6)
		cum := left_pad(percent_text(percent_hundredths(entry.cum, total)), 6)
		out += f"{left_pad(f"{entry.flat}", 8)} {flat}% {left_pad(f"{entry.cum}", 8)} {cum}%  {profile.names[entry.function]}\n"
	}

	if total < LOW_SAMPLES {
		out += f"note: {total} samples is too few to rank functions; run the program for several seconds (about 100 samples or more) or give it more work\n"
	}
	return out
}

// A count as a varint operand; the counts here are never negative.
fn word(value Int) UInt64 {
	return value.to_uint64() or 0
}

// A protobuf field holding `body`.
fn message(var out BytesBuilder, field Int, body Bytes) Void {
	out.append_uvarint(word(field * 8 + 2))
	out.append_uvarint(word(body.length()))
	out.append_bytes(body)
}

fn varint_field(var out BytesBuilder, field, value Int) Void {
	out.append_uvarint(word(field * 8))
	out.append_uvarint(word(value))
}

fn packed(var out BytesBuilder, field Int, values List[Int]) Void {
	var body = BytesBuilder()
	for value in values { body.append_uvarint(word(value)) }
	message(out, field, body.build())
}

fn value_type(var out BytesBuilder, field, kind, unit Int) Void {
	var body = BytesBuilder()
	varint_field(body, 1, kind)
	varint_field(body, 2, unit)
	message(out, field, body.build())
}

// The profile as a pprof `profile.proto` message, uncompressed, which pprof and
// speedscope read. String table: "", four fixed texts, then one per function name.
export fn encode_pprof(profile FoldedProfile, time_nanos Int) Bytes {
	fixed := 5
	period := period_nanos(profile)
	var out = BytesBuilder()
	value_type(out, 1, 1, 2)
	value_type(out, 1, 3, 4)

	for stack in profile.stacks {
		var sample = BytesBuilder()

		// pprof lists the leaf first; function ids start at 1.
		packed(sample, 1, stack.frames.reversed().map(frame => frame + 1))
		packed(sample, 2, [stack.count, stack.count * period])
		message(out, 2, sample.build())
	}

	for id in 1..profile.names.length() + 1 {
		var line = BytesBuilder()
		varint_field(line, 1, id)

		var location = BytesBuilder()
		varint_field(location, 1, id)
		message(location, 4, line.build())
		message(out, 4, location.build())
	}

	for id in 1..profile.names.length() + 1 {
		var function = BytesBuilder()
		varint_field(function, 1, id)
		varint_field(function, 2, fixed - 1 + id)
		varint_field(function, 3, fixed - 1 + id)
		message(out, 5, function.build())
	}

	for text in ["", "samples", "count", "cpu", "nanoseconds"] {
		message(out, 6, text.to_bytes())
	}
	for name in profile.names { message(out, 6, name.to_bytes()) }
	varint_field(out, 9, time_nanos)
	varint_field(out, 10, profile.total * period)
	value_type(out, 11, 3, 4)
	varint_field(out, 12, period)
	return out.build()
}
