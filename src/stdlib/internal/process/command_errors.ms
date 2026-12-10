export fn cli_unknown_flag(name &String) Error {
	return Error(f"cli: unknown flag {name}", kind: "EINVAL")
}

export fn cli_unknown_command(name, path &String) Error {
	return Error(f"cli: unknown command {name} for {path}", kind: "EINVAL")
}

export fn cli_missing_value(name &String) Error {
	return Error(f"cli: flag {name} needs a value", kind: "EINVAL")
}

export fn cli_invalid_value(what, name, value, expected &String) Error {
	return Error(f"cli: {what} {name}: {value} is not {expected}", kind: "EINVAL")
}

export fn cli_missing_required(name &String) Error {
	return Error(f"cli: missing required {name}", kind: "EINVAL")
}

export fn cli_too_many_arguments(value &String) Error {
	return Error(f"cli: unexpected argument {value}", kind: "EINVAL")
}

export fn cli_invalid_schema(reason &String) Error {
	return Error(f"cli: invalid command schema: {reason}", kind: "EINVAL")
}
