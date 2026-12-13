// conform: tags=diagnostics
// conform: phase=check
import filesystem from "@std/os/fs.ms"

fn classify(path &String) String {
	match filesystem().stat(path: path, follow_links: true) {
		error(NotFound) => return "missing"
		ok(_) => return "exists"
	}
}
// expect-error: MS2002 3:8-3:18 module does not export filesystem; run 'ms search filesystem' to find it
// expect-error: MS2001 6:11 unknown binding filesystem; run 'ms search filesystem' to look up stdlib or project symbols
