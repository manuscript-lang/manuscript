// The standard-library snapshot as the versioned JSON `ms dev doc` prints
// (src/cli/doc_command.c): every importable module with its declarations, their source
// excerpts, descriptions, effects and members.
import (
	ApiDecl, ApiMember, ApiModule from "./guide.ms",
	json_pretty from "./json_out.ms",
)

DOC_FORMAT Int := 2

type JsonMember {
	name, kind, signature, doc String
	contract String? = null
}

// Every member after the first optional one has a default so the optional ones can be
// left out.
type JsonDecl {
	name, kind String
	doc String? = null
	opaque Bool? = null
	declaration String = ""
	effects List[String]? = null
	members List[JsonMember]? = null
}

type JsonModule {
	path String
	declarations List[JsonDecl]
}

type JsonSnapshot {
	format Int
	modules List[JsonModule]
}

fn text_or_null(
	text String
) String? => if text.is_empty() { null } else { text.clone() }

fn member_object(m ApiMember) JsonMember {
	return JsonMember(
		m.name.clone(),
		m.kind.clone(),
		m.signature.clone(),
		m.doc.clone(),
		contract: text_or_null(m.contract),
	)
}

fn declaration_object(d ApiDecl) JsonDecl {
	return JsonDecl(
		d.name.clone(),
		d.kind.clone(),
		doc: text_or_null(d.doc),
		opaque: if d.opaque { true } else { null },
		declaration: d.declaration.clone(),
		effects: if d.effects.is_empty() { null } else { d.effects.clone() },
		members: if d.members.is_empty() {
			null
		} else {
			d.members.map(m => member_object(m))
		}
	)
}

// `ms dev doc`: the whole snapshot as JSON.
export fn guide_snapshot(modules List[ApiModule]) String! {
	snapshot := JsonSnapshot(
		DOC_FORMAT,
		modules.map(
			m => JsonModule(
				m.path.clone(),
				m.decls.map(d => declaration_object(d)),
			)
		),
	)
	return ok(json_pretty(snapshot)? + "\n")
}

// The snapshot for callers that cannot take a Result yet (the CLI's `ms dev doc`): an
// empty text when the encoder fails, which it cannot for these types.
export fn guide_json(
	modules List[ApiModule]
) String => guide_snapshot(modules).get_or("")
