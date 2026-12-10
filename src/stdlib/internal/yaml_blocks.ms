// The block-style YAML parser: sequences, mappings, explicit keys and node content,
// generic over the value type it builds.

import (
	blank_trim_end,
	blank_trim_start,
	blank_trim_view,
	col_of,
	collection_key,
	count,
	cur,
	flow_invalid,
	flow_space,
	invalid,
	source_column,
	source_line from "@std/internal/yaml_base.ms",
	NodeProps,
	Slot,
	block_string,
	flow_source,
	node_props,
	plain_only,
	plain_remainder from "@std/internal/yaml_block_text.ms",
	Build, Parser, define_anchor, merge_into from "@std/internal/yaml_build.ms",
	flow_value from "@std/internal/yaml_flow.ms",
	ExplicitPart,
	MappingHead,
	block_lead,
	chain_open,
	compact_open,
	explicit_at,
	explicit_key_part,
	explicit_rewrite,
	explicit_value_part,
	key_head,
	mapping_head,
	nested_indent,
	sequence_head from "@std/internal/yaml_heads.ms",
	plain_kind from "@std/internal/yaml_scalar.ms",
	skip, structured_lead from "@std/internal/yaml_scan.ms",
)

// A single-line or flow value. A plain scalar needs no character scan: only its trimmed
// text and a count.
fn inline_value[V Clonable, B Build[V]](
	var p &Parser[V, B], text &String, depth UInt, props &NodeProps, parent Int
) V! {
	if plain_only(text) {
		count(p.ctx, depth)?

		trimmed := blank_trim_view(text).clone()
		if props.as_string { return ok(p.build.text(trimmed)) }

		return ok(p.build.scalar(plain_kind(trimmed), trimmed))
	}

	var flow = flow_source(p.ctx, text, props, parent)?
	result := flow_value(p, flow, depth, false)?
	flow_space(flow)
	if cur(flow) != 0 { return error(flow_invalid(flow, "unexpected trailing text")) }

	return ok(result)
}

// The value of a node with no content on its own line: the block nested under it, or
// null (an empty string for a `!!str` node).
fn nested_node[V Clonable, B Build[V]](
	var p &Parser[V, B], props &NodeProps, slot &Slot
) V! {
	next := nested_indent(p.ctx, props, slot)?
	if next >= 0 {
		return block(
			p, next, slot.depth, scalar_base: slot.block_base or slot.base,
			mapping_value: slot.indentless
		)
	}

	count(p.ctx, slot.depth)?
	return ok(if props.as_string { p.build.text("") } else { p.build.null_value() })
}

// The value of the node after its properties: a block scalar, an inline value or a
// nested block. Standalone plain scalars may continue at their header column, but block
// scalars measure content from their containing collection (column zero at the root).
fn node_content[V Clonable, B Build[V]](
	var p &Parser[V, B], props &NodeProps, slot &Slot
) V! {
	if props.lead == 124 or props.lead == 62 {
		count(p.ctx, slot.depth)?

		text := block_string(
			p.ctx, blank_trim_end(props.remainder), slot.block_base or slot.base,
			props.line, props.origin
		)?
		return ok(p.build.text(text))
	}

	if props.remainder == "" { return nested_node(p, props, slot) }

	var text = props.remainder.clone()
	if not structured_lead(props.lead) {
		text = plain_remainder(p.ctx, text, slot.base)?
	}
	return inline_value(p, text, slot.depth, props, slot.base)
}

fn block_value[V Clonable, B Build[V]](
	var p &Parser[V, B], text &String, slot &Slot
) V! {
	props := node_props(p.ctx, text, slot.column)?
	result := node_content(p, props, slot)?
	if props.anchor != "" { define_anchor(p, props.anchor, result.clone()) }
	return ok(result)
}

