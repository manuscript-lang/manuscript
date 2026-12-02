// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// `ms1 run --profile`: runs a built program with the runtime's sampling profiler on,
// converts the folded stacks it wrote into a bundle directory and reports the busiest
// functions as text or as a versioned JSON document (src/cli/profile_command.c).
import (
	Bytes from "@std/bytes.ms",
	base64_encode from "@std/data/encoding.ms",
	stderr, stdout from "@std/io/io.ms",
	create_directory, exists, read_file, remove, write_file from "@std/os/fs.ms",
	dirname, join from "@std/os/path.ms",
	RunOptions, run from "@std/os/process.ms",

	FoldedProfile,
	TopEntry,
	encode_pprof,
	parse_folded,
	percent_hundredths,
	period_nanos,
	render_top,
	top_functions from "./profile_folded.ms",
	BuildArtifact, JsonDiag from "./report_json.ms",
	JsonPos, render from "@tooling/json_document.ms",
)

PROGRAM_NAME := "program"
PERF_REPORT := "perf report -i perf.data --no-children"

// Where one profiling run keeps its files.
export type Bundle {
	// The directory as the user wrote it, and its absolute path.
	display, output, program, folded, allocs String
}

// What a run was asked for.
export type ProfileRequest {
	file, build_type String
	json, allocs Bool
	top Int
	args List[String]
}

// The functions that allocate most.
type AllocRow {
	function String
	allocations, bytes Int
}

// One function of the report, with its shares of the samples.
type TopRow {
	function String
	flat Int
	flat_percent Float
	cum Int
	cum_percent Float
}

type PerfCommands {
	record, report String
}

type AllocsSection {
	period, allocations, bytes Int
	top List[AllocRow]
}

// The `profile` member: what was sampled, and with `--allocs` who allocated. Each part
// is left out when its file was not read.
type ProfileSection {
	samples, hz, duration_ns Int?
	top List[TopRow]?
	perf PerfCommands?
	allocs AllocsSection?
}

// The document of `ms run --profile --json`.
type ProfileDocument {
	format Int
	command, build_type, source_root, output String
	completed Bool
	exit_code Int
	artifacts List[BuildArtifact]
	stdout String
	diagnostics List[JsonDiag]
	reason, stdout_base64 String?
	profile ProfileSection?
}

// What the run has produced so far, for the report.
type State {
	artifacts List[BuildArtifact]
	status Int
	completed Bool
	reason, phase, message, captured_text, report, allocs_text String
	section ProfileSection?
	captured_base64 String?
}

fn new_state() State {
	return State([], 0, false, "", "", "", "", "", "", null, null)
}

fn bundle_file(bundle Bundle, name String) String {
	return join([bundle.output.clone(), name.clone()])
}

// A new bundle in `directory` (default `profile`), which must not exist yet; it is
// created here.
export fn new_bundle(directory, absolute String) Bundle! {
	display := if directory.is_empty() { "profile" } else { directory.clone() }
	output := absolute.clone()
	if exists(output.clone()).get_or(false) {
		return error(Error(bundle_problem(output, "File exists")))
	}
	if not exists(dirname(output.clone())).get_or(false) {
		return error(Error(bundle_problem(output, "No such file or directory")))
	}

	created := create_directory(output.clone(), true)
	if created.is_error() {
		return error(Error(bundle_problem(output, "cannot create the directory")))
	}

	return ok(
		Bundle(
			display.clone(),
			output.clone(),
			join([output.clone(), PROGRAM_NAME.clone()]),
			join([output.clone(), "profile.folded"]),
			join([output.clone(), "allocs.folded"]),
		)
	)
}

fn bundle_problem(output, cause String) String {
	return f"profile directory must be new: mkdir {output}: {cause}; choose a path that does not exist with --out-dir <directory>"
}

fn perf_record(program String, args List[String]) String {
	return f"MS_PERF_MAP=1 perf record -F 999 --call-graph fp -o perf.data -- {program}{args.map(arg => f" {arg}").join("")}"
}

fn percent(part, total Int) Float {
	return percent_hundredths(part, total).to_float() / 100.0
}

