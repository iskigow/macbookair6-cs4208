#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# scripts/install-dev.sh installs a development build from a git ref under
# its own DKMS version, warns before doing so, never touches a version that
# is already installed, and removes only development builds.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
fail=0
ok()  { echo "ok:   $1"; }
bad() { echo "FAIL: $1"; fail=1; }
dev_re='^[0-9]+\.[0-9]+\.[0-9]+-dev\.g[0-9a-f]{7}$'

# a checkout with a remote main and a pull request ref
git init -q --bare "$work/origin.git"
git clone -q "$work/origin.git" "$work/r" 2>/dev/null
cd "$work/r" || exit 1
git config user.name "Dev Test"; git config user.email dev@example.org; git config commit.gpgsign false
mkdir scripts
cp "$here/VERSION" "$here/dkms.conf" .
cp "$here/scripts/install-dev.sh" scripts/ 2>/dev/null
git add -A; git commit -qm base; git tag v0.1.2
echo u > unreleased.txt; git add unreleased.txt; git commit -qm "unreleased change"
git push -q origin HEAD:main 2>/dev/null; git push -q origin v0.1.2 2>/dev/null
git checkout -q -b pr; echo change > pr.txt; git add pr.txt; git commit -qm "pr change"
pr_sha=$(git rev-parse HEAD); git push -q origin HEAD:refs/pull/7/head 2>/dev/null
git checkout -q main; git branch -q -D pr
# refs whose VERSION is missing or not x.y.z, and a commit subject with escape codes
git checkout -q -b nover; git rm -q VERSION; git commit -qm "no VERSION"; git push -q origin HEAD:refs/heads/nover 2>/dev/null
git checkout -q main; git checkout -q -b badver; echo '1.2/3' > VERSION; git commit -qam "bad VERSION"; git push -q origin HEAD:refs/heads/badver 2>/dev/null
git checkout -q main; git checkout -q -b esc; echo e > esc.txt; git add esc.txt
git commit -qm "$(printf 'harmless\033[2K\rFAKE line')"; git push -q origin HEAD:refs/pull/8/head 2>/dev/null
git checkout -q main; git branch -q -D nover badver esc
ver=$(cat VERSION)
script="$work/r/scripts/install-dev.sh"

# stubs: dkms logs its arguments, sudo just runs the command
mkdir -p "$work/bin" "$work/src"
cat > "$work/bin/dkms" <<'EOF'
#!/bin/bash
echo "$*" >> "$STUB_DKMS_LOG"
[ "${1:-}" = status ] && [ -n "${STUB_DKMS_STATUS:-}" ] && echo "$STUB_DKMS_STATUS"
[ "${1:-}" = install ] && [ -n "${STUB_DKMS_FAIL:-}" ] && exit 77
exit 0
EOF
printf '#!/bin/bash\n"$@"\n' > "$work/bin/sudo"
chmod +x "$work/bin/dkms" "$work/bin/sudo"
export PATH="$work/bin:$PATH" INSTALL_DEV_SRCDIR="$work/src" STUB_DKMS_LOG="$work/dkms.log"

run() { # <stdin> <args...>; output in $work/out, rc in $rc
	local in=$1; shift
	: > "$STUB_DKMS_LOG"
	printf '%s\n' "$in" | PAGER=cat "$script" "$@" > "$work/out" 2>&1; rc=$?
}
YES=$'\nyes'   # Enter after the warning, then "yes"
line_of() { grep -nF -- "$1" "$work/out" | head -n1 | cut -d: -f1; }

# --help prints the whole header, from its first sentence
h=$("$script" --help)
[[ $h == "Installs a development build"* ]] && ok "--help starts at the first sentence" || bad "--help starts with: ${h%%$'\n'*}"
grep -qF "asks for sudo for the DKMS steps." <<< "$h" && ok "--help prints the end of the header" || bad "--help cut short"

# version string
v=$("$script" --print-version HEAD 2>/dev/null)
[[ $v =~ $dev_re ]] && ok "dev version format ($v)" || bad "dev version '$v' does not match $dev_re"
[[ $v == "$ver-dev.g"* ]] && ok "dev version starts with VERSION" || bad "dev version '$v' does not start with $ver-dev.g"

