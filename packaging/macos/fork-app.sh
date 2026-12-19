#!/bin/bash
# Fork only (not for upstream): runs this checkout's agentctl as the deck
# service on this Mac, inside the menu bar app, so it survives restarts and
# the app's own repair (which reinstalls the app's bundled agentctl).
#
#   packaging/macos/fork-app.sh             build agentctl here and put it in the app
#   packaging/macos/fork-app.sh --dry-run   build and package into a temp folder, change nothing
#   packaging/macos/fork-app.sh --undo      put back the newest upstream app saved here
#
# Each run:
#   1. builds agentctl for this Mac, stamped with `git describe` (v0.7.0-15-gabc1234,
#      -dirty with uncommitted changes in backend/ or proto/): a build from source,
#      which the app's updater never replaces;
#   2. when the installed app is a release this folder hasn't saved yet, saves it as a zip
#      in ~/.local/share/agents-deck-fork/ (checked, never overwritten; --undo uses it);
#   3. repackages the installed app with the new agentctl (package.sh, ad hoc signed);
#   4. quits the app, swaps it in /Applications (the old one is kept until the new
#      one is in place), runs its agentctl install (the service restarts on the new
#      binary), checks the service reports the new version, and opens the app.
#
# The app's own window stays the one installed (it is Flutter, built only by a
# release); the browser dashboard and the boards come from agentctl. Each run
# signs a new agentctl, so macOS may say "Background Items Added" again, and may
# ask again for permissions it gave the app. docs/plans/2026-12-19-fork-app.md has the why.
set -euo pipefail

mode=install
[ $# -le 1 ] || { echo "one option at most (try --help)" >&2; exit 2; }
case "${1:-}" in
  "") ;;
  --dry-run) mode=dry ;;
  --undo) mode=undo ;;
  -h|--help) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  *) echo "unknown option: $1 (try --help)" >&2; exit 2 ;;
esac

[ "$(uname -s)" = Darwin ] || { echo "macOS only" >&2; exit 1; }
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
name="agents deck"
app="/Applications/$name.app"
keep="$HOME/.local/share/agents-deck-fork"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

say() { printf '%s\n' "$*"; }

# An agentctl's version ("" when it isn't there or doesn't run).
version_of() { [ -x "$1" ] && "$1" version 2>/dev/null | head -1 || true; }
app_version() { version_of "$app/Contents/MacOS/agentctl"; }
# What a release stamps (release.yml): 0.7.0, 0.8.0-rc.1.
is_release() { [[ "$1" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-rc\.[0-9]+)?$ ]]; }

quit_app() {
  osascript -e "if application \"$name\" is running then tell application \"$name\" to quit" >/dev/null 2>&1 || true
  for _ in $(seq 1 20); do
    pgrep -f "$app/Contents/MacOS/$name" >/dev/null || return 0
    sleep 0.5
  done
  echo "the app didn't quit: quit it from its menu and run this again (nothing was changed)" >&2
  exit 1
}

# The running service reports `want` (agentctl status: "running: yes, version X").
check() {
  local want="$1" got=""
  for _ in $(seq 1 30); do
    got="$("$app/Contents/MacOS/agentctl" status 2>/dev/null | sed -n 's/^running: *yes, version //p' || true)"
    if [ "$got" = "$want" ]; then
      say "the service answers, running $got"
      return 0
    fi
    sleep 1
  done
  if [ -n "$got" ]; then echo "the service runs $got, not $want" >&2
  else echo "the service doesn't answer after 30 s" >&2; fi
  echo "see the log that agentctl status names" >&2
  exit 1
}

# Swap in the app from a zip: unpack it beside the installed one, then swap
# them by renaming (the old one goes only once the new one is in place), start
# the service from it, check it, open the app.
swap_in() {
  local zip="$1" want="$2" next="/Applications/.$name.app.next" old="/Applications/.$name.app.old"
  rm -rf "$work/new" "$next" "$old"
  mkdir "$work/new"
  ditto -x -k "$zip" "$work/new"
  [ -d "$work/new/$name.app" ] || { echo "no $name.app in $zip" >&2; exit 1; }
  ditto "$work/new/$name.app" "$next"
  quit_app
  [ -d "$app" ] && mv "$app" "$old"
  mv "$next" "$app"
  rm -rf "$old"
  say "installed $app ($(app_version))"
  "$app/Contents/MacOS/agentctl" install
  check "$want"
  open "$app"
}