fn section(
	profile FoldedProfile,
	entries List[TopEntry],
	request ProfileRequest,
	program String,
) ProfileSection {
	shown := if entries.length() < request.top { entries.length() } else { request.top }
	rows := (0..shown).map(
		index => TopRow(
			profile.names[entries[index].function].clone(),
			entries[index].flat,
			percent(entries[index].flat, profile.total),
			entries[index].cum,
			percent(entries[index].cum, profile.total),
		)
	)
	return ProfileSection(
		profile.total,
		profile.hz,
		profile.total * period_nanos(profile),
		rows,
		PerfCommands(perf_record(program, request.args), PERF_REPORT.clone()),
		null,
	)
}

// ---- allocations ----

// The value after `# <key> ` in the runtime's comments, or 0.
fn comment_value(text, key String) Int {
	prefix := f"# {key} "

	for line in text.lines() {
		if not line.starts_with(prefix) { continue }
		return line.slice(prefix.length(), line.length()).trim().parse_int() or 0
	}

	return 0
}

// An allocation belongs to the innermost Manuscript function of its stack: the runtime
// frames above it are how it got the memory, not who asked.
fn stack_owner(profile FoldedProfile, frames List[Int]) String {
	for step in 0..frames.length() {
		name := profile.names[frames[frames.length() - 1 - step]]
		if name != "[runtime]" { return name.clone() }
	}

	return "[runtime]"
}

// Adds one profile's counts to the row of each stack's owner.
fn add_rows(
	var rows List[AllocRow],
	var index Map[String, Int],
	profile FoldedProfile,
	bytes Bool,
) Void {
	for stack in profile.stacks {
		owner := stack_owner(profile, stack.frames)
		known := index.get(owner)
		at := known or rows.length()

		if known == null {
			rows.append(AllocRow(owner.clone(), 0, 0))
			index.add(owner.clone(), at)
		}

		if bytes {
			rows[at].bytes += stack.count
		} else {
			rows[at].allocations += stack.count
		}
	}
}

fn left_pad(text String, width Int) String {
	return f"{" ".repeat(if text.length() + 1 < width { width - text.length() - 1 } else { 0 })} {text}"
}

fn alloc_percent(part, total Int) String {
	hundredths := percent_hundredths(part, total)
	rest := hundredths % 100
	return f"{hundredths / 100}.{rest / 10}{rest % 10}%"
}

fn by_allocations(a, b AllocRow) Int {
	if a.allocations != b.allocations { return b.allocations - a.allocations }
	if a.bytes != b.bytes { return b.bytes - a.bytes }

	return a.function.compare(b.function)
}

// `section` with the allocation report added.
fn merge_allocs(section ProfileSection?, allocs AllocsSection) ProfileSection {
	if section == null {
		return ProfileSection(null, null, null, null, null, allocs.clone())
	}
	return ProfileSection(
		section.samples,
		section.hz,
		section.duration_ns,
		section.top.clone(),
		section.perf.clone(),
		allocs.clone(),
	)
}

// The allocation report.
type AllocReport {
	text String
	section AllocsSection
}

fn read_text(path String) String? {
	if not exists(path.clone()).get_or(
		false
	) { return null }

	read := read_file(path).wait()
	if read.is_error() { return null }

	return read.get().decode_utf8()
}

// The report from the runtime's two allocation files; the error says why there is none.
fn read_allocs(bundle Bundle, top Int) AllocReport! {
	bytes_path := f"{bundle.allocs}.bytes"
	counts_text := read_text(bundle.allocs)
	bytes_text := read_text(bytes_path)

	if counts_text == null or bytes_text == null {
		missing := if counts_text == null { bundle.allocs.clone() } else { bytes_path.clone() }
		return error(
			Error(
				f"the program wrote no allocation profile to {missing}; a program that never allocates on its main thread, a runtime built without profiling support or a program killed before cleanup writes nothing"
			)
		)
	}

	counts := parse_folded(counts_text).map_error(
		cause => Error(f"cannot read {bundle.allocs}: {cause.message}")
	)?
	bytes := parse_folded(bytes_text).map_error(
		cause => Error(f"cannot read {bytes_path}: {cause.message}")
	)?
	var rows = List[AllocRow]()
	var index = Map[String, Int]()
	add_rows(rows, index, counts, false)
	add_rows(rows, index, bytes, true)

	sorted := rows.sorted(by_allocations)
	period := comment_value(counts_text, "period")
	shown := if sorted.length() < top { sorted.length() } else { top }
	var text = f"Allocations on the main thread: about {counts.total} ({bytes.total} bytes), sampling every {period}th; top {shown} of {sorted.length()} functions\n"
	text += f"{left_pad("allocs", 10)}{left_pad("allocs%", 8)}{left_pad("bytes", 13)}  function\n"

	for at in 0..shown {
		row := sorted[at]
		text += f"{left_pad(f"{row.allocations}", 10)}{left_pad(alloc_percent(row.allocations, counts.total), 8)}{left_pad(f"{row.bytes}", 13)}  {row.function}\n"
	}

	return ok(
		AllocReport(
			text,
			AllocsSection(
				period,
				counts.total,
				bytes.total,
				(0..shown).map(at => sorted[at].clone()),
			),
		)
	)
}