# refuses when a version is installed
export STUB_DKMS_STATUS="macbookair6-cs4208/0.1.2, 7.0.0-44-generic, x86_64: installed"
run "$YES" main
[ "$rc" -eq 1 ] && ok "refuses when a release is installed" || bad "rc=$rc with a release installed"
grep -qF "dkms remove macbookair6-cs4208/0.1.2 --all" "$work/out" && ok "prints the removal command" || bad "no removal command printed"
[ -z "$(ls "$work/src")" ] && ok "nothing extracted when refusing" || bad "files extracted while refusing"
grep -q "^install" "$STUB_DKMS_LOG" && bad "dkms install called while refusing" || ok "dkms install not called while refusing"
unset STUB_DKMS_STATUS

# asks before installing
run $'\nno' main
[ "$rc" -eq 1 ] && ok "answer 'no' aborts" || bad "rc=$rc after 'no'"
[ -z "$(ls "$work/src")" ] && ok "nothing extracted after 'no'" || bad "files extracted after 'no'"
grep -q "^install" "$STUB_DKMS_LOG" && bad "dkms install called after 'no'" || ok "dkms install not called after 'no'"
for s in "DEVELOPMENT BUILD" "not a release" "entirely at your own risk" "cannot be held liable"; do
	grep -qF "$s" "$work/out" && ok "warning says '$s'" || bad "warning lacks '$s'"
done
w=$(line_of "DEVELOPMENT BUILD"); e=$(line_of "Press Enter"); c=$(line_of "unreleased change")
[ -n "$w" ] && [ -n "$e" ] && [ -n "$c" ] && [ "$w" -lt "$e" ] && [ "$e" -lt "$c" ] &&
	ok "warning, then a pause, then the summary" || bad "order warning=$w enter=$e summary=$c"
grep -qF "since the last release v0.1.2" "$work/out" && ok "main is compared with the last release" || bad "main not compared with the last release"
grep -qF "file changed" "$work/out" && ok "summary shows the changed files" || bad "no file summary"
run "" main
[ "$rc" -eq 1 ] && [ -z "$(ls "$work/src")" ] && ok "no input aborts" || bad "rc=$rc without input"
run $'\ndiff\nyes' main
grep -qF "diff --git" "$work/out" && ok "'diff' shows the full diff" || bad "'diff' did not show the diff"
[ "$rc" -eq 0 ] && ok "asks again after 'diff'" || bad "rc=$rc after 'diff' then 'yes'"
rm -rf "${work:?}/src/"*

# installs main under the dev version
run "$YES" main
v=$("$script" --print-version main 2>/dev/null)
d="$work/src/macbookair6-cs4208-$v"
[ "$rc" -eq 0 ] && ok "installs after 'yes'" || { bad "rc=$rc after 'yes'"; cat "$work/out"; }
grep -qx "PACKAGE_VERSION=\"$v\"" "$d/dkms.conf" 2>/dev/null && ok "extracted dkms.conf has $v" || bad "extracted dkms.conf lacks $v"
grep -qx "PACKAGE_VERSION=\"$ver\"" "$work/r/dkms.conf" && ok "checkout dkms.conf unchanged" || bad "checkout dkms.conf changed"
grep -qx "install macbookair6-cs4208/$v" "$STUB_DKMS_LOG" && ok "dkms install called with $v" || bad "dkms install not called with $v"
grep -qF -- "--remove" "$work/out" && ok "says how to go back" || bad "does not say how to go back"
rm -rf "${work:?}/src/"*

# "main" means the remote main, even when the local main is stale
git clone -q "$work/origin.git" "$work/other" 2>/dev/null
(cd "$work/other" && git config user.name o && git config user.email o@example.org &&
	git config commit.gpgsign false && echo new > new.txt && git add new.txt &&
	git commit -qm "newer main" && git push -q origin HEAD:main 2>/dev/null)
new_sha=$(git -C "$work/other" rev-parse HEAD)
run "$YES" main
[ -d "$work/src/macbookair6-cs4208-$ver-dev.g${new_sha:0:7}" ] && ok "main = the fetched remote main" ||
	bad "main did not build the remote main ${new_sha:0:7}"
