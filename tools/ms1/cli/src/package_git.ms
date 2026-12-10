// ms: allow_effect std.process.run

// Runs git for the package commands: the environment, the fixed options, and the output
// read back (src/cli/package_git.c).
import RunOptions, run from "@std/os/process.ms"

// `text` without the `user:password@` of any URL in it.
export fn redact(text &String) String {
	cut := text.split_once("://")
	if cut == null { return text.clone() }

	after := cut.after.clone()
	stop := after.index_any(" \t\r\n/'\"") or after.length()
	authority := after.slice(0, stop)
	rest := after.slice(stop, after.length())
	return f"{cut.before}://{without_login(authority)}{redact(rest)}"
}

fn without_login(authority &String) String {
	login := authority.rsplit_once("@")
	if login == null { return authority.clone() }

	return login.after.clone()
}

fn failure(args &List[String], said &String) String {
	return f"git {redact(args.join(" "))} failed: {redact(said.trim())}"
}

// Runs `git args` in `directory` (null for the working directory) with only `protocols`
// allowed, and returns what git printed.
export fn git_run(directory &String?, protocols &String, args &List[String]) String! {
	var full = [
		"-c", "core.autocrlf=false", "-c", "core.safecrlf=false", "-c",
		"advice.detachedHead=false", "-c", "http.lowSpeedLimit=1000", "-c",
		"http.lowSpeedTime=30"
	]
	full.extend(args.clone())

	var env = Map[String, String]()
	env.add("GIT_TERMINAL_PROMPT", "0")
	env.add("LC_ALL", "C")
	env.add("GIT_ALLOW_PROTOCOL", protocols.clone())

	finished := run("git", full, RunOptions(cwd: directory.clone(), env: env)).wait()
	if finished.is_error() {
		return error(Error("cannot run git; install git and put it on PATH"))
	}

	done := finished.get()
	said := f"{done.stdout.decode_utf8() or ""}{done.stderr.decode_utf8() or ""}"
	if done.exit_code != 0 { return error(Error(failure(args, said))) }

	return ok(done.stdout.decode_utf8() or "")
}