// ---- running ----

fn diagnostic_of(request ProfileRequest, state State) JsonDiag {
	return JsonDiag(
		"MSN001",
		state.phase.clone(),
		state.message.clone(),
		JsonPos(request.file.clone(), 1, 1, 0),
	)
}

fn print_document(request ProfileRequest, output String, state State) Void {
	failed := not state.message.is_empty()
	text := state.captured_text
	document := ProfileDocument(
		1,
		"profile",
		request.build_type.clone(),
		"",
		output.clone(),
		state.completed,
		state.status,
		state.artifacts.clone(),
		if state.captured_base64 == null { text.clone() } else { "" },
		if failed { [diagnostic_of(request, state)] } else { [] },
		if state.reason.is_empty() { null } else { state.reason.clone() },
		state.captured_base64.clone(),
		state.section.clone(),
	)
	print(render(document))
}

// A problem with the bundle or its files: the run goes on, and the status says so.
fn note_problem(var state State, request ProfileRequest, message String) Void {
	state.phase = "artifact"
	state.message = message.clone()
	if not request.json {
		void stderr().write(f"{message}\n").get()
	}
	if state.status == 0 { state.status = 1 }
}

fn write_bundle_file(
	var state State,
	request ProfileRequest,
	bundle Bundle,
	name String,
	data Bytes,
	kind String,
) Void {
	path := bundle_file(bundle, name)
	written := write_file(path.clone(), data, replace: true).wait()
	if written.is_error() and state.message.is_empty() {
		note_problem(
			state,
			request,
			f"cannot write the profile bundle in {bundle.output}: cannot write {path}",
		)
	}
	state.artifacts.append(BuildArtifact(kind.clone(), path.clone(), "written"))
}

// The `manifest.json` of a bundle.
type Manifest {
	format Int
	executable, folded, pprof, top String
	samples, hz Int
}

fn manifest_of(profile FoldedProfile) String {
	return f"{render(Manifest(1, PROGRAM_NAME.clone(), "profile.folded", "profile.pb", "top.txt", profile.total, profile.hz))}\n"
}

// Converts what the runtime wrote into the bundle files and the report.
fn convert(
	var state State,
	request ProfileRequest,
	bundle Bundle,
	time_nanos Int,
) Void {
	text := read_text(bundle.folded)

	if text == null {
		note_problem(
			state,
			request,
			f"the program wrote no profile to {bundle.folded} (it exited with status {state.status}); a runtime built without profiling support or a program killed before cleanup writes nothing",
		)
		state.artifacts.append(
			BuildArtifact("folded", bundle.folded.clone(), "missing")
		)
		return
	}

	parsed := parse_folded(text)

	if parsed.is_error() {
		note_problem(
			state,
			request,
			f"cannot read {bundle.folded}: {parsed.err().message}",
		)
		state.artifacts.append(
			BuildArtifact("folded", bundle.folded.clone(), "written")
		)
		return
	}

	profile := parsed.get()
	entries := top_functions(profile)
	state.report = render_top(profile, entries, request.top)
	state.artifacts.append(BuildArtifact("folded", bundle.folded.clone(), "written"))
	write_bundle_file(
		state,
		request,
		bundle,
		"profile.pb",
		encode_pprof(profile, time_nanos),
		"pprof",
	)
	write_bundle_file(state, request, bundle, "top.txt", state.report.to_bytes(), "top")
	write_bundle_file(
		state,
		request,
		bundle,
		"manifest.json",
		manifest_of(profile).to_bytes(),
		"manifest",
	)
	state.section = section(profile, entries, request, bundle.program)
}

