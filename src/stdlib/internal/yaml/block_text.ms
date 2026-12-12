// Block-level text handling for the YAML parser: block scalars, plain scalar
// continuation lines, multi-line flow text and node properties. Everything here works
// on lines and returns text, so the value-building parser stays small.

import (
	count_of from "@std/internal/c/int.ms",
	Context,
	Flow,
	StructureState,
	advance,
	blank_trim,
	blank_trim_end,
	blank_trim_start,
	blank_trim_start_view,
	blank_trim_view,
	col_of,
	invalid,
	source_column,
	source_line,
	yaml_invalid from "@std/internal/yaml/base.ms",
	anchor_name,
	byte_at_scalar,
	plain_may_start,
	string_tag,
	tag_token from "@std/internal/yaml/scalar.ms",
	boundary,
	document_marker,
	indent,
	indentation,
	scan_structure_part,
	structured_lead,
	uncomment from "@std/internal/yaml/scan.ms",
)

// Where a node's content sits: the parent's column and depth, the column the node's
// text starts at, whether a sequence may sit at the parent's own column, and the base
// block scalars measure their content from.
export type Slot {
	base, column Int
	depth UInt
	indentless Bool = false
	block_base Int? = null
}

// A node's anchor and tag, read ahead of its content, with the text that follows them.
export type NodeProps {
	remainder, anchor String
	as_string, tagged Bool
	lead, origin Int
	line UInt
}

// The chomping indicator (`+`, `-` or empty) and explicit indentation digit of a block
// scalar header.
type BlockHeader {
	mode Chomp
	explicit Int
}

// How a block scalar treats its final line breaks: the default keeps one, `-` strips
// them all, `+` keeps them all.
enum Chomp {
	Clip
	Strip
	Keep
}

fn bad_header(line UInt, column Int) Error {
	return yaml_invalid(line, column, "invalid block scalar header")
}

// Reads the indicators after the `|` or `>` of a block scalar header.
fn block_header(header &String, line UInt, column Int) BlockHeader! {
	var mode Chomp? = null
	var explicit = 0
	var offset UInt = 0

	for c in header.slice(1, header.length()).split("") {
		offset += 1

		if (c == "+" or c == "-") and mode == null {
			mode = if c == "+" { Chomp.Keep } else { Chomp.Strip }
		} else if "123456789".contains(c) and explicit == 0 {
			explicit = c.parse_int() or 0
		} else {
			return error(bad_header(line, column + col_of(offset)))
		}
	}

	return ok(BlockHeader(mode: mode or Chomp.Clip, explicit: explicit))
}

// Whether a line holds nothing after its leading spaces.
fn only_spaces(line &String) Bool {
	return line.slice(count_of(indent(line)), line.length()) == ""
}

// The content indentation of a block scalar with no indentation indicator: that of its
// first nonblank line, or of the most indented leading blank line when none is deeper
// than `base`.
fn detect_indent(context &Context, base Int) Int! {
	var blank_indent = base + 1
	var blank_line UInt = context.index
	var probe UInt = context.index

	while probe < context.lines.length() and only_spaces(context.lines[probe]) {
		spaces := indent(context.lines[probe])

		if spaces > blank_indent {
			blank_indent = spaces
			blank_line = probe
		}

		probe += 1
	}

	content := if probe < context.lines.length() {
		indent(context.lines[probe])
	} else {
		base
	}
	if content <= base { return ok(blank_indent) }
	if blank_indent > content {
		return error(yaml_invalid(
			line: source_line(context, blank_line), column: content + 1,
			reason: "leading empty line exceeds block scalar indentation"
		))
	}

	return ok(content)
}

// The content of each line of a block scalar, up to the first line less indented than
// `content_indent` or a document marker.
fn block_lines(var context &Context, content_indent Int) List[String]! {
	var parts List[String] = []

	while context.index < context.lines.length() {
		line := context.lines[context.index]
		spaces := indent(line)

		if line.slice(
			count_of(spaces), line.length()
		) != "" and spaces < content_indent {
			// A tab where the scalar's first line must be indented is no indentation.
			if parts.is_empty() and blank_trim(line) == "" {
				return error(invalid(context, "tabs cannot indent YAML"))
			}

			break
		}

		if spaces == 0 and document_marker(line) { break }

		parts.append(line.slice(count_of(content_indent), line.length()))
		context.index += 1
	}

	return ok(parts)
}

fn indented(line &String) Bool {
	return line.starts_with(" ") or line.starts_with("\t")
}

