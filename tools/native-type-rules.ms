// ms: allow_effect std.fs.read

// The native-type rule of `make repo-check` (tools/repo-check.ms):
// `src/abi/native_types.json` is the declaration of the native types. The self-hosted
// compiler reads it through tools/gen-abi.ms, while C `ms` still reads the `ms-repr:`
// comments of src/runtime and the `// ms: data` comments of src/stdlib, so the three
// must agree until C `ms` is retired. A type the schema lists as data, or with a
// `repr`, must carry the same comment, and a comment must have a schema entry.
import (
	parse from "@std/data/json.ms",
	read_file from "@std/os/fs.ms",
)

type NativeType {
	name, repr String
	data Bool
}

type Intrinsic {
	method, module, result String
}

type NativeSchema {
	types List[NativeType]
	intrinsics List[Intrinsic]
}

fn text_of(path String) String {
	if bytes := read_file(path).wait() {
		return (bytes.decode_utf8() or "").replace("\r\n", "\n")
	}
	return ""
}

fn is_identifier(c String) Bool {
	return (
		(c >= "a" and c <= "z")
		or (c >= "A" and c <= "Z")
		or (c >= "0" and c <= "9")
		or c == "_"
	)
}

// The identifier at the start of `text`.
fn leading_name(text String) String {
	var end = 0
	while end < text.length() and is_identifier(text.slice(end, end + 1)) {
		end += 1
	}
	return text.slice(0, end).clone()
}

// The `ms-repr: <Type> <repr>` pairs of a runtime header, as `Type repr` strings.
fn header_reprs(text String) List[String] {
	var out = List[String]()

	for line in text.lines() {
		at := line.index_of("ms-repr: ")
		if at == null { continue }

		words := line.slice(at + 9, line.length()).trim().split(" ")
		if words.length() >= 2 {
			out.append(f"{words[0]} {leading_name(words[1])}")
		}
	}

	return out
}

// The names of the declarations that follow a `// ms: data` line.
fn data_names(text String) List[String] {
	var out = List[String]()
	lines := text.lines()

	for i in 0..lines.length() {
		if lines[i].trim() != "// ms: data" { continue }

		var j = i + 1
		while j < lines.length() and lines[j].trim().is_empty() {
			j += 1
		}
		if j >= lines.length() { continue }

		var decl = lines[j].trim().clone()
		for word in ["export ", "extern ", "type ", "enum "] {
			if decl.starts_with(word) {
				decl = decl.slice(word.length(), decl.length()).clone()
			}
		}
		out.append(leading_name(decl))
	}

	return out
}

// What `files` (the repository's tracked files) say about native types, set against the
// schema.
export fn native_type_issues(files List[String]) List[String] {
	var issues = List[String]()
	parsed := parse[NativeSchema](text_of("src/abi/native_types.json"))

	if parsed.is_error() {
		issues.append(
			f"src/abi/native_types.json is not a valid native type schema: {parsed.err().message}"
		)
		return issues
	}

	schema := parsed.get()
	var comment_reprs = Set[String]()
	var comment_data = Set[String]()

	for path in files {
		if path.starts_with("src/runtime/") and path.ends_with(".h") {
			for pair in header_reprs(text_of(path.clone())) {
				comment_reprs.add(pair)
			}
		}
		if path.starts_with("src/stdlib/") and path.ends_with(".ms") {
			for name in data_names(text_of(path.clone())) {
				comment_data.add(name)
			}
		}
	}

	var schema_reprs = Set[String]()
	var schema_data = Set[String]()

	for t in schema.types {
		if not t.repr.is_empty() {
			schema_reprs.add(f"{t.name} {t.repr}")
		}
		if t.data {
			schema_data.add(t.name.clone())
		}
	}

	for pair in schema_reprs.values() {
		if not comment_reprs.contains(pair) {
			issues.append(
				f"src/abi/native_types.json gives `{pair}` but no src/runtime header says `ms-repr: {pair}`"
			)
		}
	}
	for pair in comment_reprs.values() {
		if not schema_reprs.contains(pair) {
			issues.append(
				f"`ms-repr: {pair}` in src/runtime has no matching entry in src/abi/native_types.json"
			)
		}
	}
	for name in schema_data.values() {
		if not comment_data.contains(name) {
			issues.append(
				f"src/abi/native_types.json lists `{name}` as data but no src/stdlib declaration has `// ms: data`"
			)
		}
	}
	for name in comment_data.values() {
		if not schema_data.contains(name) {
			issues.append(
				f"`{name}` has `// ms: data` in src/stdlib but is not data in src/abi/native_types.json"
			)
		}
	}
	return issues
}