// Reads the `- ` entries at column `base` into `values`.
fn sequence_items[V Clonable, B Build[V]](
	var p &Parser[V, B], var values &List[V], base Int, depth UInt
) Void! {
	while p.ctx.index < p.ctx.lines.length() {
		head := sequence_head(p.ctx, base)?
		if not head.found { break }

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
fn nested_sequences[V Clonable, B Build[V]](
	var p &Parser[V, B], chain &List[UInt], depth UInt
) V! {
	chain_open(p.ctx, chain, depth)?

	var level = chain.length()
	var inner List[V] = []
	sequence_items(p, inner, col_of(chain[level - 1]), depth + level)?

	var value = p.build.array(inner)
	level -= 1

	while level >= 1 {
		var nested List[V] = [value]
		sequence_items(p, nested, col_of(chain[level - 1]), depth + level)?
		value = p.build.array(nested)
		level -= 1
	}

	return ok(value)
}

type ExplicitEntry[V] {
	name String
	value V
}

// The name an explicit `? key` line gives its entry: the scalar text, or empty when the
// key is absent. The key must be a scalar.
fn explicit_name[V Clonable, B Build[V]](
	var p &Parser[V, B], key &ExplicitPart, base Int, depth UInt
) String! {
	p.ctx.index += 1

	slot := Slot(base: base, depth: depth + 1, column: key.column)
	node := block_value(p, key.text, slot)?
	scalar := p.build.key_text(node)
	if scalar == null {
		return error(collection_key(source_line(p.ctx, p.ctx.index - 1)))
	}

	skip(p.ctx)
	if key.text != "" or not p.build.is_null(node) { return ok(scalar) }

	return ok("")
}

// The value of an explicit `: value` line, or null when the line is not there.
fn explicit_value[V Clonable, B Build[V]](
	var p &Parser[V, B], base Int, depth UInt
) V! {
	part := explicit_value_part(p.ctx, base)
	if not part.found { return ok(p.build.null_value()) }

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
fn explicit_entry[V Clonable, B Build[V]](
	var p &Parser[V, B], base Int, depth UInt
) ExplicitEntry[V]! {
	var name = ""
	key := explicit_key_part(p.ctx)?
	if key.found { name = explicit_name(p, key, base, depth)? }

	value := explicit_value(p, base, depth)?
	return ok(ExplicitEntry[V](name: name, value: value))
}

// The scalar an alias key stands for.
fn alias_key[V Clonable, B Build[V]](p &Parser[V, B], name &String) String! {
	aliased := p.anchors.get(name)
	if aliased == null { return error(invalid(p.ctx, "unknown anchor")) }

	text := p.build.key_text(aliased)
	if text == null { return error(collection_key(source_line(p.ctx, p.ctx.index))) }

	return ok(text)
}

// Reads one `key: value` line of a block mapping into `values`.
fn mapping_entry[V Clonable, B Build[V]](
	var p &Parser[V, B], var values &Map[String, V], var seen &Set[String],
	head &MappingHead, depth UInt
) Void! {
	key := key_head(p.ctx, head)?
	quoted := key.quoted
	anchor := key.anchor.clone()
	name := if key.alias { alias_key(p, key.name)? } else { key.name }
	if seen.contains(name) { return error(invalid(p.ctx, "duplicate mapping key")) }

	seen.add(name.clone())
	if anchor != "" { define_anchor(p, anchor, p.build.text(name.clone())) }

	key_line := source_line(p.ctx, p.ctx.index)
	key_column := source_column(p.ctx, p.ctx.index, head.indent + 1)
	p.ctx.index += 1

	slot := Slot(
		base: head.indent, depth: depth + 1, column: head.column, indentless: true
	)
	value := block_value(p, head.text, slot)?
	if name == "<<" and not quoted {
		return merge_into(p, key_line, key_column, values, value)
	}

	values.add(name, value)
}

// Reads a block mapping whose entries sit at column `base`.
fn mapping[V Clonable, B Build[V]](var p &Parser[V, B], base Int, depth UInt) V! {
	count(p.ctx, depth)?

	var values = Map[String, V]()
	var seen = Set[String]()

	while p.ctx.index < p.ctx.lines.length() {
		skip(p.ctx)
		if p.ctx.index >= p.ctx.lines.length() { break }

		if explicit_at(p.ctx, base) {
			entry := explicit_entry(p, base, depth)?
			if seen.contains(entry.name) {
				return error(invalid(p.ctx, "duplicate mapping key"))
			}

			seen.add(entry.name.clone())
			values.add(entry.name.clone(), entry.value.clone())
			continue
		}

		head := mapping_head(p.ctx, base)?
		if not head.found { break }

		mapping_entry(p, values, seen, head, depth)?
	}

	return ok(p.build.object(values))
}

// Reads the block node at `context.index`, indented `base`. A scalar on its own line
// may continue at the same indentation, and measures block scalar content from
// `scalar_base`.
export fn block[V Clonable, B Build[V]](
	var p &Parser[V, B], base Int, depth UInt, scalar_base Int,
	mapping_value Bool = false
) V! {
	skip(p.ctx)

	lead := block_lead(p.ctx)?

	if lead.sequence {
		count(p.ctx, depth)?

		var values List[V] = []
		sequence_items(p, values, base, depth)?
		return ok(p.build.array(values))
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
