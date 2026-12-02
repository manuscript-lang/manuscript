// The standard-library snapshot as the versioned JSON `ms dev doc` prints
// (src/cli/doc_command.c): every importable module with its declarations, their source
// excerpts, descriptions, effects and members.
import (
	StringifyOptions, stringify from "@std/data/json.ms",

	ApiDecl, ApiMember, ApiModule from "./guide.ms",
)

DOC_FORMAT Int := 2

// A field that is left out when it is empty.
fn present(text String) String? => if text.is_empty() { null } else { text.clone() }

type MemberDocument {
	name, kind, signature, doc String
	contract String?
}

type DeclarationDocument {
	name, kind, declaration String
	doc String?
	opaque Bool?
	effects List[String]?
	members List[MemberDocument]?
}

type ModuleDocument {
	path String
	declarations List[DeclarationDocument]
}

type SnapshotDocument {
	format Int
	modules List[ModuleDocument]
}

fn member_document(m ApiMember) MemberDocument {
	return MemberDocument(
		m.name.clone(),
		m.kind.clone(),
		m.signature.clone(),
		m.doc.clone(),
		present(m.contract),
	)
}

fn declaration_document(d ApiDecl) DeclarationDocument {
	return DeclarationDocument(
		name: d.name.clone(),
		kind: d.kind.clone(),
		declaration: d.declaration.clone(),
		doc: present(d.doc),
		opaque: if d.opaque { true } else { null },
		effects: if d.effects.is_empty() { null } else { d.effects.clone() },
		members: if d.members.is_empty() {
			null
		} else {
			d.members.map(member_document)
		}
	)
}

// `ms dev doc`: the whole snapshot as indented JSON.
export fn guide_snapshot(modules List[ApiModule]) String! {
	document := SnapshotDocument(
		DOC_FORMAT,
		modules.map(
			m => ModuleDocument(
				m.path.clone(),
				m.decls.map(declaration_document),
			)
		),
	)
	return stringify(document, StringifyOptions(indent: 2))
}