rm -rf "${work:?}/src/"*

# installs a pull request
run "$YES" pr 7
v=$("$script" --print-version "$pr_sha" 2>/dev/null)
[ "$rc" -eq 0 ] && ok "installs pr 7" || { bad "rc=$rc for pr 7"; cat "$work/out"; }
[[ $v == *"-dev.g${pr_sha:0:7}" ]] && [ -d "$work/src/macbookair6-cs4208-$v" ] &&
	ok "pr 7 builds the pull request commit" || bad "pr 7 did not build ${pr_sha:0:7}"
grep -qF "pull request's code as root" "$work/out" && ok "pr warning shown" || bad "pr warning missing"
grep -qF "pr change" "$work/out" && ok "pr commit listed" || bad "pr commit not listed"
grep -qF "against the current main" "$work/out" && ok "pr is compared with main" || bad "pr not compared with main"

# a ref without a usable VERSION is refused before anything is installed
rm -rf "${work:?}/src/"*
for r in nover badver; do
	run "$YES" "$r"
	[ "$rc" -eq 1 ] && [ -z "$(ls "$work/src")" ] && ! grep -q "^install" "$STUB_DKMS_LOG" &&
		ok "ref '$r' without a valid VERSION refused" || bad "ref '$r': rc=$rc, src: $(ls "$work/src")"
done

# commit subjects are shown without terminal control characters
run $'\nno' pr 8
grep -q $'\033' "$work/out" && bad "escape sequence reaches the terminal" || ok "control characters filtered from the summary"

# a failed dkms install leaves nothing behind
STUB_DKMS_FAIL=1 run "$YES" main
v=$("$script" --print-version main 2>/dev/null)
[ "$rc" -ne 0 ] && ok "failed dkms install reported" || bad "failed dkms install rc=$rc"
grep -qx "remove macbookair6-cs4208/$v --all" "$STUB_DKMS_LOG" && [ ! -d "$work/src/macbookair6-cs4208-$v" ] &&
	ok "failed install cleaned up" || bad "failed install left dkms state or sources"
rm -rf "${work:?}/src/"*

# dkms lists a package that was added but not built as "pkg/ver: added"
export STUB_DKMS_STATUS="macbookair6-cs4208/0.1.3-dev.gabc1234: added"
run "$YES" main
[ "$rc" -eq 1 ] && ok "refuses when a version is only added" || bad "rc=$rc with an added version"
mkdir -p "$work/src/macbookair6-cs4208-0.1.3-dev.gabc1234"
run "" --remove
grep -qx "remove macbookair6-cs4208/0.1.3-dev.gabc1234 --all" "$STUB_DKMS_LOG" &&
	[ ! -d "$work/src/macbookair6-cs4208-0.1.3-dev.gabc1234" ] &&
	ok "--remove removes an added development build" || bad "--remove ignored an added build"
unset STUB_DKMS_STATUS

# removes only development builds
export STUB_DKMS_STATUS="macbookair6-cs4208/$v, 7.0.0-44-generic, x86_64: installed"
run "" --remove
[ "$rc" -eq 0 ] && ok "--remove succeeds for a dev build" || { bad "--remove rc=$rc"; cat "$work/out"; }
grep -qx "remove macbookair6-cs4208/$v --all" "$STUB_DKMS_LOG" && ok "--remove calls dkms remove" || bad "--remove did not call dkms remove"
[ ! -d "$work/src/macbookair6-cs4208-$v" ] && ok "--remove deletes the source copy" || bad "source copy left"
export STUB_DKMS_STATUS="macbookair6-cs4208/0.1.2, 7.0.0-44-generic, x86_64: installed"
run "" --remove
[ "$rc" -eq 1 ] && grep -qF "not a development build" "$work/out" && ok "--remove refuses a release" || bad "--remove did not refuse a release (rc=$rc)"
grep -q "^remove" "$STUB_DKMS_LOG" && bad "dkms remove called for a release" || ok "release left alone"
exit $fail
