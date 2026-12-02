// The standard-library snapshot as the versioned JSON `ms dev doc` prints
// (src/cli/doc_command.c): every importable module with its declarations, their source
// excerpts, descriptions, effects and members.
import (
	json_escape_string from "./diag_fmt.ms",
	ApiDecl, ApiMember, ApiModule from "./guide.ms",
)

DOC_FORMAT Int := 2

// `,\n<indent>"key": "value"`, left out when the value is empty and `always` is false.
fn field(indent, key, value String, always Bool) String {
	if value.is_empty() and not always { return "" }
	return f",\n{indent}\"{key}\": {json_escape_string(value)}"
}

fn member_json(m ApiMember) String {
	return (
		f"          \{\n            \"name\": {json_escape_string(m.name)}"
		+ field("            ", "kind", m.kind, true)
		+ field("            ", "signature", m.signature, true)
		+ field("            ", "doc", m.doc, true)
		+ field("            ", "contract", m.contract, false)
		+ "\n          }"
	)
}

fn declaration_json(d ApiDecl) String {
	var out = f"        \{\n          \"name\": {json_escape_string(d.name)}"
	out += field("          ", "kind", d.kind, true)
	out += field("          ", "doc", d.doc, false)
	if d.opaque { out += ",\n          \"opaque\": true" }
	out += field("          ", "declaration", d.declaration, true)
	if not d.effects.is_empty() {
		out += f",\n          \"effects\": [{d.effects.map(e => json_escape_string(e)).join(", ")}]"
	}
	if not d.members.is_empty() {
		out += f",\n          \"members\": [\n{d.members.map(m => member_json(m)).join(",\n")}\n          ]"
	}
	return out + "\n        }"
}

fn module_json(m ApiModule) String {
	return (
		f"    \{\n      \"path\": {json_escape_string(m.path)},\n      \"declarations\": [\n"
		+ m.decls.map(d => declaration_json(d)).join(",\n")
		+ "\n      ]\n    }"
	)
}

// `ms dev doc`: the whole snapshot as JSON.
export fn guide_json(modules List[ApiModule]) String {
	return (
		f"\{\n  \"format\": {DOC_FORMAT},\n  \"modules\": [\n"
		+ modules.map(m => module_json(m)).join(",\n")
		+ "\n  ]\n}\n"
	)
}
