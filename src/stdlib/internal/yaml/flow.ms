import (
	YamlValue from "@std/data/yaml.ms",

	NodeProps, Slot, block_string, flow_source, node_props, plain_only,
	plain_remainder from "@std/internal/yaml/block_text.ms",
	ExplicitPart, MappingHead, block_lead, chain_open, compact_open, explicit_at,
	explicit_key_part, explicit_rewrite, explicit_value_part, key_head, mapping_head,
	nested_indent, sequence_head from "@std/internal/yaml/heads.ms",
	Parser, anchor_name, define_anchor, explicit_start, key_text, merge_into,
	plain_kind, plain_leaf, quoted, scalar_value, string_tag,
	tag_token from "@std/internal/yaml/scalar.ms",
	Flow, advance, blank_before, blank_trim_end, blank_trim_start, blank_trim_view,
	charge, col_of, collection_key, count, cur, flow_invalid, flow_position, flow_space,
	invalid, skip, source_column, source_line, step,
	structured_lead from "@std/internal/yaml/scan.ms",
)

// The flow-style YAML parser: `[...]` sequences, `{...}` mappings, quoted scalars and
// aliases, generic over the value type it builds. Nested collections use an explicit
// stack, so the depth limit, not the call stack, bounds nesting.

// What a flow frame stands for: the request itself, or an open container.
enum FrameKind {
	Root
	Sequence
	Mapping
}

// Where a flow read stands: `Begin` starts a value inside the innermost container,
// `Hand` hands it a finished value, and `Open` reads what follows the opening bracket
// or a comma.
enum FlowPhase {
	Begin
	Hand
	Open
}

// A flow container suspended while its child is read.
type FlowFrame {
	kind FrameKind = FrameKind.Root
	level UInt = 0
	anchors List[String] = []
	items List[YamlValue] = []
	entries Map[String, YamlValue] = Map[String, YamlValue]()
	explicit Set[String] = Set[String]()
	name String = ""
	quoted_key, single Bool = false
}

// The state of a flow value read without recursion. `frames` holds the open containers,
// innermost last, under a root frame. A mapping opened by `key: value` inside a
// sequence is `single` and holds that one entry.
type FlowRun {
	frames List[FlowFrame]
	child_key Bool
	empty_key, explicit_pair Bool = false
	leaf_start UInt = 0
	phase FlowPhase = FlowPhase.Begin
}

// What reading past a finished value leaves: the value to hand on, and whether the
// innermost container is complete with its closing bracket at the cursor.
type FlowNext {
	done YamlValue
	closing Bool
}

// The tag, anchors and position of a flow node, read before its content.
type FlowProps {
	as_string, is_key Bool
	written List[String]
	depth UInt
}

fn innermost(run &FlowRun) UInt {
	return run.frames.length() - 1
}

// The text of the key of a one-entry mapping inside a flow sequence. An implicit key
// must stay on one line from offset `from` to the cursor.
fn pair_key_text(p &Parser, flow &Flow, key &YamlValue, from UInt, empty Bool) String! {
	if flow.text.view(from, flow.pos).contains("\n") {
		return error(
			flow_invalid(
				flow, "an implicit mapping key must stay on one line"
			)
		)
	}
	if empty { return ok("") }

	scalar := key_text(key)
	if scalar == null {
		return error(collection_key(flow_position(flow, flow.pos).line))
	}

	return ok(scalar)
}

// A one-entry mapping from `key` to null.
fn null_pair(p &Parser, key &String) YamlValue {
	var only = Map[String, YamlValue]()
	only.add(key.clone(), YamlValue.Null)
	return YamlValue.ObjectValue(only)
}

// The value of the alias at the cursor, which sits on `*`.
fn flow_alias(var p &Parser, var flow &Flow) YamlValue! {
	advance(flow)

	name := anchor_name(flow)?
	size := p.ctx.sizes.get(name)
	if size != null { charge(p.ctx, size)? }

	value := p.anchors.get(name)
	if value != null { return ok(value.clone()) }

	return error(flow_invalid(flow, "unknown or recursive alias"))
}