fn convert_allocs(var state State, request ProfileRequest, bundle Bundle) Void {
	report := read_allocs(bundle, request.top)

	if report.is_error() {
		note_problem(state, request, report.err().message)
		return
	}

	state.artifacts.append(BuildArtifact("allocs", bundle.allocs.clone(), "written"))
	state.artifacts.append(
		BuildArtifact("allocs_bytes", f"{bundle.allocs}.bytes", "written")
	)
	write_bundle_file(
		state,
		request,
		bundle,
		"allocs.txt",
		report.get().text.to_bytes(),
		"allocs_top",
	)
	state.allocs_text = report.get().text.clone()
	state.section = merge_allocs(state.section, report.get().section)
}

fn print_text_report(request ProfileRequest, bundle Bundle, state State) Void {
	var out = state.report.clone()
	if not state.allocs_text.is_empty() { out += f"\n{state.allocs_text}" }
	out += f"\nProfile bundle: {bundle.display}\n"

	files := [
		[
			"profile.folded", "folded stacks (flamegraph.pl, inferno, speedscope)"
		],
		["profile.pb", "pprof protobuf (go tool pprof, pprof -http=:8080)"],
		["top.txt", "this report"],
		[PROGRAM_NAME.clone(), "the profiled executable"],
	]

	for entry in files {
		shown := join([bundle.display.clone(), entry[0].clone()])
		out += f"  {shown}{" ".repeat(if shown.length() < 28 { 28 - shown.length() } else { 0 })} {entry[1]}\n"
	}

	record := perf_record(
		join([bundle.display.clone(), PROGRAM_NAME.clone()]),
		request.args,
	)
	out += f"\nTo sample with perf instead (no ms involved):\n  {record}\n  {PERF_REPORT}\nBuilds keep frame pointers, DWARF line tables and a perf map (/tmp/perf-<pid>.map, written when MS_PERF_MAP=1), so perf resolves Manuscript function names and lines.\n"
	void stdout().write(out).get()
}

// A failure of `ms run --profile` itself: the message on stderr unless the build
// already reported it, and with `--json` the document.
export fn profile_failure(
	request ProfileRequest,
	output,
	phase,
	message String,
	reported Bool,
) Int {
	var state = new_state()
	state.phase = phase.clone()
	state.message = message.clone()
	state.status = 1
	state.reason = f"{phase}_error"
	if not reported {
		void stderr().write(f"{message}\n").get()
	}
	if request.json { print_document(request, output, state) }
	return 1
}

// Runs the built program with the profiler on and reports what it sampled.
export fn profile_program(bundle Bundle, request ProfileRequest, time_nanos Int) Int {
	var state = new_state()
	state.artifacts.append(
		BuildArtifact("executable", bundle.program.clone(), "verified")
	)

	var environment = Map[String, String]()
	environment.add("MS_PROFILE", bundle.folded.clone())
	if request.allocs {
		environment.add("MS_PROFILE_ALLOCS", bundle.allocs.clone())
	}

	ran := run(
		bundle.program.clone(),
		request.args.clone(),
		RunOptions(env: environment),
	).wait()
	if ran.is_error() {
		return profile_failure(
			request,
			bundle.output,
			"execution",
			ran.err().message,
			false,
		)
	}

	finished := ran.get()
	state.completed = true
	state.reason = "program_exit"
	state.status = finished.exit_code
	void stderr().write(finished.stderr.decode_utf8() or "").get()

	decoded := finished.stdout.decode_utf8()

	if request.json {
		if decoded == null {
			state.captured_base64 = base64_encode(finished.stdout)
		} else {
			state.captured_text = decoded
		}
	} else {
		void stdout().write(decoded or "").get()
	}

	convert(state, request, bundle, time_nanos)
	if request.allocs { convert_allocs(state, request, bundle) }

	if request.json {
		print_document(request, bundle.output, state)
	} else if not state.report.is_empty() {
		print_text_report(request, bundle, state)
	}

	return state.status
}

// Removes a bundle this run made, so a failed build does not block a retry.
export fn discard_bundle(bundle Bundle) Void {
	void remove(bundle.output.clone(), true)
}
