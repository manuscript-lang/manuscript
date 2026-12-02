// The format-1 JSON documents the commands print, as typed records that `render`
// encodes with the standard-library encoder.
import (
	Data from "@std/core.ms",
	JsonValue, StringifyOptions, parse, stringify from "@std/data/json.ms",
)

// A place in a source file.
export type JsonPos {
	file String
	line, column, offset Int
}

// The edit a diagnostic offers.
export type JsonFix {
	position, end JsonPos
	replacement String
}

// One diagnostic of a `check` or `lint` document.
export type JsonDiag {
	code, phase, message String
	position JsonPos
	subcode String?
	end JsonPos?
	fix JsonFix?
}

// The text a command would have printed, for `--json` results that carry both.
export type JsonText {
	stdout, stderr String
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

// One code of `ms help --json <code>`.
export type ExplainEntry {
	code, family, repair String
	severity String?
}

// The document of `ms help --json <code>...`.
export type ExplainDocument {
	format Int
	codes List[ExplainEntry]
}

// One library match of `ms search --json`.
export type SearchMatch {
	name, kind, definition, origin String
	type String?
	doc, effects String?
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
	repeat, format Int
	source_root String
	tests List[TestEntry]
	summary TestSummary
	completed Bool
	exit_code Int
	stdout String
	diagnostics List[JsonDiag]
}

// A parsed document to nest in another one; a document that does not parse is left out.
export fn nested(text String) JsonValue? {
	if text.is_empty() { return null }

	parsed := parse(text)
	if parsed.is_error() { return null }

	return parsed.get()
}

// `value` as indented JSON, the layout every command document uses.
export fn render[T Data](value T) String {
	return stringify(value, StringifyOptions(indent: 2)).get()
}

// `value` as one line, for an object a line of text carries.
export fn render_compact[T Data](value T) String {
	return stringify(value).get()
}

export fn diagnostics_document(
	diagnostics List[JsonDiag],
	text JsonText? = null,
) DiagnosticsDocument {
	return DiagnosticsDocument(1, diagnostics.clone(), text.clone())
}