// A scalar, alias or quoted string at the cursor, whose first code is `c`.
fn flow_leaf(var p &Parser, var flow &Flow, c Int, key, pair Bool) YamlValue! {
	if c == 42 { return flow_alias(p, flow) }
	if c == 34 or c == 39 { return ok(YamlValue.StringValue(quoted(flow)?)) }
	if c == 35 {
		return error(flow_invalid(flow, "a comment needs whitespace before its hash"))
	}

	text := plain_leaf(flow, key, pair)?
	if key or flow.force_string { return ok(YamlValue.StringValue(text)) }

	return ok(scalar_value(plain_kind(text), text))
}

fn refund_property(var p &Parser, props &FlowProps) Void {
	if not props.is_key { p.ctx.values -= 1 }
}

// Reads one tag, anchor or `?` marker before a flow node and reports whether to look
// for more.
fn flow_property(
	var p &Parser, var flow &Flow, var run &FlowRun, var props &FlowProps
) Bool! {
	if cur(flow) == 33 {
		tag := tag_token(flow, p.ctx.tag_handles)?
		props.as_string = props.as_string or string_tag(tag)
		refund_property(p, props)
		return ok(true)
	}

	// `? key` inside a sequence opens a one-entry mapping with that key.
	if (
		run.frames[innermost(run)].kind == FrameKind.Sequence and not props.is_key
		and not run.explicit_pair and explicit_start(flow)
	) {
		advance(flow)
		run.explicit_pair = true
		return ok(true)
	}

	if cur(flow) != 38 { return ok(false) }

	advance(flow)

	anchor := anchor_name(flow)?
	refund_property(p, props)
	props.written.append(anchor)
	return ok(true)
}

// Reads the tags, anchors and `? ` markers before a flow node at `depth`.
fn flow_props(var p &Parser, var flow &Flow, var run &FlowRun, depth UInt) FlowProps! {
	var props = FlowProps(
		as_string: flow.force_string, is_key: run.child_key, written: [], depth: depth
	)
	flow.force_string = false
	run.child_key = false

	while true {
		flow_space(flow)
		if not props.is_key { count(p.ctx, depth)? }
		if not flow_property(p, flow, run, props)? { break }
	}

	return ok(props)
}

// Opens the flow container `c` (`[` or `{`) with the anchors written before it.
fn flow_open(var flow &Flow, var run &FlowRun, c Int, props FlowProps) Void! {
	flow.delimited = true
	if props.is_key or run.explicit_pair {
		return error(collection_key(flow_position(flow, flow.pos).line))
	}

	advance(flow)
	flow_space(flow)
	run.frames.append(FlowFrame(
		kind: if c == 91 { FrameKind.Sequence } else { FrameKind.Mapping },
		level: props.depth, anchors: props.written
	))
	run.phase = FlowPhase.Open
}

// Reads a scalar, alias or quoted string after its properties.
fn flow_scalar(
	var p &Parser, var flow &Flow, var run &FlowRun, c Int, props &FlowProps
) YamlValue! {
	flow.force_string = props.as_string
	run.leaf_start = flow.pos

	pair := run.frames[innermost(run)].kind == FrameKind.Sequence
	leaf := flow_leaf(p, flow, c, props.is_key, pair)?
	run.empty_key = c == 58 or (run.explicit_pair and (c == 44 or c == 93))
	flow.force_string = false
	for anchor in props.written.reversed() { define_anchor(p, anchor, leaf) }
	run.phase = FlowPhase.Hand
	return ok(leaf)
}

// Begins a value inside the innermost container: reads its properties, then opens a
// container or reads a leaf. A container returns null as a placeholder.
fn flow_begin(var p &Parser, var flow &Flow, var run &FlowRun) YamlValue! {
	t := innermost(run)
	level := run.frames[t].level
	depth := if run.frames[t].kind == FrameKind.Root { level } else { level + 1 }
	props := flow_props(p, flow, run, depth)?
	c := cur(flow)
	if c == 42 and not props.written.is_empty() {
		return error(flow_invalid(flow, "an alias cannot have an anchor"))
	}

	if c == 91 or c == 123 {
		flow_open(flow, run, c, props)?
		return ok(YamlValue.Null)
	}

	return flow_scalar(p, flow, run, c, props)
}

// The error for a failed `<<` merge, pointed at the end of the merged value rather than
// a later closing line when a plain value consumed trailing separation.
fn merge_failure(flow &Flow, cause Error) Error {
	if cause.kind != "EBADMSG" { return cause }

	reason := cause.details.get_or("reason", "")
	return flow_invalid(flow, reason, cursor: flow.pos - blank_before(flow))
}

