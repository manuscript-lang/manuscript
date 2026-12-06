+++
title = "Use a package"
weight = 3
+++

# Use a package

A package is another project's source, fetched by name and version. `ms` pins it, checks it on every build, and only touches the network when you run `mn add` or `mn install`. This page adds the [Postgres client](https://github.com/manuscript-lang/ms-pg) to a project.

## Add the package

```sh
mn add https://github.com/manuscript-lang/ms-pg.git --sha <40-character commit> --allow
```

`mn add` writes the dependency into `mn.toml`, downloads it with `git`, records the commit and a content hash in `mn.lock`, and prints what the package may reach. The name defaults to the repository name without a leading `ms-`, so this is `@pg`; `--as @name` picks another.

ms-pg has no release tag yet, so this pins a commit. For a repository that tags releases, `--version 1` means any 1.x tag, as in Cargo, and `--tag v1.0.0` means exactly one tag.

The result in `mn.toml` is a table with the git `url` and one of `sha`, `tag` or `version`:

```toml
[dependencies]
"@pg" = { url = "https://github.com/manuscript-lang/ms-pg.git", sha = "<40-character commit>" }

[effects]
"@pg" = ["std.net.*", "std.clock.read", "std.random.read"]
```

`[effects]` is what you allow the package to reach, a list of effect patterns. The package declares its own list; if it asks for more than you allow, `ms` rejects it and names the extra effect. `--allow` writes the package's declaration there; without it, `mn add` prints the line to add. A package that adds an effect in a later version fails your build until you edit this line.

Commit `mn.lock`. Everyone who builds the project gets the same bytes: a changed file, or a tag that moved, is an error. Nothing runs when a package is fetched, and every command except `mn add`, `mn install` and `mn remove` works offline from the cache.

`mn install` downloads everything `mn.toml` names, exactly as `mn.lock` pins it. Run it after cloning a project or after editing `[dependencies]` by hand.

## Import it

`@pg/` names the package's source directory:

<!-- manuscript-example: {"mode":"fragment"} -->
```manuscript
import (
    Config, open from "@pg/conn.mn",
    Value from "@pg/value.mn",
)

fn main() Void! {
    var conn = open(Config(password: "secret"))?
    rows := conn.query("select $1::int8 + 1", [Value.Int(41)])?
    print(f"{rows.rows[0][0]}")
    conn.close()?
    return ok()
}
```

Go to definition on `open` opens the package's file in the cache. The file is read-only.

## Update or remove a package

```sh
mn install --update @pg
mn remove @pg
```

`--update` picks the highest matching version again and rewrites its lock line; without it, `mn install` keeps what the lock holds. To move to another commit, tag or major version, edit the value in `mn.toml` and run `mn install`. `mn remove` takes the dependency out of `mn.toml` and `mn.lock`; the cached copy stays in the package cache.

If two of your dependencies need the same repository, `mn install` builds one copy for every requirement in a compatible range (`^1.2` and `^1.4` share the highest 1.x). A different major version is another copy with its own types; when the two meet the checker names both versions. See [project configuration](../developer-tooling/builds/project-configuration.md#resolution).

## Publish a package

A package is a repository whose `mn.toml` has `source` and no `entry`. Give it a `version` and tag each release with the same version: `version = "1.2.0"` in `mn.toml` goes with the tag `v1.2.0` (the `v` is optional). A tag and a manifest version that disagree fail the build of everyone who uses that release, and the error names both.

## Rules in short

- A package is a library: an `mn.toml` with `source` and no `entry`, and Manuscript source only. No `extern`, no build scripts.
- A package's own dependencies are private to it.
- Dependencies use `https://`. `mn.lock` is checked as untrusted input.

The full rules, including the cache location and the hash, are in [project configuration](../developer-tooling/builds/project-configuration.md#packages).
