// Pure module graph data types shared between `compiler/project` (I/O loader)
// and `compiler/hir` (pure type checker), keeping `hir`/`mir`/`emit` effect-free.
import Ast from "./ast.ms"

export type Module {
	id UInt32
	path, source String
	ast Ast
	deps List[UInt32]
	spec_to_dep Map[String, UInt32]
	is_stdlib Bool
}

export type ProjectGraph {
	modules List[Module]
	topo_order List[UInt32]
	path_to_id Map[String, UInt32]
	diags List[String]
	stdlib_root String
}
