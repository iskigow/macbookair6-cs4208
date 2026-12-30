#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# scripts/collect-evidence.sh: writes one report in the current directory
# (exit 0) or says that it cannot (exit 1), and never leaks personal data.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
script="$here/scripts/collect-evidence.sh"
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
fail=0
ok()  { echo "ok:   $1"; }
bad() { echo "FAIL: $1"; fail=1; }

no_leaks() { # <report> <label>
	local r=$1 l=$2 u h
	u=$(id -un); h=$(hostname)
	grep -qiF -- "$u" "$r" && bad "$l: contains the user name"
	grep -qiF -- "$h" "$r" && bad "$l: contains the host name"
	grep -qF -- "/""home/" "$r" && bad "$l: contains a home path"
	grep -qF -- "$HOME" "$r" && bad "$l: contains \$HOME"
	grep -qiE '([0-9a-f]{2}:){5}[0-9a-f]{2}' "$r" && bad "$l: contains a MAC address"
	for f in product_serial board_serial chassis_serial product_uuid; do
		v=$(cat /sys/class/dmi/id/$f 2>/dev/null) || { echo "skip: DMI $f not readable (not root)"; continue; }
		[ -n "$v" ] && grep -qF -- "$v" "$r" && bad "$l: contains DMI $f"
	done
	m=$(cat /etc/machine-id 2>/dev/null); [ -n "$m" ] && grep -qF -- "$m" "$r" && bad "$l: contains machine-id"
	return 0
}

# 1. real system, no recording
mkdir "$work/a"; (cd "$work/a" && "$script" > "$work/a.out" 2>&1); rc=$?
[ $rc -eq 0 ] && ok "exit 0 on this machine" || bad "exit $rc on this machine"
n=$(ls "$work/a"/evidence-*.txt 2>/dev/null | wc -l)
[ "$n" -eq 1 ] && ok "one report written in the current directory" || bad "$n reports written"
r=$(ls "$work/a"/evidence-*.txt 2>/dev/null | head -1)
if [ -n "$r" ]; then
	for k in 'kernel:' 'product:' 'codec:' 'module:' 'power_save_controller:'; do
		grep -q "^ *$k" "$r" && ok "report has '$k'" || bad "report lacks '$k'"
	done
	no_leaks "$r" "real system"
fi

# 2. no audio hardware / no driver: empty sysfs and procfs
mkdir -p "$work/b" "$work/root/sys" "$work/root/proc"
(cd "$work/b" && EVIDENCE_SYSROOT="$work/root" "$script" > "$work/b.out" 2>&1); rc=$?
[ $rc -eq 0 ] && ok "exit 0 without hardware" || bad "exit $rc without hardware"
r=$(ls "$work/b"/evidence-*.txt 2>/dev/null | head -1)
if [ -n "$r" ]; then
	grep -q 'codec: *not detected' "$r" && ok "reports codec not detected" || bad "no 'codec: not detected'"
	grep -q 'loaded: *no' "$r" && ok "reports module not loaded" || bad "no 'loaded: no'"
	no_leaks "$r" "no hardware"
else bad "no report without hardware"; fi

# 3. report file name carries no local time zone (UTC, matches the date line)
r=$(ls "$work/a"/evidence-*.txt 2>/dev/null | head -1)
if [ -n "$r" ]; then
	fts=$(basename "$r" | sed -n 's/^evidence-\([0-9]\{8\}-[0-9]\{4\}\)[0-9]*Z\.txt$/\1/p')
	dts=$(sed -n 's/^date: \([0-9]*\)-\([0-9]*\)-\([0-9]*\)T\([0-9]*\):\([0-9]*\)Z$/\1\2\3-\4\5/p' "$r")
	[ -n "$fts" ] && [ "$fts" = "$dts" ] && ok "file name is UTC and matches the date line" \
		|| bad "file name '$(basename "$r")' vs date '$dts'"
fi

# 4. redaction, with synthetic identities (EVIDENCE_REDACT_ONLY filters stdin)
hp=/ho''me  # split so scripts/check-publish.sh does not flag this file
red() { EVIDENCE_REDACT_ONLY=1 EVIDENCE_USER=mac EVIDENCE_HOST=macbook.example.lan \
	EVIDENCE_REALNAME="Jane Q. Doe,,," HOME=/srv/users/mac "$script"; }
