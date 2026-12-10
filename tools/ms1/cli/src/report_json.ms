// The format-1 JSON documents the commands print, as typed records that `render`
// encodes with the standard-library encoder.
import (
	Data from "@std/core.ms",
	JsonValue, parse from "@std/data/json.ms",

	JsonFix, JsonPos, JsonText from "@tooling/json_document.ms",
	json_compact, json_pretty_ordered from "@tooling/json_out.ms",
)

// One diagnostic of a `check` or `lint` document.
export type JsonDiag {
	code, phase, message String
	position JsonPos
	subcode String?
	end JsonPos?
	fix JsonFix?
}

// The document of `ms check --json` and `ms lint --json`.
export type DiagnosticsDocument {
	format Int
	diagnostics List[JsonDiag]
	text JsonText?
}

// The `<output>.ms-build.json` beside a built program.
export type BuildMetadata {
	format Int
	version, backend, build_type String
}

// A file `ms build --json` reports on.
export type BuildArtifact {
	kind, path, state String
}

// The document of `ms build --json`: the artifact inventory, or why the build failed.
export type BuildDocument {
	format Int
	command, build_type, source_root, output String
	completed Bool
	exit_code Int
	artifacts List[BuildArtifact]
	stdout String
	diagnostics List[JsonDiag]
	reason String?
}

// The document of `ms run --json`; `reason` is set for a program that did not run.
export type RunDocument {
	format Int
	source_root String
	exit_code Int
	stdout, stderr String
	diagnostics List[JsonDiag]
	reason String?
	fault JsonValue?
}

// Where a fault happened.
export type FaultPosition {
	file String
	line Int
}

// One frame of a fault's trace; `repeated` counts the frames folded into it.
export type FaultFrame {
	function, file String
	line Int
	repeated Int?
}

// The `fault` of a run that ended in one.
export type FaultRecord {
	kind, message String
	trace List[FaultFrame]
	trace_truncated, cleanups_ran Bool
	cleanup_faults List[String]
	exit_code Int
	position FaultPosition?
}

// `fault` as the nested object a run document carries, its members in C's order.
export fn fault_value(fault &FaultRecord) JsonValue? {
	order := [
		"kind", "message", "position", "trace", "trace_truncated", "cleanups_ran",
		"cleanup_faults", "exit_code"
	]
	return nested(json_pretty_ordered(fault, order).get())
}

// One step of the combined `ms check --json`; `result` is the step's own document.
export type StepDocument {
	name, status String
	exit_code, duration_ns Int
	result JsonValue?
	reason String?
}

// The document of `ms check --json` without `--only`.
export type CheckDocument {
	format Int
	target String
	ok Bool
	steps List[StepDocument]
}

// One input of `ms check --each --json`.
export type EachResult {
	target String
	exit_code Int
	document JsonValue
	stderr String
}

// The document of `ms check --each --json`.
export type EachDocument {
	results List[EachResult]
}

// One library match of `ms search --json`.
export type SearchMatch {
	name, kind, definition, origin String
	type String?
	doc, effects String?
	// The places a project symbol is used; absent for a standard-library one.
	uses List[String]?
}

// The document of `ms search --json`.
export type SearchDocument {
	format Int
	query String
	project_total Int
	matches List[SearchMatch]
}

// One test of `ms test --json`.
export type TestEntry {
	index, duration_ns Int
	name, status String
	failure String?
}

// The counts of `ms test --json`.
export type TestSummary {
	available, selected, passed, failed, skipped, not_run, duration_ns Int
}

// The document of `ms test --json`.
export type TestDocument {
	format Int
	source_root String
	tests List[TestEntry]
	summary TestSummary
	completed Bool
	exit_code Int
	stdout String
	diagnostics List[JsonDiag]
	reason String?
	listed Bool?
	repeat Int?
}

// One bench of `ms bench --json`; `stats` holds nanoseconds per operation and the
// runtime's work per operation.
export type BenchEntry {
	index, duration_ns Int
	name, status String
	failure String?
	stats JsonValue?
}

// The document of `ms bench --json`.
export type BenchDocument {
	format Int
	source_root String
	benches List[BenchEntry]
	summary TestSummary
	completed Bool
	exit_code Int
	stdout String
	diagnostics List[JsonDiag]
	reason String?
	listed Bool?
	repeat Int?
}

// A parsed document to nest in another one; a document that does not parse is left out.
export fn nested(text &String) JsonValue? {
	if text.is_empty() { return null }

	parsed := parse(text)
	if parsed.is_error() { return null }

	return parsed.get()
}

// `value` as one line, for an object a line of text carries.
export fn render_compact[T Data](value &T) String {
	return json_compact(value).get()
}

export fn diagnostics_document(
	diagnostics &List[JsonDiag], text &JsonText? = null
) DiagnosticsDocument {
	return DiagnosticsDocument(1, diagnostics.clone(), text.clone())
}

// The members of a document in the order C writes them. A typed record writes its
// fields in declaration order and a required field cannot follow an optional one, so
// `reason`, which C writes before the members after it, cannot sit where C puts it.
// `ms build --json` ends with `stdout` and `diagnostics`; `ms run --json` with `stderr`,
// `reason` and `diagnostics`.
export fn render_build(document &BuildDocument) String {
	order := [
		"format", "command", "build_type", "source_root", "output", "completed",
		"exit_code", "reason", "artifacts", "stdout", "diagnostics"
	]
	return json_pretty_ordered(document, order).get()
}

export fn render_run(document &RunDocument) String {
	order := [
		"format", "source_root", "exit_code", "stdout", "stderr", "reason", "fault",
		"diagnostics"
	]
	return json_pretty_ordered(document, order).get()
}
