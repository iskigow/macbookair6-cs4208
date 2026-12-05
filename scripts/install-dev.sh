#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Installs a development build of the driver straight from source, so that
# unreleased code (main or a pull request) can be tested without a release.
#
#   scripts/install-dev.sh main          the current main branch
#   scripts/install-dev.sh pr <N>        pull request <N> of this repository
#   scripts/install-dev.sh <git ref>     any commit, branch or tag
#   scripts/install-dev.sh --remove      remove an installed development build
#
# The build is installed with DKMS under its own version, <VERSION>-dev.g<commit>
# (e.g. 0.1.3-dev.g1a2b3c4), so it is never mistaken for a release. Only the
# copy extracted to /usr/src gets that version; nothing in the checkout
# changes. It refuses to run while any version of the driver is installed
# and prints the commands to remove it. Run it from a clone of this
# repository; it asks for sudo for the DKMS steps.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
pkg=macbookair6-cs4208
srcdir=${INSTALL_DEV_SRCDIR:-/usr/src}
remote=${INSTALL_DEV_REMOTE:-origin}

die() { echo "$*" >&2; exit 1; }
usage() { sed -n '4,/^set -u$/p' "$0" | sed '$d; s/^# \{0,1\}//'; }
g() { git -C "$here" "$@"; }

installed() { # versions of the package known to DKMS, one per line
	# "pkg/ver, kernel, arch: installed" or "pkg/ver: added"
	dkms status 2>/dev/null | sed -n "s|^$pkg/\([^,:]*\)[,:].*|\1|p" | sort -u
}

dev_version() { # <commit> -> <VERSION of that commit>-dev.g<sha7>
	local v
	v=$(g show "$1:VERSION" 2>/dev/null) || die "no VERSION file in $1"
	[[ $v =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "VERSION in $1 is not x.y.z: '$v'"
	echo "$v-dev.g$(g rev-parse --short=7 "$1")"
}

resolve() { # <ref> -> commit; a branch name means the remote's branch
	g rev-parse --verify -q "$remote/$1^{commit}" ||
		g rev-parse --verify -q "$1^{commit}"
}

warning() {
	cat <<'EOF'
==============================================================================
 DEVELOPMENT BUILD - not a release.
 This is untested code and may break audio on this machine.
 Installing a development build is entirely at your own risk. Make sure you
 understand what it contains. Pull requests from third parties and modified
 forks are not reviewed by the maintainer, who cannot guarantee their safety
 and cannot be held liable for any damage they cause.
==============================================================================
EOF
}

remove_dev() {
	local v found=0
	for v in $(installed); do
		case "$v" in
		*-dev.g*)
			found=1
			echo "removing development build $pkg/$v"
			sudo dkms remove "$pkg/$v" --all || die "dkms remove failed"
			sudo rm -rf "${srcdir:?}/$pkg-$v"
			;;
		*) echo "$pkg/$v is not a development build; remove it as described in the README." >&2 ;;
		esac
	done
	[ $found -eq 1 ] || die "No development build installed (not a development build: nothing removed)."
	echo "Done. To go back to a release, install it with the commands in the README."
}

case "${1:-}" in
-h|--help|"") usage; exit 0 ;;
--remove) remove_dev; exit 0 ;;
--print-version)
	sha=$(resolve "${2:-HEAD}") || die "unknown ref: ${2:-}"
	dev_version "$sha"; exit 0 ;;
pr)
	[[ ${2:-} =~ ^[0-9]+$ ]] || die "usage: $0 pr <number>"
	g fetch -q "$remote" "pull/$2/head" || die "cannot fetch pull request $2 from $remote"
	sha=$(g rev-parse FETCH_HEAD); what="pull request #$2" ;;
*)
	g fetch -q "$remote" 2>/dev/null
	sha=$(resolve "$1") || die "unknown ref: $1"
	what=$1 ;;
esac

g fetch -q --tags "$remote" main 2>/dev/null
main=$remote/main
g rev-parse --verify -q "$main" >/dev/null || main=main
# What to compare with: a commit already on main is compared with the last
# release before it (what is not released yet); anything else with main.
if g merge-base --is-ancestor "$sha" "$main" 2>/dev/null &&
	rel=$(g describe --tags --abbrev=0 --match 'v[0-9]*' "$sha" 2>/dev/null); then
	base=$rel; since="since the last release $rel"
else
	base=$main; since="against the current main ($main)"
fi

inst=$(installed)
if [ -n "$inst" ]; then
	echo "Another version of the driver is installed. Remove it first:" >&2
	for v in $inst; do
		case "$v" in
		*-dev.g*) echo "  scripts/install-dev.sh --remove" >&2 ;;
		*) echo "  sudo dkms remove $pkg/$v --all && sudo rm -r $srcdir/$pkg-$v" >&2 ;;
		esac
	done
	exit 1
fi

ver=$(dev_version "$sha") || exit 1
warning
if [ "${1:-}" = pr ]; then
	echo " Building a pull request runs that pull request's code as root and inside"
	echo " the kernel. Only install pull requests of this repository that you were"
	echo " asked to test."
	echo
fi
printf 'Press Enter after reading the warning (Ctrl-C to abort): '
read -r _ || die "Aborted, nothing installed."
echo
echo "About to install $what ($(g rev-parse --short=7 "$sha")) as $pkg/$ver."
echo "Commits $since:"
# text from the ref is shown without terminal control characters
log=$(g log --format='  %h %an: %s' "$base..$sha" | tr -d '\000-\010\013-\037\177')
echo "${log:-  (none)}"
echo "Changed files $since:"
stat=$(g diff --stat "$base...$sha")
echo "${stat:-  (none)}" | sed 's/^/  /'
echo
while :; do
	printf 'Type "diff" to read the full diff, "yes" to install, anything else to abort: '
	read -r answer || answer=
	case "$answer" in
	diff) g -c color.ui=auto diff "$base...$sha" ;;
	yes) break ;;
	*) die "Aborted, nothing installed." ;;
	esac
done

dest=$srcdir/$pkg-$ver
[ -e "$dest" ] && die "$dest already exists; remove it first."
g archive --prefix="$pkg-$ver/" "$sha" | sudo tar -x -C "$srcdir" || die "extracting the sources failed"
sudo sed -i "s/^PACKAGE_VERSION=.*/PACKAGE_VERSION=\"$ver\"/" "$dest/dkms.conf" ||
	die "cannot set the version in $dest/dkms.conf"
if ! sudo dkms install "$pkg/$ver"; then
	sudo dkms remove "$pkg/$ver" --all >/dev/null 2>&1
	sudo rm -rf "${dest:?}"
	die "dkms install failed (see the messages above); nothing is left installed."
fi
echo
echo "Installed development build $pkg/$ver. Reboot (or reload the driver) to use it."
echo "To go back: scripts/install-dev.sh --remove, then install a release as in the README."
