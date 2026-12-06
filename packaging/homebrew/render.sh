#!/bin/sh
# Writes the Homebrew formula for a release to stdout (this repo's Formula/ is the tap), with checksums read from the release's
# .sha256 files:  packaging/homebrew/render.sh 2026.12.0 > Formula/manuscript.rb
set -eu
version="${1:?usage: render.sh <release version>}"
here="$(dirname "$0")"
base="https://github.com/manuscript-lang/manuscript/releases/download/$version"
sum() { curl -fsSL "$base/manuscript-$version-$1.tar.gz.sha256" | cut -d ' ' -f 1; }
sed -e "s/@VERSION@/$version/g" \
	-e "s/@SHA_DARWIN_ARM64@/$(sum darwin-arm64)/" \
	-e "s/@SHA_DARWIN_AMD64@/$(sum darwin-amd64)/" \
	-e "s/@SHA_LINUX_ARM64@/$(sum linux-arm64)/" \
	-e "s/@SHA_LINUX_AMD64@/$(sum linux-amd64)/" \
	"$here/manuscript.rb"
