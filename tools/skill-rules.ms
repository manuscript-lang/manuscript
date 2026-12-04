// ms: allow_effect std.fs.read

// Catalog rules for `skills/` that no test run enforces (`make repo-check`), so the
// catalog needs no prose upkeep list:
//   - every skill directory has SKILL.md whose frontmatter `name` equals the directory
//     and carries a `description`,
//   - every skill has `agents/openai.yaml`, a `.agents/skills/<name>` and a
//     `.claude/skills/<name>` discovery link, and a link in skills/README.md and AGENTS.md.
import read_file from "@std/os/fs.ms"

fn text_of(path String) String {
	if bytes := read_file(path).wait() {
		return (bytes.decode_utf8() or "").replace("\r\n", "\n")
	}
	return ""
}

// The value of `key: ` in the leading `---` block of a SKILL.md, or empty.
fn frontmatter(text, key String) String {
	lines := text.split("\n")
	if lines.is_empty() or lines[0] != "---" { return "" }

	for i in 1..lines.length() {
		if lines[i] == "---" { return "" }
		if lines[i].starts_with(f"{key}: ") {
			return lines[i].slice(key.length() + 2, lines[i].length()).clone()
		}
	}

	return ""
}

fn skill_names(files List[String]) List[String] {
	var names = List[String]()

	for f in files {
		parts := f.split("/")
		if parts.length() == 3 and parts[0] == "skills" and parts[2] == "SKILL.md" {
			names.append(parts[1].clone())
		}
	}

	return names
}

export fn skill_issues(files List[String]) List[String] {
	var issues = List[String]()
	var present = Set[String]()
	for f in files { present.add(f.clone()) }

	readme := text_of("skills/README.md")
	agents := text_of("AGENTS.md")

	for name in skill_names(files.clone()) {
		path := f"skills/{name}/SKILL.md"
		text := text_of(path.clone())
		if frontmatter(text.clone(), "name") != name {
			issues.append(f"{path}: frontmatter `name` must be `{name}`")
		}
		if frontmatter(text, "description").is_empty() {
			issues.append(f"{path}: frontmatter needs a `description`")
		}
		for need in [
			f"skills/{name}/agents/openai.yaml", f".agents/skills/{name}",
			f".claude/skills/{name}"
		] {
			if not present.contains(need.clone()) {
				issues.append(f"{need}: missing for skill `{name}`")
			}
		}
		if not readme.contains(f"]({name}/SKILL.md)") {
			issues.append(f"skills/README.md: no link to {name}/SKILL.md")
		}
		if not agents.contains(f"](skills/{name}/SKILL.md)") {
			issues.append(f"AGENTS.md: no link to skills/{name}/SKILL.md")
		}
	}

	return issues
}
