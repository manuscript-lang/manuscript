// ms: allow_effect ffi

import (
	ms_host_set_env, ms_host_unset_env,
	msstd_process_environment_map from "@std/internal/abi/process.ms",
	msstd_process_env, valid_env_name from "@std/internal/process.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

/*
Returns the value of environment variable `name`, or null when it is unset or its value is not valid UTF-8.
Example: `port := env("PORT") or "8080"` reads `PORT` with a default.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import env from "@std/os/env.ms"

home := env("HOME") or "/"
print(home)
```
*/
// ms: effect std.env.read
export fn env(name &String) String? {
	return msstd_process_env(name)
}

// Sets environment variable `name` for this process to `value`. An empty name, or a
// name or value with `=` or NUL, returns EINVAL. The change is visible to child
// processes started afterwards.
// ms: effect std.env.write
export fn set_env(name, value &String) Void! {
	if not valid_env_name(name) or value.contains("\u{0}") {
		return error(invalid_input())
	}
	return ms_host_set_env(name, value)
}

// Removes environment variable `name` from this process; removing an unset variable
// succeeds. An empty name, or a name with `=` or NUL, returns EINVAL.
// ms: effect std.env.write
export fn unset_env(name &String) Void! {
	if not valid_env_name(name) { return error(invalid_input()) }
	return ms_host_unset_env(name)
}

// Returns a new map of the process's current environment. An entry whose name or value
// is not valid UTF-8 is left out.
// ms: effect std.env.read
export fn env_vars() Map[String, String]! {
	return msstd_process_environment_map()
}
