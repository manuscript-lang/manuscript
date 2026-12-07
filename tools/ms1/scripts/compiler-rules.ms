// ms: allow_effect std.fs.read

// Rules over the self-hosted compiler's own sources that no test run enforces
// (run by hand: `ms run tools/ms1/scripts/...`):
//   - every `MOP_*` opcode in tools/ms1/mir/src/mir.ms has its own number (two with one
//     number make the second `if op ==` in a backend dead),
//   - emitted code names the allocator only through `alloc_fn` and `free_fn` (the
//     sanctioned lines carry `// allocator:`): a block made by the runtime's allocator must
//     be freed by it, so a raw `@malloc` or `@free` in generated code is a mismatch.
import read_file from "@std/os/fs.ms"

MIR_FILE := "tools/ms1/mir/src/mir.ms"

fn text_of(path String) String {
	if bytes := read_file(path).wait() {
		return (bytes.decode_utf8() or "").replace("\r\n", "\n")
	}
	return ""
}

// `export MOP_X UInt8 := 12  // ...` as its name and number, else none.
fn opcode_of(line String) List[String]? {
	if not line.starts_with(
		"export MOP_"
	) { return null }

	parts := line.split(" UInt8 := ")
	if parts.length() != 2 { return null }

	name := parts[0].slice(7, parts[0].length())
	var digits = ""

	for c in parts[1].chars() {
		if not "0123456789".contains(c) { break }

		digits += c
	}

	if digits.is_empty() { return null }

	return [name, digits]
}

fn opcode_issues() List[String] {
	var issues = List[String]()
	var owner = Map[String, String]()

	for line in text_of(MIR_FILE).split("\n") {
		found := opcode_of(line)
		if found == null { continue }

		name := found[0]
		digits := found[1]
		first := owner.get(digits)

		if first != null {
			issues.append(
				f"{MIR_FILE}: {name} and {first} are both opcode {digits}; give one a number no other uses"
			)
		} else {
			owner[digits.clone()] = name.clone()
		}
	}

	return issues
}

fn raw_allocator_issues(files List[String]) List[String] {
	var issues = List[String]()

	for path in files {
		in_emit := (
			path.starts_with("tools/ms1/emit/src/")
			or path.starts_with("tools/ms1/emit_cl/src/")
		)
		if not in_emit or not path.ends_with(".ms") or path.ends_with("_test.ms") {
			continue
		}

		var number = 0

		for line in text_of(path.clone()).split("\n") {
			number += 1
			if line.contains("// allocator:") { continue }

			raw := (line.contains("@malloc") or line.contains("@free"))
			if raw {
				issues.append(
					f"{path}:{number}: raw malloc/free in emitted code; use alloc_fn/free_fn (msrt_alloc/msrt_free) or a `// allocator:` line"
				)
			}
		}
	}

	return issues
}

export fn compiler_issues(files List[String]) List[String] {
	return opcode_issues().concat(raw_allocator_issues(files))
}
