# The repository's Manuscript sources are `.mn`, `mn.toml` and `// mn:`. The C compiler (the bootstrap seed, frozen) reads only
# the older spellings, so every target here first writes a copy of the tree in those spellings (cmake/Stage0Tree.cmake), runs
# the matching target of `Makefile` inside that copy, and carries any file the target rewrote back. GNU make reads this file
# before `Makefile`; `make -f Makefile <target>` inside .artifacts/stage0 is what runs the C build and the C-driven checks.
STAGE0 ?= $(CURDIR)/.artifacts/stage0
SEED ?= $(CURDIR)/.artifacts/seed

.DEFAULT_GOAL := default
.PHONY: default stage0 sync-back stage0-check seed bootstrap

# Writes (or refreshes) the copy of the tree the C compiler reads. The copy is a git repository of its own, because the
# repository tools list files with `git ls-files`.
stage0:
	@cmake -Wno-dev -DDIRECTION=to_ms -DFROM=$(CURDIR) -DTO=$(STAGE0) -P cmake/Stage0Tree.cmake
	@[ -d "$(STAGE0)/.git" ] || git -C "$(STAGE0)" init -q
	@git -C "$(STAGE0)" add -A >/dev/null

# Carries files the C-driven tools rewrote (recorded fixtures, generated pages, the license inventory) back, in the new spelling.
sync-back:
	@cmake -Wno-dev -DDIRECTION=to_mn -DFROM=$(STAGE0) -DTO=$(CURDIR) -P cmake/Stage0Tree.cmake

# The spelling mapping is exact in both directions over every file.
stage0-check:
	@cmake -Wno-dev -DDIRECTION=check -DFROM=$(CURDIR) -P cmake/Stage0Tree.cmake

# The compiler's own sources in the form the C compiler can build as the first stage (cmake/Stage0Tree.cmake, DIRECTION=seed).
seed:
	@rm -rf "$(SEED)"
	@cmake -Wno-dev -DDIRECTION=seed -DFROM=$(CURDIR) -DTO=$(SEED) -P cmake/Stage0Tree.cmake

# ms1 -> ms2 -> ms3 (tools/bootstrap.mn): the C compiler builds the seed copy as ms1, ms1 builds the repository's `.mn` sources.
bootstrap: stage0 seed
	$(MAKE) -C "$(STAGE0)" -f Makefile build
	cd "$(STAGE0)" && cmake --build --preset ci --target dist
	cd "$(STAGE0)" && rm -rf .artifacts/bootstrap/ms && mkdir -p .artifacts/bootstrap/ms && tar -xzf .artifacts/build/ci/dist/manuscript-*.tar.gz -C .artifacts/bootstrap/ms --strip-components=1
	cd "$(STAGE0)" && .artifacts/build/ci/src/cli/ms run tools/bootstrap.ms -- --stage0 "$$PWD/.artifacts/build/ci/src/cli/ms" --manifest "$(CURDIR)/compiler/cli/mn.toml" --seed-manifest "$(SEED)/compiler/cli/ms.toml" $(BOOTSTRAP_FLAGS)

default:
	@$(MAKE) -s stage0
	@$(MAKE) -C "$(STAGE0)" -f Makefile; status=$$?; $(MAKE) -s sync-back; exit $$status

# Every other target belongs to `Makefile` and runs in the copy.
.DEFAULT:
	@$(MAKE) -s stage0
	@$(MAKE) -C "$(STAGE0)" -f Makefile $@; status=$$?; $(MAKE) -s sync-back; exit $$status