// Stores a finished mapping value under the innermost frame's key.
fn flow_entry(p &Parser, flow &Flow, var run &FlowRun, value &YamlValue) Void! {
	t := innermost(run)
	name := run.frames[t].name.clone()
	if run.frames[t].explicit.contains(name) {
		return error(flow_invalid(flow, "duplicate mapping key"))
	}

	run.frames[t].explicit.add(name.clone())

	if name == "<<" and not run.frames[t].quoted_key {
		merged := merge_into(
			flow.line, col_of(flow.pos) + 1, run.frames[t].entries, value
		)
		if merged.is_error() { return error(merge_failure(flow, merged.into_err())) }
	} else {
		run.frames[t].entries.add(name, value.clone())
	}
}

// Consumes the comma after an entry, if there is one, and reports whether the closing
// bracket `closer` is at the cursor instead.
fn separator(var flow &Flow, var run &FlowRun, closer Int, reason &String) Bool! {
	if cur(flow) == closer { return ok(true) }
	if step(flow) != 44 { return error(flow_invalid(flow, reason)) }

	flow_space(flow)
	run.phase = FlowPhase.Open
	return ok(false)
}

// Hands a finished `key: value` or `? key` pair inside a sequence on: an explicit key
// with no colon maps to null, and `key:` opens a one-entry mapping for its value.
fn flow_pair(
	var p &Parser, var flow &Flow, var run &FlowRun, key &YamlValue, colon Bool
) Void! {
	t := innermost(run)
	level := run.frames[t].level
	from := if run.explicit_pair { flow.pos } else { run.leaf_start }

	// An explicit `?` key may span lines; an implicit one may not.
	name := pair_key_text(p, flow, key, from: from, empty: run.empty_key)?
	run.empty_key = false
	run.explicit_pair = false
	count(p.ctx, level + 1)?

	// `? key` with no colon maps the key to null.
	if not colon {
		run.frames[t].items.append(null_pair(p, name))
		if cur(flow) != 93 {
			void separator(flow, run, 93, "expected sequence comma")?
		}
		run.phase = FlowPhase.Open
		return ok()
	}

	advance(flow)
	flow_space(flow)
	run.frames.append(
		FlowFrame(
			kind: FrameKind.Mapping, level: level + 1, name: name, single: true
		)
	)
	run.phase = FlowPhase.Begin
}

// Hands a finished value to the sequence at the top of the stack.
fn sequence_after(
	var p &Parser, var flow &Flow, var run &FlowRun, done YamlValue
) FlowNext! {
	flow_space(flow)

	colon := cur(flow) == 58

	if colon or run.explicit_pair {
		flow_pair(p, flow, run, done, colon)?
		return ok(FlowNext(done: YamlValue.Null, closing: false))
	}

	run.frames[innermost(run)].items.append(done)

	closing := separator(flow, run, 93, "expected sequence comma")?
	return ok(FlowNext(done: YamlValue.Null, closing: closing))
}

// Hands a finished value to the mapping at the top of the stack.
fn mapping_after(
	var p &Parser, var flow &Flow, var run &FlowRun, done YamlValue
) FlowNext! {
	flow_entry(p, flow, run, done)?

	if run.frames[innermost(run)].single {
		frame := run.frames.pop() or FlowFrame()
		return ok(FlowNext(done: frame_value(frame), closing: false))
	}

	flow_space(flow)

	closing := separator(flow, run, 125, "expected mapping comma")?
	return ok(FlowNext(done: YamlValue.Null, closing: closing))
}

// Reads what follows the opening bracket or a comma of a sequence.
fn sequence_next(flow &Flow, var run &FlowRun) Bool! {
	c := cur(flow)
	if c == 93 { return ok(true) }
	if c == 0 or c == 44 {
		return error(flow_invalid(flow, "expected flow sequence value"))
	}

	run.phase = FlowPhase.Begin
	return ok(false)
}

// A `?` key with nothing after it before a delimiter is an empty key with a null value.
fn flow_empty_key(var p &Parser, var flow &Flow, var run &FlowRun) Bool! {
	if not explicit_start(flow) { return ok(false) }

	advance(flow)
	flow_space(flow)
	if cur(flow) != 44 and cur(flow) != 125 { return ok(false) }

	t := innermost(run)
	run.frames[t].name = ""
	run.frames[t].quoted_key = false
	count(p.ctx, run.frames[t].level + 1)?
	run.phase = FlowPhase.Hand
	return ok(true)
}