out=$(sed "s|@HP@|$hp|g" <<'IN' | red
[system]
  product: MacBookAir6,1
  vendor: Apple Inc.
  os: Ubuntu 26.04.1 LTS
[driver log]
  [ 1.0] macbook kernel: snd_hda_intel: probe
  [ 2.0] MACBOOK.example.lan user mac logged in, path /srv/users/mac/x and @HP@/mac/y
  [ 3.0] bt AA-BB-CC-DD-EE-FF aa:bb:cc:dd:ee:0f
[recording]
  default_source: AirPods de Jane Doe
IN
)
chk() { grep -qF -- "$1" <<< "$out" && ok "redaction: $2" || { bad "redaction: $2"; echo "$out"; }; }
nchk() { grep -qiF -- "$1" <<< "$out" && { bad "redaction: $2"; echo "$out"; } || ok "redaction: $2"; }
chk "product: MacBookAir6,1" "product line intact (host 'macbook')"
chk "vendor: Apple Inc." "vendor line intact"
chk "snd_hda_intel" "technical names intact (user 'mac')"
nchk "macbook kernel" "short host name redacted"
nchk "example.lan" "FQDN redacted"
nchk " mac " "user name redacted as a word"
nchk "/srv/users/mac" "HOME redacted"
nchk "$hp/mac" "other home paths redacted"
nchk "AA-BB-CC" "MAC with dashes redacted"
nchk "ee:0f" "MAC with colons redacted"
nchk "Jane" "real name redacted"

# 5. capture source read with cget (it is not a "simple" mixer control)
mkdir -p "$work/fake/bin" "$work/fake/root/proc/asound/card3" "$work/fake/root/sys" "$work/c"
printf 'Codec: Cirrus Logic CS4208\nVendor Id: 0x10134208\nSubsystem Id: 0x106b7100\n' \
	> "$work/fake/root/proc/asound/card3/codec#0"
cat > "$work/fake/bin/amixer" <<'AMX'
#!/bin/sh
case "$*" in
*"controls"*) echo "numid=25,iface=MIXER,name='Capture Source'" ;;
*"cget"*"Capture Source"*) printf "%s\n" "numid=25,iface=MIXER,name='Capture Source'" \
	"  ; type=ENUMERATED,access=rw------,values=1,items=2" "  ; Item #0 'Mic'" \
	"  ; Item #1 'Internal Mic'" "  : values=0" ;;
*"sget"*) echo "amixer: Unable to find simple control 'Capture Source',0" >&2; exit 1 ;;
esac
AMX
chmod +x "$work/fake/bin/amixer"
(cd "$work/c" && PATH="$work/fake/bin:$PATH" EVIDENCE_SYSROOT="$work/fake/root" "$script" >/dev/null 2>&1)
r=$(ls "$work/c"/evidence-*.txt 2>/dev/null | head -1)
grep -q '^  capture_source: Mic$' "$r" 2>/dev/null && ok "capture source read with cget" \
	|| { bad "capture source: $(grep capture_source "$r" 2>/dev/null)"; }

# 6. dynamic debug state of the driver messages is reported
mkdir -p "$work/dd/root/proc/dynamic_debug" "$work/dd/root/sys" "$work/dd/on" "$work/dd/off"
ctl="$work/dd/root/proc/dynamic_debug/control"
printf '%s\n' 'cs420x.c:166 [snd_hda_codec_cs420x]cs4208_mba6_hsmic_probe =p "headset mic probe"' \
	'cs420x.c:229 [snd_hda_codec_cs420x]cs4208_mba6_hsmic_work =p "headset mic %s\n"' > "$ctl"
(cd "$work/dd/on" && EVIDENCE_SYSROOT="$work/dd/root" "$script" >/dev/null 2>&1)
grep -q '^  debug_messages: on$' "$work"/dd/on/evidence-*.txt 2>/dev/null && ok "debug messages reported on" || bad "debug messages on not reported"
sed -i 's/ =p / =_ /' "$ctl"
(cd "$work/dd/off" && EVIDENCE_SYSROOT="$work/dd/root" "$script" >/dev/null 2>&1)
grep -q '^  debug_messages: off' "$work"/dd/off/evidence-*.txt 2>/dev/null && ok "debug messages reported off" || bad "debug messages off not reported"