if [ "$mode" = undo ]; then
  saved="$(ls -t "$keep"/agents-deck-upstream-*.zip 2>/dev/null | head -1 || true)"
  [ -n "$saved" ] || { echo "nothing saved in $keep" >&2; exit 1; }
  want="$(basename "$saved" .zip)"
  want="${want#agents-deck-upstream-}"
  say "putting back $saved"
  swap_in "$saved" "$want"
  exit 0
fi

[ -d "$app" ] || { echo "no app at $app: install agents deck (or run --undo to put back a saved one)" >&2; exit 1; }
[ -x "$app/Contents/MacOS/deck-ble" ] || { echo "the installed app has no Bluetooth helper (deck-ble): reinstall it or run --undo" >&2; exit 1; }
command -v go >/dev/null || { echo "needs go to build agentctl" >&2; exit 1; }

# 1. Build.
version="$(git -C "$root" describe --tags --always)"
[ -z "$(git -C "$root" status --porcelain -- backend proto)" ] || version="$version-dirty"
goarch=amd64; [ "$(sysctl -in hw.optional.arm64 2>/dev/null)" = 1 ] && goarch=arm64
say "building agentctl $version ($goarch)"
(cd "$root/backend" && CGO_ENABLED=0 GOOS=darwin GOARCH=$goarch go build -trimpath \
  -ldflags "-s -w -X main.version=$version" -o "$work/agentctl" ./cmd/agentctl)

# 2. Save the installed app when it is a release not saved yet (checked before it counts).
current="$(app_version)"
if is_release "$current" && [ ! -f "$keep/agents-deck-upstream-$current.zip" ]; then
  if [ "$mode" = dry ]; then
    say "would save the installed app ($current) to $keep/agents-deck-upstream-$current.zip"
  else
    mkdir -p "$keep"
    tmp="$keep/agents-deck-upstream-$current.zip.tmp"
    ditto -c -k --keepParent "$app" "$tmp"
    mkdir "$work/saved" && ditto -x -k "$tmp" "$work/saved"
    [ "$(version_of "$work/saved/$name.app/Contents/MacOS/agentctl")" = "$current" ] ||
      { rm -f "$tmp"; echo "the saved copy didn't check out: nothing was changed" >&2; exit 1; }
    mv "$tmp" "$keep/agents-deck-upstream-$current.zip"
    say "saved the installed app ($current) to $keep/agents-deck-upstream-$current.zip"
  fi
elif ! ls "$keep"/agents-deck-upstream-*.zip >/dev/null 2>&1; then
  echo "the installed app's agentctl is ${current:-missing}, not a release, and no upstream copy is saved in $keep:" >&2
  echo "reinstall the release app first, so --undo has something to put back" >&2
  exit 1
fi

# 3. Repackage: the installed app's window and Bluetooth helper, this agentctl.
cp "$app/Contents/MacOS/deck-ble" "$work/deck-ble"
"$here/package.sh" --app "$app" --agentctl "$work/agentctl" --deck-ble "$work/deck-ble" \
  --version "$version" --arch "$goarch" --out "$work/pkg"
zip="$work/pkg/agents-deck_${version}_macos_${goarch}.zip"
[ -f "$zip" ] || { echo "package.sh made no $zip" >&2; exit 1; }

if [ "$mode" = dry ]; then
  mkdir "$work/check" && ditto -x -k "$zip" "$work/check"
  say "dry run: packaged $(version_of "$work/check/$name.app/Contents/MacOS/agentctl"); nothing changed"
  exit 0
fi

# 4. Swap, start, check, open.
swap_in "$zip" "$version"
