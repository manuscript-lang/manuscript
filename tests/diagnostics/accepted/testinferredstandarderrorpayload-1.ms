// conform: tags=diagnostics,formatter,match,modules,stdlib-fs,strings,tier-io
// conform: phase=check,parse
// conform: origin=pkg/tooling/pattern_lint_test.go:143 TestInferredStandardErrorPayload
import stat from "@std/os/fs.ms"

fn classify(path &String) String {
	match stat(path: path, follow_links: true) {
		error(_) => return "missing"
		ok(_) => return "exists"
	}
}
// expect-exit: 0
