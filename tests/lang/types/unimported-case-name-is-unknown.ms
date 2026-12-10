// conform: tags=diagnostics,types
// conform: phase=check
// `Read` is a case of `OpenMode` in @std/os/fs.ms, which this module loads but does not
// import that enum from, so the bare name is unknown here.
import FileInfo from "@std/os/fs.ms"

export fn size(info &FileInfo) Int {
	mode := Read
	built := Write(value: 1)
	return 0
}