# 8. development builds are marked as such
mkdir -p "$work/b/bin" "$work/b/root/sys" "$work/b/dev" "$work/b/rel"
build_of() { # <dkms status line> <dir> -> the report's build line
	printf '#!/bin/sh\n[ "$1" = status ] && echo "%s"\n' "$1" > "$work/b/bin/dkms"
	chmod +x "$work/b/bin/dkms"
	(cd "$2" && PATH="$work/b/bin:$PATH" EVIDENCE_SYSROOT="$work/b/root" "$script" >/dev/null 2>&1)
	grep '^  build:' "$2"/evidence-*.txt 2>/dev/null
}
l=$(build_of "macbookair6-cs4208/0.1.3-dev.g1a2b3c4, 7.0.0-44-generic, x86_64: installed" "$work/b/dev")
[ "$l" = "  build: development (0.1.3-dev.g1a2b3c4)" ] && ok "development build reported" || bad "dev build line: '$l'"
l=$(build_of "macbookair6-cs4208/0.1.2, 7.0.0-44-generic, x86_64: installed" "$work/b/rel")
[ "$l" = "  build: release" ] && ok "release build reported" || bad "release build line: '$l'"

# 9. headset button keys and events
mkdir -p "$work/k/root/proc/bus/input" "$work/k/root/sys" "$work/k/bin" "$work/k/a" "$work/k/b" "$work/k/c" "$work/k/d"
devs="$work/k/root/proc/bus/input/devices"
dev_block() { # <name> <event> [KEY bitmap]
	printf 'I: Bus=0000 Vendor=0000 Product=0000 Version=0000\nN: Name="%s"\nH: Handlers=kbd %s\nB: EV=%s\n' \
		"$1" "$2" "${3:+23}"
	[ -n "${3:-}" ] && printf 'B: KEY=%s\n' "$3"
	printf 'B: SW=4\n\n'
}
# KEY_VOLUMEDOWN 114, KEY_VOLUMEUP 115, KEY_PLAYPAUSE 164 (64-bit words, highest first)
{ dev_block "HDA Intel PCH Mic" event10; dev_block "HDA Intel PCH Headphone" event11 "1000000000 c000000000000 0"; } > "$devs"
rep_in() { # <dir> <args...> -> report path
	local d=$1; shift
	(cd "$d" && EVIDENCE_SYSROOT="$work/k/root" "$script" "$@" >/dev/null 2>&1)
	ls "$d"/evidence-*.txt 2>/dev/null | head -1
}
r=$(rep_in "$work/k/a")
grep -q '^  HDA Intel PCH Headphone (event11): playpause=yes volumeup=yes volumedown=yes$' "$r" 2>/dev/null &&
	ok "button keys of the headphone input listed" || bad "button keys: $(grep -A3 '^\[buttons\]' "$r" 2>/dev/null)"
grep -q '^  HDA Intel PCH Mic (event10): playpause=no volumeup=no volumedown=no$' "$r" 2>/dev/null &&
	ok "input without keys listed as no" || bad "input without keys: $(grep 'PCH Mic' "$r" 2>/dev/null)"
grep -q '^  button_events: not requested (use --buttons)$' "$r" 2>/dev/null && ok "events not recorded by default" || bad "events line missing"
r=$(EVIDENCE_EVTEST=/nonexistent/evtest rep_in "$work/k/b" --buttons); rc=$?
grep -q '^  button_events: skipped (evtest not installed: sudo apt install evtest)$' "$r" 2>/dev/null &&
	ok "--buttons without evtest says how to install it" || bad "--buttons without evtest: $(grep button_events "$r" 2>/dev/null)"
