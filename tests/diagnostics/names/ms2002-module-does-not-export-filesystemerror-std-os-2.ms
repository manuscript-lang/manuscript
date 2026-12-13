// conform: tags=diagnostics
// conform: phase=check
import FileSystemError, filesystem from "@std/os/fs.ms"

export fn main() Int {
	fs := filesystem()
	invalid Void! := error(FileSystemError.InvalidInput)
	if fs.remove(path: "", recursive: true) != invalid { return 1 }
	if fs.remove(path: ".", recursive: true) != invalid { return 2 }
	if fs.remove(
		path: "child/..",
		recursive: true,
	) != invalid { return 3 }

	if base := fs.canonicalize(".") {
		if fs.remove(path: base, recursive: true) != invalid { return 4 }
	} else {
		return 8
	}

	if fs.rename(source: "", destination: "moved") != invalid { return 5 }
	if fs.rename(
		source: "sentinel",
		destination: "",
	) != invalid { return 6 }
	if fs.remove(path: "child", recursive: true).is_error() { return 7 }

	return 0
}
// expect-error: MS2002 3:8-3:23 module does not export FileSystemError; run 'ms search FileSystemError' to find it
// expect-error: MS2002 3:25-3:35 module does not export filesystem; run 'ms search filesystem' to find it
// expect-error: MS2001 6:11 unknown binding filesystem; run 'ms search filesystem' to look up stdlib or project symbols
// expect-error: MS2001 7:28 unknown binding FileSystemError; run 'ms search FileSystemError' to look up stdlib or project symbols
