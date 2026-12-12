// The flow-style YAML parser: `[...]` sequences, `{...}` mappings, quoted scalars and
// aliases, generic over the value type it builds. Nested collections use an explicit
// stack, so the depth limit, not the call stack, bounds nesting.

import (
	Flow,
	advance,
	blank_before,
	charge,
	col_of,
	collection_key,
	count,
	cur,
	flow_invalid,
	flow_position,
	flow_space,
	step from "@std/internal/yaml/base.ms",
	Build, Parser, define_anchor, merge_into from "@std/internal/yaml/build.ms",
	anchor_name,
	explicit_start,
	plain_kind,
	plain_leaf,
	quoted,
	string_tag,
	tag_token from "@std/internal/yaml/scalar.ms",
)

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
type FlowFrame[V] {
	kind FrameKind = FrameKind.Root
	level UInt = 0
	anchors List[String] = []
	items List[V] = []
	entries Map[String, V] = Map[String, V]()
	explicit Set[String] = Set[String]()
	name String = ""
	quoted_key, single Bool = false
}

// The state of a flow value read without recursion. `frames` holds the open containers,
// innermost last, under a root frame. A mapping opened by `key: value` inside a
// sequence is `single` and holds that one entry.
type FlowRun[V] {
	frames List[FlowFrame[V]]
	child_key Bool
	empty_key, explicit_pair Bool = false
	leaf_start UInt = 0
	phase FlowPhase = FlowPhase.Begin
}

// What reading past a finished value leaves: the value to hand on, and whether the
// innermost container is complete with its closing bracket at the cursor.
type FlowNext[V] {
	done V
	closing Bool
}

// The tag, anchors and position of a flow node, read before its content.
type FlowProps {
	as_string, is_key Bool
	written List[String]
	depth UInt
}

fn innermost[V](run &FlowRun[V]) UInt {
	return run.frames.length() - 1
}

// The text of the key of a one-entry mapping inside a flow sequence. An implicit key
// must stay on one line from offset `from` to the cursor.
fn pair_key_text[V Clonable, B Build[V]](
	p &Parser[V, B], flow &Flow, key &V, from UInt, empty Bool
) String! {
	if flow.text.view(from, flow.pos).contains("\n") {
		return error(
			flow_invalid(
				flow, "an implicit mapping key must stay on one line"
			)
		)
	}
	if empty { return ok("") }

	scalar := p.build.key_text(key)
	if scalar == null {
		return error(collection_key(flow_position(flow, flow.pos).line))
	}

	return ok(scalar)
}

// A one-entry mapping from `key` to null.
fn null_pair[V Clonable, B Build[V]](p &Parser[V, B], key &String) V {
	var only = Map[String, V]()
	only.add(key.clone(), p.build.null_value())
	return p.build.object(only)
}

// The value of the alias at the cursor, which sits on `*`.
fn flow_alias[V Clonable, B Build[V]](var p &Parser[V, B], var flow &Flow) V! {
	advance(flow)

	name := anchor_name(flow)?
	size := p.ctx.sizes.get(name)
	if size != null { charge(p.ctx, size)? }

	value := p.anchors.get(name)
	if value != null { return ok(value.clone()) }

	return error(flow_invalid(flow, "unknown or recursive alias"))
}

// A scalar, alias or quoted string at the cursor, whose first code is `c`.
fn flow_leaf[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, c Int, key, pair Bool
) V! {
	if c == 42 { return flow_alias(p, flow) }
	if c == 34 or c == 39 { return ok(p.build.text(quoted(flow)?)) }
	if c == 35 {
		return error(flow_invalid(flow, "a comment needs whitespace before its hash"))
	}

	text := plain_leaf(flow, key, pair)?
	if key or flow.force_string { return ok(p.build.text(text)) }

	return ok(p.build.scalar(plain_kind(text), text))
}

// Reads one tag, anchor or `?` marker before a flow node and reports whether to look
// for more.
fn flow_property[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V], var props &FlowProps
) Bool! {
	if cur(flow) == 33 {
		tag := tag_token(flow, p.ctx.tag_handles)?
		props.as_string = props.as_string or string_tag(tag)
		p.ctx.values -= 1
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
	p.ctx.values -= 1
	props.written.append(anchor)
	return ok(true)
}

// Reads the tags, anchors and `? ` markers before a flow node at `depth`.
fn flow_props[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V], depth UInt
) FlowProps! {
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
fn flow_open[V](var flow &Flow, var run &FlowRun[V], c Int, props FlowProps) Void! {
	flow.delimited = true
	if props.is_key or run.explicit_pair {
		return error(collection_key(flow_position(flow, flow.pos).line))
	}

	advance(flow)
	flow_space(flow)
	run.frames.append(
		FlowFrame[V](
			kind: if c == 91 { FrameKind.Sequence } else { FrameKind.Mapping },
			level: props.depth, anchors: props.written
		)
	)
	run.phase = FlowPhase.Open
}

// Reads a scalar, alias or quoted string after its properties.
fn flow_scalar[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V], c Int, props &FlowProps
) V! {
	flow.force_string = props.as_string
	run.leaf_start = flow.pos

	pair := run.frames[innermost(run)].kind == FrameKind.Sequence
	leaf := flow_leaf(p, flow, c, props.is_key, pair)?
	run.empty_key = c == 58 or (run.explicit_pair and (c == 44 or c == 93))
	flow.force_string = false
	for anchor in props.written.reversed() { define_anchor(p, anchor, leaf.clone()) }
	run.phase = FlowPhase.Hand
	return ok(leaf)
}

