#!/usr/bin/env bash
# Keeps the files that must not be in this repo (Apple's binaries, Broadcom firmware, disassembly, backups and logs
# from the box) in a separate private repo. They sit at their normal paths here, ignored by git.
#
#   tools/blobs.sh pull     get them (clones the private repo into .blobs/ the first time)
#   tools/blobs.sh push     save new and changed ones: copy to .blobs/, commit, push
#   tools/blobs.sh status   show what push would save
#
# push never deletes: a file missing here stays in the private repo (remove it there with git rm). It refuses to
# upload unless GitHub says the repo is private. bt.sh runs push after every stage it commits.
# The build does not need any of these files; bt.sh verify, extract and disasm use BlueTool and BTServer.
#
# Env: BLOBS_REPO (default mcMineyC/BluetoothTV-blobs), BLOBS_DIR (default .blobs). Needs git, gh and rsync.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
REPO="${BLOBS_REPO:-mcMineyC/BluetoothTV-blobs}"
DIR="${BLOBS_DIR:-$HERE/.blobs}"
PATHS="BlueTool BTServer out"
# built here from our own source (bin, btsink-obj) or tracked in this repo (ui)
SKIP="--exclude=/out/bin --exclude=/out/btsink-obj --exclude=/out/ui --exclude=.DS_Store"

say() { printf 'blobs: %s\n' "$*" >&2; }
die() { say "$*"; exit 1; }

# asks about the clone's actual push target, not the configured name
is_private() { [ "$(gh repo view "$(git -C "$DIR" remote get-url --push origin)" --json visibility --jq .visibility 2>/dev/null)" = PRIVATE ]; }

checkout() {
  [ -d "$DIR/.git" ] && return 0
  say "cloning $REPO into $DIR"
  gh repo clone "$REPO" "$DIR" -- -q
}

# copy_in [rsync flags]: this tree -> .blobs
copy_in() {
  local p have=""
  for p in $PATHS; do [ -e "$HERE/$p" ] && have="$have $p"; done
  [ -n "$have" ] || return 0
  # shellcheck disable=SC2086
  (cd "$HERE" && rsync -a --checksum "$@" $SKIP $have "$DIR/")
}

# Every file we are about to store must be ignored here, or it would also end up in the public history.
check_ignored() {
  local tracked
  tracked="$(cd "$HERE" && git ls-files -- BlueTool BTServer out | grep -v '^out/ui/' || true)"
  [ -z "$tracked" ] || die "tracked by the main repo, should be ignored: $tracked"
}

case "${1:-}" in
  pull)
    checkout
    git -C "$DIR" pull -q --ff-only
    # --update: a newer local file wins; push it afterwards
    rsync -a --update --exclude=.git --exclude=/README.md --exclude=/.gitattributes "$DIR/" "$HERE/"
    say "up to date with $REPO"
    ;;
  push)
    check_ignored
    checkout
    git -C "$DIR" pull -q --ff-only || say "could not pull, continuing with the local copy"
    copy_in
    git -C "$DIR" add -A
    if ! git -C "$DIR" diff --cached --quiet; then
      git -C "$DIR" commit -q -m "Update from BluetoothTV $(git -C "$HERE" rev-parse --short HEAD)"
      git -C "$DIR" show --stat --format= HEAD | tail -1
    fi
    if [ -z "$(git -C "$DIR" log --oneline '@{upstream}..' 2>/dev/null || echo new)" ]; then say "nothing new"; exit 0; fi
    is_private || die "$(git -C "$DIR" remote get-url --push origin) is not private (or gh cannot tell): committed in $DIR, not pushed"
    git -C "$DIR" push -q
    say "pushed to $REPO"
    ;;
  status)
    checkout
    copy_in --dry-run --itemize-changes | grep '^[<>]' || say "nothing to save"
    git -C "$DIR" status -sb | head -1
    ;;
  *) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
esac