// What follows line `index` of a folded scalar: a space when the next line continues
// the paragraph, nothing across blank lines, and a line break around indented lines.
fn fold_separator(parts &List[String], index UInt) String {
	part := parts[index]
	if part == "" or indented(part) or index + 1 >= parts.length() { return "\n" }

	var next UInt = index + 1
	while next < parts.length() and parts[next] == "" { next += 1 }
	if next >= parts.length() or indented(parts[next]) { return "\n" }

	return if next == index + 1 { " " } else { "" }
}

// Joins the lines of a block scalar, folding for `>` scalars.
fn join_parts(context &Context, parts &List[String], folded Bool) String {
	var builder = ""
	var index UInt = 0

	while index < parts.length() {
		part := parts[index]
		builder += part

		var separator = if folded { fold_separator(parts, index) } else { "\n" }
		if (
			index + 1 == parts.length() and context.index == context.lines.length()
			and not context.final_break and blank_trim_view(part) != ""
		) {
			separator = ""
		}
		builder += separator
		index += 1
	}

	return builder
}

fn has_content(parts &List[String]) Bool {
	for part in parts {
		if part != "" { return true }
	}
	return false
}

// Applies the chomping indicator: `-` strips every final line break, `+` keeps them
// all, and the default keeps one.
fn chomp(text &String, mode Chomp, content Bool) String {
	if mode == Chomp.Keep { return text.clone() }

	// Count the final run of line feeds once: trimming one scalar at a time is
	// quadratic.
	pieces := text.split("\n")
	var trailing UInt = 0
	while (
		trailing < pieces.length()
		and pieces.get_or(pieces.length() - 1 - trailing, "x") == ""
	) {
		trailing += 1
	}
	if trailing == pieces.length() { trailing -= 1 }

	result := text.slice(0, text.length() - trailing)
	if mode != Chomp.Strip and content and text.ends_with("\n") {
		return result.concat("\n")
	}

	return result
}

// The text of the block scalar whose `|` or `>` header is `header`. A root block scalar
// may start at column zero; an indentation indicator still counts from column zero.
export fn block_string(
	var context &Context, header &String, base Int, header_line UInt, header_column Int
) String! {
	h := block_header(header, header_line, header_column)?
	var content_indent = base
	if h.explicit > 0 {
		content_indent = if base >= 0 { base + h.explicit } else { h.explicit }
	}
	if h.explicit == 0 { content_indent = detect_indent(context, base)? }

	parts := block_lines(context, content_indent)?
	text := join_parts(context, parts, header.starts_with(">"))
	return ok(chomp(text, h.mode, has_content(parts)))
}

// Whether a plain scalar may continue on a following line: false when the next
// non-blank line is already known to sit at or left of `base`.
fn may_continue(context &Context, base Int) Bool {
	var probe UInt = context.index

	while probe < context.lines.length() {
		if context.blank[probe] {
			probe += 1
			continue
		}

		return not (context.simple[probe] and context.ind[probe] <= base)
	}

	return false
}

// Checks that the continuation line `next`, at `context.index`, is not a collection.
fn check_continuation(context &Context, next &String) Void! {
	void indentation(context, next)?
	if boundary(next, colon: true) != null {
		return error(invalid(context, "unexpected indented collection"))
	}
}

// What joins a continuation line to the text before it: a space, or one line feed per
// blank line between them.
fn join_separator(blanks UInt) String {
	if blanks == 0 { return " " }
	return "\n".repeat(blanks)
}

// A plain scalar's text with the more-indented lines that continue it, joined by the
// folding rules. The caller has checked that a continuation is possible.
fn plain_continuation(var context &Context, remainder &String, base Int) String! {
	var joined = remainder.clone()
	var probe UInt = context.index
	var blanks UInt = 0

	while probe < context.lines.length() {
		line := context.lines[probe]

		if blank_trim_view(line) == "" {
			blanks += 1
			probe += 1
			continue
		}

		next := uncomment(line)
		if (
			blank_trim_view(next) == "" or indent(next) <= base or document_marker(next)
		) {
			break
		}

		context.index = probe
		check_continuation(context, next)?
		joined += join_separator(blanks)
		joined += blank_trim_view(next)
		blanks = 0
		probe += 1
		context.index = probe
		if not context.simple[probe - 1] and boundary(line, colon: false) != null {
			break
		}
	}

	return ok(joined)
}

// The text of a plain scalar that starts the line before `context.index`, with the
// lines that continue it. An inline comment ends a nonempty plain scalar, even when the
// next line would otherwise have continuation indentation. Simple lines contain no
// comments.
export fn plain_remainder(var context &Context, text &String, base Int) String! {
	remainder := blank_trim_end(text)
	ended := (
		not context.simple[context.index - 1]
		and boundary(context.lines[context.index - 1], colon: false) != null
	)
	if ended or not may_continue(context, base) { return ok(remainder) }

	return plain_continuation(context, remainder, base)
}