// The text of the mapping key at the cursor, which must be a scalar.
fn flow_key_name(var p &Parser, var flow &Flow, level UInt) String! {
	start := flow.pos
	key := flow_value(p, flow, level, true)?
	name := key_text(key)
	if name == null { return error(collection_key(flow_position(flow, start).line)) }

	return ok(name)
}

// Reads a mapping key and its colon. A key with no colon, as in `{a, b: 1}`, maps to
// null.
fn mapping_key(var p &Parser, var flow &Flow, var run &FlowRun) Void! {
	t := innermost(run)
	level := run.frames[t].level
	run.frames[t].quoted_key = cur(flow) == 34 or cur(flow) == 39
	run.frames[t].name = flow_key_name(p, flow, level)?
	flow_space(flow)

	if cur(flow) == 44 or cur(flow) == 125 {
		count(p.ctx, level + 1)?
		run.phase = FlowPhase.Hand
		return ok()
	}

	if step(flow) != 58 { return error(flow_invalid(flow, "expected mapping colon")) }

	run.phase = FlowPhase.Begin
}

// Reads what follows the opening bracket or a comma of a mapping: a key and its colon.
fn mapping_next(var p &Parser, var flow &Flow, var run &FlowRun) Bool! {
	c := cur(flow)
	if c == 125 { return ok(true) }
	if c == 0 { return error(flow_invalid(flow, "unterminated flow mapping")) }
	if c == 44 { return error(flow_invalid(flow, "expected flow mapping key")) }

	// `? key` is an explicit entry, and a bare `?` before a delimiter is empty.
	if not flow_empty_key(p, flow, run)? { mapping_key(p, flow, run)? }
	return ok(false)
}

// The sequence or mapping a closed frame holds.
fn frame_value(frame FlowFrame) YamlValue {
	if frame.kind == FrameKind.Sequence { return YamlValue.ArrayValue(frame.items) }
	return YamlValue.ObjectValue(frame.entries)
}

// Completes the innermost container, whose closing bracket is at the cursor, and
// returns its value.
fn flow_close(var p &Parser, var flow &Flow, var run &FlowRun) YamlValue {
	advance(flow)

	frame := run.frames.pop() or FlowFrame()
	anchors := frame.anchors.clone()
	done := frame_value(frame)
	for anchor in anchors.reversed() { define_anchor(p, anchor, done) }
	run.empty_key = false
	run.phase = FlowPhase.Hand
	return done
}

// Reads what follows the opening bracket or a comma of the innermost container, and
// reports whether its closing bracket is at the cursor.
fn flow_next(var p &Parser, var flow &Flow, var run &FlowRun) Bool! {
	if run.frames[innermost(run)].kind == FrameKind.Sequence {
		return sequence_next(flow, run)
	}
	return mapping_next(p, flow, run)
}

// Hands a finished value to the innermost container.
fn flow_after(
	var p &Parser, var flow &Flow, var run &FlowRun, done YamlValue
) FlowNext! {
	if run.frames[innermost(run)].kind == FrameKind.Sequence {
		return sequence_after(p, flow, run, done)
	}
	return mapping_after(p, flow, run, done)
}

// Parses a flow value at `depth`; with `key`, a mapping key, which cannot be a
// container.
fn flow_value(var p &Parser, var flow &Flow, depth UInt, key Bool) YamlValue! {
	var run = FlowRun(frames: [FlowFrame(level: depth)], child_key: key)
	var done = YamlValue.Null

	while true {
		if run.phase == FlowPhase.Begin {
			done = flow_begin(p, flow, run)?
			continue
		}

		var closing = false

		if run.phase == FlowPhase.Open {
			closing = flow_next(p, flow, run)?
		} else {
			if run.frames.length() == 1 { return ok(done) }

			next := flow_after(p, flow, run, done)?
			done = next.done
			closing = next.closing
		}

		if closing { done = flow_close(p, flow, run) }
	}
}