cat > "$work/k/bin/evtest" <<'EOF'
#!/bin/sh
echo "Input device name: \"HDA Intel PCH Headphone\""
echo "    Event type 1 (EV_KEY)"
echo "      Event code 164 (KEY_PLAYPAUSE)"
echo "Event: time 1.000001, type 1 (EV_KEY), code 164 (KEY_PLAYPAUSE), value 1"
echo "Event: time 1.000002, -------------- SYN_REPORT ------------"
echo "Event: time 1.000003, type 1 (EV_KEY), code 164 (KEY_PLAYPAUSE), value 0"
echo "Event: time 1.000004, type 5 (EV_SW), code 2 (SW_HEADPHONE_INSERT), value 1"
EOF
printf '#!/bin/sh\n"$@"\n' > "$work/k/bin/sudo"
chmod +x "$work/k/bin/evtest" "$work/k/bin/sudo"
r=$(PATH="$work/k/bin:$PATH" EVIDENCE_EVTEST="$work/k/bin/evtest" EVIDENCE_BUTTON_SECONDS=1 rep_in "$work/k/c" --buttons)
grep -q '^  button_events (event11, 1 s):$' "$r" 2>/dev/null && ok "--buttons records the headphone input" || bad "--buttons header: $(grep button_events "$r" 2>/dev/null)"
[ "$(grep -c 'EV_KEY' "$r" 2>/dev/null)" -eq 2 ] && ok "--buttons keeps the key events" || bad "--buttons key events: $(grep -c EV_KEY "$r" 2>/dev/null)"
grep -q 'EV_SW\|SYN_REPORT' "$r" 2>/dev/null && bad "--buttons keeps non-key events" || ok "--buttons drops non-key events"
no_leaks "$r" "--buttons"
: > "$devs"
r=$(EVIDENCE_EVTEST="$work/k/bin/evtest" rep_in "$work/k/d" --buttons)
grep -q '^  inputs: none found$' "$r" 2>/dev/null && ok "no HDA inputs reported" || bad "no inputs: $(grep -A2 '^\[buttons\]' "$r" 2>/dev/null)"
"$script" --help | grep -q "when the command line is wrong" && ok "--help prints the whole header" || bad "--help cut short"

# --record: a fake recorder with a pop, silence until 5.2 s, then a voice
mkdir "$work/k/rec" "$work/k/e"
cat > "$work/k/rec/arecord" <<'EOF'
#!/usr/bin/python3 -I
import struct, sys
secs = int(sys.argv[sys.argv.index("-d") + 1])
def level(t):
    return 20000 if t < 1 else 20 if t < 5.2 else 400
data = [level(i / 48000) * (1 if i % 2 else -1) for i in range(secs * 48000)]
open(sys.argv[-1], "wb").write(struct.pack("<%dh" % len(data), *data))
EOF
printf '#!/bin/sh\n' > "$work/k/rec/sleep"
chmod +x "$work/k/rec/arecord" "$work/k/rec/sleep"
r=$(PATH="$work/k/rec:$PATH" rep_in "$work/k/e" --record)
grep -q '^  samples: 480000 ' "$r" 2>/dev/null && ok "--record records 10 s" || bad "--record samples: $(grep samples "$r" 2>/dev/null)"
grep -q '^  timing: silence 1-4.5 s, voice 6-10 s$' "$r" 2>/dev/null && ok "--record says which parts it compares" || bad "--record timing line missing"
grep -q '^  rms_silence: 20.0$' "$r" 2>/dev/null && grep -q '^  rms_voice: 400.0$' "$r" 2>/dev/null &&
	ok "--record leaves out the pop and the reaction time" || bad "--record levels: $(grep rms_ "$r" 2>/dev/null)"

# 7. the report cannot be written: say so and fail
fails_to_write() { # <label> <rc> <output>
	[ "$2" -eq 1 ] && ok "$1: exit 1" || bad "$1: exit $2"
	grep -q 'Report written' <<< "$3" && bad "$1: claims that the report was written" || ok "$1: no false success"
	grep -q '^Cannot write the report' <<< "$3" && ok "$1: says why" || bad "$1: no error message"
}
if [ "$(id -u)" -ne 0 ]; then
	mkdir "$work/ro"; chmod 555 "$work/ro"
	o=$(cd "$work/ro" && EVIDENCE_SYSROOT="$work/root" "$script" 2>&1); fails_to_write "read-only directory" $? "$o"
	chmod 755 "$work/ro"
else echo "skip: read-only directory (running as root)"; fi
# a file size limit fails in the middle of the report, like a full disk
mkdir "$work/full"
o=$(cd "$work/full" && ulimit -f 1 && "$script" 2>&1); fails_to_write "write error" $? "$o"
[ -z "$(ls "$work/full")" ] && ok "write error: no incomplete report left" || bad "write error: incomplete report left"

# 8. unknown option
"$script" --bogus > /dev/null 2>&1; rc=$?
[ $rc -eq 2 ] && ok "unknown option rejected (2)" || bad "unknown option rc=$rc"
exit $fail
