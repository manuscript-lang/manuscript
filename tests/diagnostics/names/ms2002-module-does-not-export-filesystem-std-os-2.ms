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
// expect-error: MS2002 3:8-3:18 module does not export filesystem; @std/os/fs.ms exports: CloneMode, CopyOptions, Directory, DirectoryEntry, FileEvent, FileEventKind, FileHandle, FileInfo, FileKind, FileSystemInfo, GlobOptions, OpenMode, ...; namespace imports are unsupported, so import individual exports with 'import Name, OtherName from "@std/os/fs.ms"'
// expect-error: MS2001 6:11 unknown binding filesystem; declare it with 'filesystem := ...' before use, define 'fn filesystem(...) T { ... }', or import it from a module
