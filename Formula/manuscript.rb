# Homebrew formula template. `packaging/homebrew/render.sh <version> > Formula/manuscript.rb`
# fills in the release version and checksums; Formula/ in this repo is the tap.
class Manuscript < Formula
  desc "Statically typed, natively compiled language"
  homepage "https://manuscript-lang.github.io/manuscript/"
  version "2026.12.0"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/manuscript-lang/manuscript/releases/download/2026.12.0/manuscript-2026.12.0-darwin-arm64.tar.gz"
      sha256 "f08f41ed0edcc6379edc22e979d5ddf9d58362def6e03d63d903fc4dbbfbd809"
    end
    on_intel do
      url "https://github.com/manuscript-lang/manuscript/releases/download/2026.12.0/manuscript-2026.12.0-darwin-amd64.tar.gz"
      sha256 "dcf1e5247efdc05c6d5fc805587fd4c98e5016107a2c981d00e43e987499aca9"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/manuscript-lang/manuscript/releases/download/2026.12.0/manuscript-2026.12.0-linux-arm64.tar.gz"
      sha256 "6288226696fa652baa76e7392f791c9b9c369de512a9deef035ab141dcd2bb55"
    end
    on_intel do
      url "https://github.com/manuscript-lang/manuscript/releases/download/2026.12.0/manuscript-2026.12.0-linux-amd64.tar.gz"
      sha256 "db3f61da98ab08ab3efc00854bbf769c1fb514d99bfca85921da82b76116bb35"
    end
  end

  def install
    # The archive is <prefix>/bin/ms plus <prefix>/lib/ms, which the compiler finds next to itself.
    prefix.install "bin", "lib"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/ms --version")
  end
end
