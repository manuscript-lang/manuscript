// ms: allow_effect std.fs.read

// The native-type rule of `make repo-check` (tools/repo-check.ms):
// `src/abi/native_types.json` is the declaration of the native types. The self-hosted
// compiler (ms1) reads it through tools/ms1/scripts/gen-abi.ms, while C `ms` reads the
// `native_reprs` table of the lowering and the `// ms: data` comments of src/stdlib, so
// the three must agree. A type the schema lists as data, or with a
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

fn text_of(path &String) String {
	if bytes := read_file(path).wait() {
		return (bytes.decode_utf8() or "").replace("\r\n", "\n")
	}
	return ""
}

fn is_identifier(c &String) Bool {
	return (
		(c >= "a" and c <= "z") or (c >= "A" and c <= "Z") or (c >= "0" and c <= "9")
		or c == "_"
	)
}

// The identifier at the start of `text`.
fn leading_name(text &String) String {
	var end UInt = 0
	while end < text.length() and is_identifier(text.slice(end, end + 1)) {
		end += 1
	}
	return text.slice(0, end).clone()
}

// The `{"Type", "repr"}` entries of `native_reprs` in the lowering's table, as
// `Type repr` strings.
fn table_reprs(text &String) List[String] {
	var out = List[String]()
	var inside = false

	for line in text.lines() {
		if line.contains("native_reprs[]") {
			inside = true
			continue
		}

		if not inside { continue }
		if line.trim().starts_with("}") { break }

		quoted := line.split("\"")
		if quoted.length() >= 4 {
			out.append(f"{quoted[1]} {leading_name(quoted[3])}")
		}
	}

	return out
}

// The names of the declarations that follow a `// ms: data` line.
fn data_names(text &String) List[String] {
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

// The native representations (`Name repr` pairs) and the names marked data, from one
// place.
type Sets {
	reprs, data Set[String]
}

// What the sources say: the representations `native_reprs` lists in lower_intrinsics.c,
// and the `// ms: data` names in the standard library.
fn comment_sets(files &List[String]) Sets {
	var found = Sets(reprs: Set[String](), data: Set[String]())

	for path in files {
		if path == "src/compiler/lower/lower_intrinsics.c" {
			for pair in table_reprs(text_of(path.clone())) {
				found.reprs.add(pair)
			}
		}
		if path.starts_with("src/stdlib/") and path.ends_with(".ms") {
			for name in data_names(text_of(path.clone())) {
				found.data.add(name)
			}
		}
	}

	return found
}

// What the schema says.
fn schema_sets(schema &NativeSchema) Sets {
	var found = Sets(reprs: Set[String](), data: Set[String]())

	for t in schema.types {
		if not t.repr.is_empty() {
			found.reprs.add(f"{t.name} {t.repr}")
		}
		if t.data {
			found.data.add(t.name.clone())
		}
	}

	return found
}

// The disagreements between the schema and the sources, both ways.
fn disagreements(schema, comments &Sets) List[String] {
	var issues = schema.reprs.values().filter(
		pair => not comments.reprs.contains(pair)
	).map(
		pair => f"src/abi/native_types.json gives `{pair}` but `native_reprs` in src/compiler/lower/lower_intrinsics.c does not list it"
	)
	issues.extend(
		comments
		.reprs
		.values()
		.filter(pair => not schema.reprs.contains(pair))
		.map(
			pair => f"`native_reprs` lists `{pair}` but there is no matching entry in src/abi/native_types.json"
		)
	)
	issues.extend(
		schema
		.data
		.values()
		.filter(name => not comments.data.contains(name))
		.map(
			name => f"src/abi/native_types.json lists `{name}` as data but no src/stdlib declaration has `// ms: data`"
		)
	)
	issues.extend(
		comments
		.data
		.values()
		.filter(name => not schema.data.contains(name))
		.map(
			name => f"`{name}` has `// ms: data` in src/stdlib but is not data in src/abi/native_types.json"
		)
	)
	return issues
}

// What `files` (the repository's tracked files) say about native types, set against the
// schema.
export fn native_type_issues(files &List[String]) List[String] {
	parsed := parse[NativeSchema](text_of("src/abi/native_types.json"))
	if parsed.is_error() {
		return [
			f"src/abi/native_types.json is not a valid native type schema: {parsed.err().message}"
		]
	}

	return disagreements(schema_sets(parsed.get()), comment_sets(files))
}
