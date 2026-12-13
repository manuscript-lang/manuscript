// conform: tags=diagnostics
// conform: phase=check
import filesystem from "@std/os/fs.ms"

fn explicit() Void {
	fs := filesystem()
	fs.write_file("", "", false)
	fs.copy_file("", "", true)
	fs.copy_tree("", "", false, max_entries: null, max_bytes: 3)
	fs.create_directory("", true)
	fs.remove("", false)
}
// expect-error: MS2002 3:8-3:18 module does not export filesystem; run 'ms search filesystem' to find it
// expect-error: MS2001 6:11 unknown binding filesystem; run 'ms search filesystem' to look up stdlib or project symbols
