// What the generic YAML parser needs from the value type it builds, and the state it
// carries. `yaml.ms` supplies the `YamlValue` implementation; the parser modules never
// name it, which keeps the public module small without copying the parsed tree.

import (
	Context from "@std/internal/yaml_base.ms",
	ScalarKind from "@std/internal/yaml_scalar.ms",
)

export interface Build[V] {
	fn null_value() V
	// The value a plain scalar of this kind and spelling resolves to.
	fn scalar(kind ScalarKind, move text String) V
	fn text(move text String) V
	fn array(move items List[V]) V
	fn object(move entries Map[String, V]) V
	// The mapping key a scalar node stands for; null for a collection.
	fn key_text(value V) String?
	// The entries a `<<` merge of `value` brings in: those of the mapping, or of each
	// mapping in the sequence, the first of a repeated key winning.
	fn merge_source(line, column Int, value V) Map[String, V]!
	// Number of containers and leaves in a value, excluding keys.
	fn size(value V) Int
	fn is_null(value V) Bool
}

// The document being parsed: the line context, the value builder and the anchors
// defined so far.
export type Parser[V Clonable, B Build[V]] {
	ctx Context
	build B
	anchors Map[String, V] = Map[String, V]()
}

// Records an anchor and the size of its value so aliases can be charged before they are
// copied.
export fn define_anchor[V Clonable, B Build[V]](
	var p Parser[V, B], name String, value V
) Void {
	p.anchors.add(name.clone(), value.clone())
	p.ctx.sizes.add(name.clone(), p.build.size(value))
}

// Adds the entries a `<<` merge of `value` brings in to `target`, unless it has them.
export fn merge_into[V Clonable, B Build[V]](
	p Parser[V, B], line, column Int, var target Map[String, V], value V
) Void! {
	source := p.build.merge_source(line: line, column: column, value: value)?
	for entry in source {
		if not target.contains(entry.key) {
			target.add(entry.key.clone(), entry.value.clone())
		}
	}
}