// A single-line or flow value. A plain scalar needs no character scan: only its trimmed
// text and a count.
fn inline_value(
	var p &Parser, text &String, depth UInt, props &NodeProps, parent Int
) YamlValue! {
	if plain_only(text) {
		count(p.ctx, depth)?

		trimmed := blank_trim_view(text).clone()
		if props.as_string { return ok(YamlValue.StringValue(trimmed)) }

		return ok(scalar_value(plain_kind(trimmed), trimmed))
	}

	var flow = flow_source(p.ctx, text, props, parent)?
	result := flow_value(p, flow, depth, false)?
	flow_space(flow)
	if cur(flow) != 0 { return error(flow_invalid(flow, "unexpected trailing text")) }

	return ok(result)
}

// The value of a node with no content on its own line: the block nested under it, or
// null (an empty string for a `!!str` node).
fn nested_node(var p &Parser, props &NodeProps, slot &Slot) YamlValue! {
	next := nested_indent(p.ctx, props, slot)?
	if next >= 0 {
		return block(
			p, next, slot.depth, scalar_base: slot.block_base or slot.base,
			mapping_value: slot.indentless
		)
	}

	count(p.ctx, slot.depth)?
	return ok(if props.as_string { YamlValue.StringValue("") } else { YamlValue.Null })
}

// The value of the node after its properties: a block scalar, an inline value or a
// nested block. Standalone plain scalars may continue at their header column, but block
// scalars measure content from their containing collection (column zero at the root).
fn node_content(var p &Parser, props &NodeProps, slot &Slot) YamlValue! {
	if props.lead == 124 or props.lead == 62 {
		count(p.ctx, slot.depth)?

		text := block_string(
			p.ctx, blank_trim_end(props.remainder), slot.block_base or slot.base,
			props.line, props.origin
		)?
		return ok(YamlValue.StringValue(text))
	}

	if props.remainder == "" { return nested_node(p, props, slot) }

	var text = props.remainder.clone()
	if not structured_lead(props.lead) {
		text = plain_remainder(p.ctx, text, slot.base)?
	}
	return inline_value(p, text, slot.depth, props, slot.base)
}

fn block_value(var p &Parser, text &String, slot &Slot) YamlValue! {
	props := node_props(p.ctx, text, slot.column)?
	result := node_content(p, props, slot)?
	if props.anchor != "" { define_anchor(p, props.anchor, result) }
	return ok(result)
}

// Reads the `- ` entries at column `base` into `values`.
fn sequence_items(
	var p &Parser, var values &List[YamlValue], base Int, depth UInt
) Void! {
	while p.ctx.index < p.ctx.lines.length() {
		head := sequence_head(p.ctx, base)?
		if head == null { break }

		if not head.chain.is_empty() {
			values.append(nested_sequences(p, head.chain, depth)?)
		} else if head.compact {
			column := compact_open(p.ctx, head, base)
			values.append(block(p, column, depth + 1, scalar_base: base)?)
		} else {
			p.ctx.index += 1

			slot := Slot(base: base, depth: depth + 1, column: head.column)
			values.append(block_value(p, head.item, slot)?)
		}
	}
}

// The value of a run of compact sequence indicators (`- - x`): one nested sequence per
// indicator, each holding the one inside it first.
fn nested_sequences(var p &Parser, chain &List[UInt], depth UInt) YamlValue! {
	chain_open(p.ctx, chain, depth)?

	var level = chain.length()
	var inner List[YamlValue] = []
	sequence_items(p, inner, col_of(chain[level - 1]), depth + level)?

	var value = YamlValue.ArrayValue(inner)
	level -= 1

	while level >= 1 {
		var nested List[YamlValue] = [value]
		sequence_items(p, nested, col_of(chain[level - 1]), depth + level)?
		value = YamlValue.ArrayValue(nested)
		level -= 1
	}

	return ok(value)
}

// The name an explicit `? key` line gives its entry: the scalar text, or empty when the
// key is absent. The key must be a scalar.
fn explicit_name(var p &Parser, key &ExplicitPart, base Int, depth UInt) String! {
	p.ctx.index += 1

	slot := Slot(base: base, depth: depth + 1, column: key.column)
	node := block_value(p, key.text, slot)?
	scalar := key_text(node)
	if scalar == null {
		return error(collection_key(source_line(p.ctx, p.ctx.index - 1)))
	}

	skip(p.ctx)
	if key.text != "" or not (YamlValue.Null == node) { return ok(scalar) }

	return ok("")
}

