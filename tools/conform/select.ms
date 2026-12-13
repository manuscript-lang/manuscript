// ms: allow_effect std.fs.read

// Which fixtures a corpus command looks at: `--tag`, `--exclude-tag`, `--phase`, `--id`
// and `--shard i/n`.
import (
	Args, many, one from "./args.ms",
	Fixture, fixtures from "./corpus.ms",
)

PHASES List[String] := ["parse", "check", "run", "test"]

export type Filter {
	tags List[String]
	exclude_tags List[String]
	phases List[String]
	ids List[String]
	shard_index, shard_count UInt
	problem String
}

// A shard written `i/n` as its index and count; the index is -1 and the count 0 when
// the text is not of that form.
type Shard {
	index, count UInt
}

fn parse_shard(shard &String) Shard? {
	slash := shard.index_of("/")
	if slash == null { return null }

	first := shard.slice(0, slash).parse_int()
	last := shard.slice(slash + 1, shard.length()).parse_int()
	if first == null or last == null { return null }

	index := first.to_uint64()
	count := last.to_uint64()
	if index == null or count == null { return null }

	return Shard(index: index, count: count)
}

export fn filter_of(args &Args) Filter {
	var filter = Filter(
		tags: many(args, "tag"), exclude_tags: many(args, "exclude-tag"),
		phases: many(args, "phase"), ids: many(args, "id"), shard_index: 0,
		shard_count: 1, problem: ""
	)
	for phase in filter.phases {
		if not PHASES.contains(phase) { filter.problem = f"unknown phase {phase}" }
	}

	shard := one(args, "shard", "")

	if shard != "" {
		parsed := parse_shard(shard)

		if parsed == null or parsed.count < 1 or parsed.index >= parsed.count {
			filter.problem = "--shard wants i/n with 0 <= i < n"
		} else {
			filter.shard_index = parsed.index
			filter.shard_count = parsed.count
		}
	}

	return filter
}

fn wanted(fx &Fixture, filter &Filter) Bool {
	if not filter.tags.is_empty() {
		var any = false
		for tag in fx.tags {
			if filter.tags.contains(tag) { any = true }
		}
		if not any { return false }
	}

	for tag in fx.tags {
		if filter.exclude_tags.contains(tag) { return false }
	}
	return true
}

// The fixtures under `root` that `filter` selects, in id order.
export fn select(root &String, filter &Filter) List[Fixture] {
	var phases = filter.phases.clone()
	if phases.is_empty() { phases = PHASES.clone() }

	var found = List[Fixture]()
	for phase in phases {
		for fx in fixtures(root, phase, filter.ids) {
			if wanted(fx, filter) {
				found.append(fx.clone())
			}
		}
	}
	found = found.sorted_by_key(fx => fx.id.clone())
	if filter.shard_count == 1 { return found }

	mine := (0..found.length()).filter(
		index => (index % filter.shard_count == filter.shard_index)
	).map(index => found[index].clone())
	return mine
}