// Begins a value inside the innermost container: reads its properties, then opens a
// container or reads a leaf. A container returns null as a placeholder.
fn flow_begin[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V]
) V! {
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
		return ok(p.build.null_value())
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
fn flow_entry[V Clonable, B Build[V]](
	p &Parser[V, B], flow &Flow, var run &FlowRun[V], value &V
) Void! {
	t := innermost(run)
	name := run.frames[t].name.clone()
	if run.frames[t].explicit.contains(name) {
		return error(flow_invalid(flow, "duplicate mapping key"))
	}

	run.frames[t].explicit.add(name.clone())

	if name == "<<" and not run.frames[t].quoted_key {
		merged := merge_into(
			p, flow.line, col_of(flow.pos) + 1, run.frames[t].entries, value
		)
		if merged.is_error() { return error(merge_failure(flow, merged.into_err())) }
	} else {
		run.frames[t].entries.add(name, value.clone())
	}
}

// Consumes the comma after an entry, if there is one, and reports whether the closing
// bracket `closer` is at the cursor instead.
fn separator[V](var flow &Flow, var run &FlowRun[V], closer Int, reason &String) Bool! {
	if cur(flow) == closer { return ok(true) }
	if step(flow) != 44 { return error(flow_invalid(flow, reason)) }

	flow_space(flow)
	run.phase = FlowPhase.Open
	return ok(false)
}

// Hands a finished `key: value` or `? key` pair inside a sequence on: an explicit key
// with no colon maps to null, and `key:` opens a one-entry mapping for its value.
fn flow_pair[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V], key &V, colon Bool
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
		FlowFrame[V](
			kind: FrameKind.Mapping, level: level + 1, name: name, single: true
		)
	)
	run.phase = FlowPhase.Begin
}

// Hands a finished value to the sequence at the top of the stack.
fn sequence_after[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V], done V
) FlowNext[V]! {
	flow_space(flow)

	colon := cur(flow) == 58

	if colon or run.explicit_pair {
		flow_pair(p, flow, run, done, colon)?
		return ok(FlowNext[V](done: p.build.null_value(), closing: false))
	}

	run.frames[innermost(run)].items.append(done)

	closing := separator(flow, run, 93, "expected sequence comma")?
	return ok(FlowNext[V](done: p.build.null_value(), closing: closing))
}

// Hands a finished value to the mapping at the top of the stack.
fn mapping_after[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V], done V
) FlowNext[V]! {
	flow_entry(p, flow, run, done)?

	if run.frames[innermost(run)].single {
		frame := run.frames.pop() or FlowFrame[V]()
		return ok(FlowNext[V](done: p.build.object(frame.entries), closing: false))
	}

	flow_space(flow)

	closing := separator(flow, run, 125, "expected mapping comma")?
	return ok(FlowNext[V](done: p.build.null_value(), closing: closing))
}

// Reads what follows the opening bracket or a comma of a sequence.
fn sequence_next[V](flow &Flow, var run &FlowRun[V]) Bool! {
	c := cur(flow)
	if c == 93 { return ok(true) }
	if c == 0 or c == 44 {
		return error(flow_invalid(flow, "expected flow sequence value"))
	}

	run.phase = FlowPhase.Begin
	return ok(false)
}

// A `?` key with nothing after it before a delimiter is an empty key with a null value.
fn flow_empty_key[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V]
) Bool! {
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
fn flow_key_name[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, level UInt
) String! {
	start := flow.pos
	key := flow_value(p, flow, level, true)?
	name := p.build.key_text(key)
	if name == null { return error(collection_key(flow_position(flow, start).line)) }

	return ok(name)
}

// Reads a mapping key and its colon. A key with no colon, as in `{a, b: 1}`, maps to
// null.
fn mapping_key[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V]
) Void! {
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
fn mapping_next[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V]
) Bool! {
	c := cur(flow)
	if c == 125 { return ok(true) }
	if c == 0 { return error(flow_invalid(flow, "unterminated flow mapping")) }
	if c == 44 { return error(flow_invalid(flow, "expected flow mapping key")) }

	// `? key` is an explicit entry, and a bare `?` before a delimiter is empty.
	if not flow_empty_key(p, flow, run)? { mapping_key(p, flow, run)? }
	return ok(false)
}

// The sequence or mapping a closed frame holds.
fn frame_value[V Clonable, B Build[V]](p &Parser[V, B], frame FlowFrame[V]) V {
	if frame.kind == FrameKind.Sequence { return p.build.array(frame.items) }
	return p.build.object(frame.entries)
}

// Completes the innermost container, whose closing bracket is at the cursor, and
// returns its value.
fn flow_close[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V]
) V {
	advance(flow)

	frame := run.frames.pop() or FlowFrame[V]()
	anchors := frame.anchors.clone()
	done := frame_value(p, frame)
	for anchor in anchors.reversed() { define_anchor(p, anchor, done.clone()) }
	run.empty_key = false
	run.phase = FlowPhase.Hand
	return done
}

// Reads what follows the opening bracket or a comma of the innermost container, and
// reports whether its closing bracket is at the cursor.
fn flow_next[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V]
) Bool! {
	if run.frames[innermost(run)].kind == FrameKind.Sequence {
		return sequence_next(flow, run)
	}
	return mapping_next(p, flow, run)
}

// Hands a finished value to the innermost container.
fn flow_after[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, var run &FlowRun[V], done V
) FlowNext[V]! {
	if run.frames[innermost(run)].kind == FrameKind.Sequence {
		return sequence_after(p, flow, run, done)
	}
	return mapping_after(p, flow, run, done)
}

// Parses a flow value at `depth`; with `key`, a mapping key, which cannot be a
// container.
export fn flow_value[V Clonable, B Build[V]](
	var p &Parser[V, B], var flow &Flow, depth UInt, key Bool
) V! {
	var run = FlowRun[V](frames: [FlowFrame[V](level: depth)], child_key: key)
	var done = p.build.null_value()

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
