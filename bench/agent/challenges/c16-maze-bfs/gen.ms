// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Generator for c16-maze-bfs. Deterministic; run: ms run bench/agent/gen.ms -- c16
import (
	GenCase, make_case, write_cases from "../../lib/gen.ms",
	Random, seeded from "../../lib/pyrandom.ms",
)

fn count(text, ch &String) UInt => text.chars().count(c => c == ch)

fn solve(s &String) String {
	var rows = s.split("\n").clone()
	while not rows.is_empty() and rows[rows.length() - 1] == "" { rows.pop() }

	for r in 0..rows.length() {
		cells := rows[r].chars()
		for c in 0..cells.length() {
			if not "#.SE".contains(cells[c]) {
				return f"error: bad character at {r + 1},{c + 1}\n"
			}
		}
	}

	if rows.map(r => r.length()).distinct().length() > 1 {
		return "error: ragged grid\n"
	}

	flat := rows.join("")
	if count(flat, "S") == 0 { return "error: no start\n" }
	if count(flat, "S") > 1 { return "error: multiple starts\n" }
	if count(flat, "E") == 0 { return "error: no end\n" }
	if count(flat, "E") > 1 { return "error: multiple ends\n" }

	h := rows.length()
	w := rows[0].length()
	cells := rows.map(r => r.chars().clone())
	var start UInt = 0
	for r in 0..h {
		for c in 0..w {
			if cells[r][c] == "S" { start = r * w + c }
		}
	}

	var dist = Map[UInt, Int]()
	dist[start] = 0

	var queue = [start]
	var head UInt = 0

	while head < queue.length() {
		at := queue[head]
		head += 1

		r := at / w
		c := at % w
		if cells[r][c] == "E" { return f"{dist.get_or(at, 0)}\n" }

		for step in [[1, 0], [-1, 0], [0, 1], [0, -1]] {
			ni := (r.to_int() or 0) + step[0]
			nj := (c.to_int() or 0) + step[1]
			nr := ni.to_uint64()
			nc := nj.to_uint64()
			if nr == null or nc == null { continue }

			if (
				nr < h and nc < w and cells[nr][nc] != "#"
				and not dist.contains(nr * w + nc)
			) {
				dist[nr * w + nc] = dist.get_or(at, 0) + 1
				queue.append(nr * w + nc)
			}
		}
	}

	return "no path\n"
}

fn mk(name, s &String) GenCase => make_case(name, s, solve(s))

fn maze(var rnd &Random, h, w UInt, p Float) String {
	while true {
		var g = List[List[String]]()

		for _r in 0..h {
			var row = List[String]()
			for _c in 0..w {
				row.append(if rnd.random() < p { "#" } else { "." })
			}
			g.append(row)
		}

		g[0][0] = "S"
		g[h - 1][w - 1] = "E"

		t := g.map(r => r.join("")).join("\n") + "\n"
		verdict := solve(t)
		if "0123456789".contains(verdict.view(0, verdict.length().min(1))) { return t }
	}
}

export fn gen_c16() Void {
	var rnd = seeded(16)
	open_big := maze(rnd, 60, 60, 0.3)
	examples := [
		mk("basic", "S.#.....\n.##.###.\n....#...\n.####.#.\n......#E\n"),
		mk("no-path", "S#E\n.#.\n.#.\n")
	]
	dense := maze(rnd, 50, 50, 0.38)
	hidden := examples.concat(
		[
			mk("adjacent", "SE\n"),
			mk("detour", "S.....\n#####.\n......\n.#####\n......\n#####E\n"),
			mk("e-before-s", "E..\n.#.\n..S\n"),
			mk("bad-char-reading-order", "S.?\n.x.\n..E\n"),
			mk("ragged", "S..\n..\n..E\n"), mk("bad-char-beats-ragged", "S..\n.\n.@\n"),
			mk("no-start", "...\n..E\n"), mk("multiple-starts", "S.S\n..E\n"),
			mk("no-end", "S..\n...\n"), mk("empty-input", ""),
			mk("trailing-blank-lines", "S.E\n\n\n"),
			mk("interior-blank-line", "S.E\n\n..\n"), mk("random-60x60", open_big),
			mk("random-dense-walls", dense), mk("no-trailing-newline", "S.E")
		]
	)
	write_cases("c16-maze-bfs", examples, hidden)
}
