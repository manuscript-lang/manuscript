// Pure module graph data types shared between `tools/ms1/project` (I/O loader)
// and `tools/ms1/hir` (pure type checker), keeping `hir`/`mir`/`emit` effect-free.
import Ast from "./ast.ms"

export type Module {
	id UInt32
	path, source String
	ast Ast
	deps List[UInt32]
	spec_to_dep Map[String, UInt32]
	is_stdlib Bool
}

// A problem with a manifest or the packages it names: reported at `offset` of `file`,
// the manifest or the module that imports the bad package file.
export type ManifestProblem {
	file, message String
	offset Int
}

export type ProjectGraph {
	modules List[Module]
	topo_order List[UInt32]
	path_to_id Map[String, UInt32]
	diags List[String]
	stdlib_root String
	// The directory test names and reports are relative to: the manifest's, else the
	// first file's, widened to hold every file named on the command line.
	source_root String = ""
	problems List[ManifestProblem] = []
	stdlib_sources Map[String, String] = Map[String, String]()
	c_char_unsigned Bool = false
}