// The value of an explicit `: value` line, or null when the line is not there.
fn explicit_value(var p &Parser, base Int, depth UInt) YamlValue! {
	part := explicit_value_part(p.ctx, base)
	if part == null { return ok(YamlValue.Null) }

	// A collection may start on the indicator's line, as in `: - one`.
	if part.collection {
		content := explicit_rewrite(p.ctx, part)
		return block(p, content, depth + 1, scalar_base: base)
	}

	p.ctx.index += 1

	slot := Slot(base: base, depth: depth + 1, column: part.column, indentless: true)
	return block_value(p, part.text, slot)
}

// One `? key` and `: value` pair of a block mapping, either part optional. The key must
// be a scalar; a missing value is null and a missing key is the empty string.
fn explicit_entry(
	var p &Parser, var values &Map[String, YamlValue], var seen &Set[String], base Int,
	depth UInt
) Void! {
	var name = ""
	key := explicit_key_part(p.ctx)?
	if key != null { name = explicit_name(p, key, base, depth)? }

	value := explicit_value(p, base, depth)?
	if seen.contains(name) { return error(invalid(p.ctx, "duplicate mapping key")) }

	seen.add(name.clone())
	values.add(name, value)
}

// The scalar an alias key stands for.
fn alias_key(p &Parser, name &String) String! {
	aliased := p.anchors.get(name)
	if aliased == null { return error(invalid(p.ctx, "unknown anchor")) }

	text := key_text(aliased)
	if text == null { return error(collection_key(source_line(p.ctx, p.ctx.index))) }

	return ok(text)
}

// Reads one `key: value` line of a block mapping into `values`.
fn mapping_entry(
	var p &Parser, var values &Map[String, YamlValue], var seen &Set[String],
	head &MappingHead, depth UInt
) Void! {
	key := key_head(p.ctx, head)?
	quoted := key.quoted
	anchor := key.anchor.clone()
	name := if key.alias { alias_key(p, key.name)? } else { key.name }
	if seen.contains(name) { return error(invalid(p.ctx, "duplicate mapping key")) }

	seen.add(name.clone())
	if anchor != "" { define_anchor(p, anchor, YamlValue.StringValue(name.clone())) }

	key_line := source_line(p.ctx, p.ctx.index)
	key_column := source_column(p.ctx, p.ctx.index, head.indent + 1)
	p.ctx.index += 1

	slot := Slot(
		base: head.indent, depth: depth + 1, column: head.column, indentless: true
	)
	value := block_value(p, head.text, slot)?
	if name == "<<" and not quoted {
		return merge_into(key_line, key_column, values, value)
	}

	values.add(name, value)
}

// Reads a block mapping whose entries sit at column `base`.
fn mapping(var p &Parser, base Int, depth UInt) YamlValue! {
	count(p.ctx, depth)?

	var values = Map[String, YamlValue]()
	var seen = Set[String]()

	while p.ctx.index < p.ctx.lines.length() {
		skip(p.ctx)
		if p.ctx.index >= p.ctx.lines.length() { break }

		if explicit_at(p.ctx, base) {
			explicit_entry(p, values, seen, base, depth)?
			continue
		}

		head := mapping_head(p.ctx, base)?
		if head == null { break }

		mapping_entry(p, values, seen, head, depth)?
	}

	return ok(YamlValue.ObjectValue(values))
}

// Reads the block node at `context.index`, indented `base`. A scalar on its own line
// may continue at the same indentation, and measures block scalar content from
// `scalar_base`.
export fn block(
	var p &Parser, base Int, depth UInt, scalar_base Int, mapping_value Bool = false
) YamlValue! {
	skip(p.ctx)

	lead := block_lead(p.ctx)?

	if lead.sequence {
		count(p.ctx, depth)?

		var values List[YamlValue] = []
		sequence_items(p, values, base, depth)?
		return ok(YamlValue.ArrayValue(values))
	}

	if lead.colon { return mapping(p, base, depth) }

	var first = lead.first.clone()
	if first == "" { first = blank_trim_start(p.ctx.lines[p.ctx.index]) }
	p.ctx.index += 1

	slot := Slot(
		base: base - 1, depth: depth, column: base + 1, indentless: mapping_value,
		block_base: scalar_base
	)
	return block_value(p, first, slot)
}
