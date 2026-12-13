// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Replays recorded language-server sessions under tests/lsp/<case>/ against `ms lsp`.
import (
	CopyOptions, GlobOptions, copy, create_directory, create_symlink, exists, glob,
	list, stat from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	seconds from "@std/time.ms",

	clean_dir, file_uri, normalize_lf, read_text_file, write_text from "./helpers.ms",
)

fn find_stdlib_file(stdlib, name, token &String) String! {
	var matches = glob(stdlib.clone(), GlobOptions(patterns: ["**/*.ms"])).get_or(
		[]
	).map(e => f"{stdlib}/{e.path}").filter(p => p.ends_with(f"/{name}"))
	matches.sort()
	if matches.is_empty() {
		return error(Error(f"LspSession: no standard-library file {name} for {token}"))
	}

	return ok(matches[0].clone())
}

fn resolve_token(stdlib, body &String) String! {
	token := f"@LINE:{body}@"
	parts := body.split("|")
	if parts.length() < 2 {
		return error(Error(f"LspSession: malformed placeholder {token}"))
	}

	var offset = 0

	if parts.length() >= 3 and parts[2] != "" {
		parsed := parts[2].parse_int()
		if parsed == null { return error(Error(f"LspSession: bad offset in {token}")) }

		offset = parsed
	}

	path := find_stdlib_file(stdlib, parts[0], token)?
	content := read_text_file(path)?
	at := content.index_of(parts[1])
	if at == null {
		return error(
			Error(
				f"LspSession: {parts[0]} has no text '{parts[1]}' for {token}"
			)
		)
	}

	line := (content.slice(0, at).split("\n").length().to_int() or 0) - 1 + offset
	return ok(f"{line}")
}

// Resolves `@LINE:<stdlib file>|<text>[|<offset>]@` placeholders to 0-based line
// numbers.
fn resolve_lines(root, text &String) String! {
	stdlib := f"{root}/src/stdlib"
	var cur = text.clone()

	while true {
		start := cur.index_of("@LINE:")
		if start == null { break }

		after_prefix := cur.slice(start + 6, cur.length())
		end_rel := after_prefix.index_of("@")
		if end_rel == null { break }

		body := after_prefix.slice(0, end_rel)
		line_str := resolve_token(stdlib, body)?
		cur = cur.replace(f"@LINE:{body}@", line_str)
	}

	return ok(cur)
}

fn mask_version(body &String) String {
	marker := "\"version\":\""
	at := body.index_of(marker)
	if at == null or not body.ends_with("\"}}}") { return body.clone() }

	val_start := at + marker.length()
	val_end := body.length() - 4
	if val_end <= val_start or body.slice(
		val_start, val_start + 1
	).parse_int() == null {
		return body.clone()
	}

	return f"{body.slice(0, val_start)}$VERSION{body.slice(val_end, body.length())}"
}

fn build_lsp_input(root, case_src, case_root, root_uri &String) String! {
	req_text := normalize_lf(read_text_file(f"{case_src}/requests.jsonl")?)
	var input = ""

	for raw_line in req_text.split("\n") {
		if raw_line == "" { continue }

		resolved := resolve_lines(root, raw_line)?
		msg := resolved.replace("$ROOT_URI", root_uri).replace("$ROOT", case_root)
		input += f"Content-Length: {msg.to_bytes().length()}\r\n\r\n{msg}"
	}

	return ok(input)
}

fn decode_lsp_frames(raw_out, case_root, root_uri &String) String! {
	var rest = raw_out.clone()
	var replies = ""

	while rest != "" {
		header_end := rest.index_of("\n\n")
		if header_end == null or not rest.starts_with("Content-Length: ") { break }

		len_opt := rest.slice(16, header_end).trim().parse_int()
		if len_opt == null { break }

		body_start := header_end + 2
		body_end := body_start + (len_opt.to_uint64() or 0)
		if body_end > rest.length() { break }

		raw_body := rest.slice(body_start, body_end)
		rest = rest.slice(body_end, rest.length()).clone()

		body := mask_version(
			raw_body.replace(root_uri, "$ROOT_URI").replace(
				case_root, "$ROOT"
			)
		)
		replies += f"{body}\n"
	}

	if rest != "" { return error(Error(f"ms lsp wrote a malformed frame: {rest}")) }

	return ok(replies)
}

fn lsp_env(case_src, work &String) Map[String, String]! {
	var env_map = Map[String, String]()

	if exists(f"{case_src}/symlinked_tmp").get_or(false) {
		real_tmp := f"{work}/real_tmp"
		link_tmp := f"{work}/link_tmp"
		create_directory(real_tmp, recursive: true)?
		create_symlink(link_tmp, real_tmp)?
		env_map.add("TMPDIR", link_tmp)
	}

	return ok(env_map)
}

export fn list_lsp_cases(root &String) List[String] {
	lsp_dir := f"{root}/tests/lsp"
	var names = list(lsp_dir).get_or([]).filter(
		entry => is_lsp_dir(lsp_dir, entry.name)
	).map(entry => entry.name.clone())
	names.sort()
	return names
}

fn is_lsp_dir(lsp_dir, name &String) Bool {
	if info := stat(f"{lsp_dir}/{name}") { return info.is_directory() }
	return false
}

fn exec_lsp(ms, work &String, env_map &Map[String, String], input &String) String! {
	out := run(
		ms,
		["lsp"],
		RunOptions(
			cwd: work.clone(), env: env_map.clone(), input: input.to_bytes(),
			timeout: seconds(120)
		),
	).wait()?

	if out.exit_code != 0 {
		err := (out.stderr.decode_utf8() or "").clone()
		return error(Error(f"ms lsp exited with {out.exit_code}: {err}"))
	}

	return ok(normalize_lf((out.stdout.decode_utf8() or "").clone()))
}

export fn run_lsp_case(
	ms, root, work_base, case_name &String, record Bool = false
) Void! {
	case_src := f"{root}/tests/lsp/{case_name}"
	work := f"{work_base}/lsp-{case_name}"
	case_root := f"{work}/case".replace("\\", "/")
	clean_dir(work)
	void copy(case_src, case_root, options: CopyOptions(recursive: true)).get()

	root_uri := file_uri(case_root)
	input := build_lsp_input(root, case_src, case_root, root_uri)?
	env_map := lsp_env(case_src, work)?
	raw_out := exec_lsp(ms, work, env_map, input)?
	replies := decode_lsp_frames(raw_out, case_root, root_uri)?

	if record {
		write_text(f"{case_src}/expected.jsonl", replies)
		return ok()
	}

	expected := resolve_lines(
		root, normalize_lf(read_text_file(f"{case_src}/expected.jsonl")?)
	)?
	if replies != expected {
		return error(Error(
			f"ms lsp replies differ\n--- expected\n{expected}\n--- actual\n{replies}"
		))
	}
}
