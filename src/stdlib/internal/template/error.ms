// Template errors. Each message names the line, path, filter or partial but never
// echoes values.

export fn syntax_error(line UInt, reason &String) Error {
	return Error(
		f"template: line {line}: {reason}", kind: "EBADMSG",
		details: {"line": f"{line}"}
	)
}

export fn missing_value_error(path &String) Error {
	return Error(
		f"template: no value for {path}", kind: "ENOENT",
		details: {"path": path.clone()}
	)
}

export fn invalid_filter_error(name, reason &String) Error {
	return Error(
		f"template: filter {name}: {reason}", kind: "EINVAL",
		details: {"filter": name.clone()}
	)
}

export fn partial_depth_error(name &String, limit UInt) Error {
	return Error(
		f"template: partial {name} is nested more than {limit} deep; a partial may include itself",
		kind: "EOVERFLOW",
		details: {"partial": name.clone()},
	)
}

export fn unknown_partial_error(name &String) Error {
	return Error(
		f"template: unknown partial {name}", kind: "ENOENT",
		details: {"partial": name.clone()}
	)
}