// Whether `text` is a single-line plain scalar with no structure to scan.
export fn plain_only(text &String) Bool {
	if text == "" or structured_lead(text.scalar_at(0, default: 0), blank: true) {
		return false
	}

	if text.contains(":") {
		if text.contains(": ") or text.contains(":\t") or text.contains(":\n") {
			return false
		}
		if text.ends_with(":") { return false }
	}

	return plain_may_start(blank_trim_view(text))
}

// Whether a continuation line of a node inside a collection is indented past that
// collection; the common `key: [` layout may still close the bracket at the parent's
// column.
fn check_flow_indent(context &Context, state &StructureState, parent Int) Void! {
	row := context.lines[context.index]
	if parent < 0 or blank_trim_view(row) == "" { return ok() }

	outside := state.quote == 0
	if outside and blank_trim_start_view(row).starts_with("#") { return ok() }

	lead := blank_trim_start_view(row).scalar_at(0, default: 0)
	closes := outside and (lead == 93 or lead == 125)
	if indent(row) <= parent and not closes {
		return error(
			invalid(
				context, "a continuation line must be indented past its parent"
			)
		)
	}
}

// Whether the text before `context.index` starts a quote, bracket, brace or anchor.
fn opens_structure(text &String) Bool {
	return (
		text.starts_with("[") or text.starts_with("{") or text.starts_with("\"")
		or text.starts_with("'") or text.starts_with("&")
	)
}

// Appends the line at `context.index` to the joined flow text, cutting a comment out
// and recording where it ended plain text.
fn join_line(
	var context &Context, var joined &String, var stops &List[UInt],
	var state &StructureState
) Void {
	next := "\n".concat(context.lines[context.index])
	scan := scan_structure_part(next, "#", state)
	marker := scan.marker

	if marker == null {
		joined += next
	} else {
		cut := byte_at_scalar(next, marker)
		stops.append(joined.length() + cut)
		joined += next.view(0, cut)
	}

	context.index += 1
}

// Joins the physical lines of a quoted or flow value that `text`, the rest of the line
// before `context.index`, opens, cutting comments out and recording where they ended
// plain text. `parent` is the column continuation lines must pass, or -1. The cursor
// starts at the text's first byte.
export fn flow_source(
	var context &Context, text &String, props &NodeProps, parent Int
) Flow! {
	var joined = text.clone()
	var stops List[UInt] = []
	var state = StructureState()

	if opens_structure(text) {
		if boundary(context.lines[context.index - 1], colon: false) != null {
			stops.append(joined.length())
		}
		scan_structure_part(joined, "", state)
	}

	while (
		(state.quote != 0 or state.depth != 0)
		and context.index < context.lines.length()
	) {
		if document_marker(context.lines[context.index]) {
			return error(invalid(context, "unexpected document marker in flow node"))
		}

		check_flow_indent(context, state, parent)?
		join_line(context, joined, stops, state)
	}

	return ok(Flow(
		text: joined,
		pos: 0,
		line: props.line,
		column: props.origin,
		delimited: false,
		stops: stops,
		force_string: props.as_string and not (
			text.starts_with("[") or text.starts_with("{")
		),
	))
}

// Reads the anchor and tag before a node's content, in either order. `column` is where
// `text`, the rest of the line before `context.index`, starts.
export fn node_props(context &Context, text &String, column Int) NodeProps! {
	line := source_line(context, context.index - 1)
	origin := source_column(context, context.index - 1, column)
	var remainder = blank_trim_start(text)
	var props = NodeProps(
		remainder: "", anchor: "", as_string: false, tagged: false,
		lead: remainder.scalar_at(0, default: 0), line: line, origin: origin
	)

	while props.lead == 38 or props.lead == 33 {
		var flow = Flow(
			text: remainder.clone(), pos: 0, line: line, column: props.origin,
			delimited: false
		)

		if props.lead == 38 {
			advance(flow)
			props.anchor = anchor_name(flow)?
		} else {
			tag := tag_token(flow, context.tag_handles)?
			props.as_string = props.as_string or string_tag(tag)
			props.tagged = true
		}

		previous := remainder.scalar_length()
		remainder = blank_trim_start(remainder.view(flow.pos, remainder.length()))
		props.origin += col_of(previous) - col_of(remainder.scalar_length())
		props.lead = remainder.scalar_at(0, default: 0)
		if props.lead == 42 {
			return error(yaml_invalid(
				line: line, column: props.origin,
				reason: "an alias cannot have node properties"
			))
		}
	}

	props.remainder = remainder
	return ok(props)
}
