#!/bin/bash
# Run every QEMU test script against the current build and summarise.
#
#   bash tools/run_regression.sh OUTDIR [suite...]
#   SMP=4 bash tools/run_regression.sh OUTDIR     (v5.6: every VM with 4 cores)
#
# v5.6: the owner froze the Desktop Edition at v5.5 (and the Pi-hole
# edition at pihole-v2.0): the default suites are the Server Edition's
# (make BUILD=build-server SERVER=1):
#   server srvweb vm lan grow srvprog srvmem8g srvnet srvboot srvsmp srvmem srvswap
#   srvupgrade (server-v5.6's image updated to this build; SRV_OLD=IMG for another)
#   sata volumes wcache (v5.7: SATA disks, volumes on more disks, the write cache)
# and by name only: vmstation containers (VM Station, Container Manager:
# QEMU's -cpu EPYC, and the internet for containers)
# The Desktop Edition's suites still run by name, against build/smolos.img:
#   smoke libc proc fs kill mem8g install users net web https webpages
#   vmdesk growdesk upgrade ssh sftp share account browser browser2 (and pihole)
# Each suite gets OUTDIR/<suite>/ with screenshots, serial.log,
# driver.log and host.log; OUTDIR/summary.txt lists PASS / FAIL with the
# reason. A suite fails when the driver stops on an error (a "wait" that
# never matched, QMP trouble), when the serial log shows a kernel fault /
# panic, or when one of the suite's own checks below fails. Suites that
# use the same host ports run one after another; the rest run in
# parallel (at most 4 VMs at a time, 2 with SMP above 2: multi-threaded
# TCG gives each virtual core a host thread).
#
# Needs: qemu-system-x86_64, python3 (Pillow), curl, openssl, smbclient,
# ssh + sshpass, node with playwright (server, srvweb).
set -u
top=$(cd "$(dirname "$0")/.." && pwd)
export SMOLOS_TOP=$top
OUT=${1:?usage: run_regression.sh OUTDIR [suite...]}
shift
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
# v5.6: the number of virtual cores of every VM (tools/qemu_drive.py reads SMOLOS_SMP)
SMP=${SMP:-1}
export SMOLOS_SMP=$SMP
MAXVMS=4
[ "$SMP" -gt 2 ] && MAXVMS=2
ALL="server srvweb vm lan grow srvprog srvmem8g srvnet srvboot srvsmp srvmem srvswap srvupgrade sata volumes wcache"
SUITES=${*:-$ALL}
IMG=$top/build/smolos.img
ISO=$top/build/smolos.iso
SIMG=$(ls "$top"/build-server/smolos-*-server.img 2>/dev/null | head -1)
DRIVE="python3 $top/tools/qemu_drive.py"
: > "$OUT/summary.txt"
echo "SMP=$SMP (virtual cores per VM)" > "$OUT/smp.txt"

result() {   # suite PASS|FAIL reason
    printf '%-9s %s %s\n' "$1" "$2" "$3" | tee -a "$OUT/summary.txt"
}
kernel_ok() {   # serial log free of kernel faults
    ! grep -qE "KERNEL PANIC|panic:|\[fault\] kernel|double fault|triple|\[net\] BUG" "$1"
}
run() {   # suite image script [driver args...]
    local s=$1 img=$2 script=$3; shift 3
    mkdir -p "$OUT/$s"
    if $DRIVE "$img" "$OUT/$s" "$script" "$@" > "$OUT/$s/driver.log" 2>&1; then return 0; fi
    return 1
}
check() {   # suite driver_rc [extra condition command]
    local s=$1 rc=$2; shift 2
    local log=$OUT/$s/serial.log
    if [ "$rc" != 0 ]; then result "$s" FAIL "driver: $(grep -E 'Error|error' "$OUT/$s/driver.log" | tail -1 | cut -c1-150)"; return; fi
    if ! kernel_ok "$log"; then result "$s" FAIL "kernel fault in serial.log"; return; fi
    if [ $# -gt 0 ] && ! "$@"; then result "$s" FAIL "suite check: $*"; return; fi
    result "$s" PASS ""
}
want() { grep -q -- "$2" "$OUT/$1/$3"; }
wantn() { [ "$(grep -c -- "$2" "$OUT/$1/$3")" -ge "$4" ]; }

suite_smoke()   { cp "$IMG" "$OUT/smoke.img"; run smoke "$OUT/smoke.img" "$top/tools/qemu_smoke.txt"; check smoke $?; }
suite_libc()    { cp "$IMG" "$OUT/libc.img"; run libc "$OUT/libc.img" "$top/tools/qemu_libc.txt"; check libc $? want libc ", 0 failed" serial.log; }
suite_proc()    { cp "$IMG" "$OUT/proc.img"; run proc "$OUT/proc.img" "$top/tools/qemu_proc.txt"; check proc $?; }
suite_fs()      { cp "$IMG" "$OUT/fs.img"; run fs "$OUT/fs.img" "$top/tools/qemu_fs.txt"; check fs $? want fs ", 0 failed" serial.log; }
suite_kill()    { cp "$IMG" "$OUT/kill.img"; run kill "$OUT/kill.img" "$top/tools/qemu_kill.txt"; check kill $?; }
suite_mem8g()   { cp "$IMG" "$OUT/mem8g.img"; run mem8g "$OUT/mem8g.img" "$top/tools/qemu_libc.txt" --mem 8192; check mem8g $? want mem8g ", 0 failed" serial.log; }
suite_install() {
    rm -f "$OUT/inst.img"; truncate -s 64M "$OUT/inst.img"
    run install "$OUT/inst.img" "$top/tools/qemu_install.txt" --cdrom "$ISO" --boot d; local r=$?
    [ $r = 0 ] && { run install_firstboot "$OUT/inst.img" "$top/tools/qemu_firstboot.txt"; r=$?; }
    [ $r = 0 ] && { run install_login "$OUT/inst.img" "$top/tools/qemu_login.txt"; r=$?; }
    check install $r
}
suite_net() {
    local d=$OUT/net-host; mkdir -p "$d"
    head -c 2000000 /dev/urandom > "$d/big.bin"; echo "hello from the host" > "$d/hello.txt"
    (cd "$d" && exec python3 -m http.server 8000 > http.log 2>&1) & local hp=$!
    python3 "$top/tools/ntpserver.py" 1123 --forge > "$d/ntp.log" 2>&1 & local np=$!
    sleep 1
    cp "$IMG" "$OUT/net.img"
    run net "$OUT/net.img" "$top/tools/qemu_net.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80"; local r=$?
    kill $hp $np 2>/dev/null
    check net $r net_clock_ok
}
# v5.5: the time server answers twice falsely first (tools/ntpserver.py --forge): the clock is set to this year all the same
net_clock_ok() { want net "clock set from" serial.log && ! grep -q -- "-> 203[12]-" "$OUT/net/serial.log"; }
suite_web() {
    cp "$IMG" "$OUT/web.img"
    run web "$OUT/web.img" "$top/tools/qemu_web.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80,hostfwd=tcp:127.0.0.1:18081-:8080"
    check web $? wantn web "home 200" host.log 1
}
suite_webpages() {
    # the web test site into C:\www, then Chromium against both servers
    cp "$IMG" "$OUT/webpages.img"
    local args=(www/) d f
    while IFS= read -r d; do args+=("www/${d#./}/"); done < <(cd "$top/tools/websuite" && find . -mindepth 1 -type d | sort)
    while IFS= read -r f; do args+=("www/${f#./}=$top/tools/websuite/${f#./}"); done < <(cd "$top/tools/websuite" && find . -type f | sort)
    python3 "$top/tools/fatput.py" "$OUT/webpages.img" "${args[@]}" > /dev/null
    run webpages "$OUT/webpages.img" "$top/tools/qemu_webpages.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80,hostfwd=tcp:127.0.0.1:10443-:443"
    check webpages $? want webpages "web_pages_check: [0-9]* passed, 0 failed" pages.txt
}
suite_pihole() {
    # the Pi-hole edition (make BUILD=build-pihole PIHOLE=1): its admin web UI
    local pimg; pimg=$(ls "$top"/build-pihole/smolos-*-pihole.img 2>/dev/null | head -1)
    if [ -z "$pimg" ]; then result pihole FAIL "build-pihole/*.img missing (make BUILD=build-pihole PIHOLE=1)"; return; fi
    cp "$pimg" "$OUT/pihole.img"
    run pihole "$OUT/pihole.img" "$top/tools/qemu_pihole.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18088-:80,hostfwd=udp:127.0.0.1:15353-:53"
    check pihole $? want pihole "pihole_check: [0-9]* passed, 0 failed" checks.txt
}
suite_server() {
    # v5.5: the Server edition (make BUILD=build-server SERVER=1): set up and
    # used from headless Chromium, ports 5000/5001 forwarded as they are
    local simg; simg=$(ls "$top"/build-server/smolos-*-server.img 2>/dev/null | head -1)
    if [ -z "$simg" ]; then result server FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    cp "$simg" "$OUT/server.img"
    run server "$OUT/server.img" "$top/tools/qemu_server.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:5000-:5000,hostfwd=tcp:127.0.0.1:5001-:5001"
    check server $? want server "server_ui_check: [0-9]* passed, 0 failed" ui.txt
}
suite_vm() {
    # v5.5: the Server edition as a Proxmox VM would run it: the QEMU guest
    # agent over virtio-serial (addresses, fsfreeze, guest-shutdown) and the
    # ACPI power button (QMP system_powerdown); two boots, tools/test_vm.py
    local simg; simg=$(ls "$top"/build-server/smolos-*-server.img 2>/dev/null | head -1)
    if [ -z "$simg" ]; then result vm FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    cp "$simg" "$OUT/vm.img"; mkdir -p "$OUT/vm"
    python3 "$top/tools/test_vm.py" "$OUT/vm.img" "$OUT/vm" > "$OUT/vm/driver.log" 2>&1; local r=$?
    cat "$OUT/vm/agent-serial.log" "$OUT/vm/button-serial.log" > "$OUT/vm/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result vm FAIL "$(grep -m1 '^FAIL' "$OUT/vm/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check vm 0 want vm "test_vm: [0-9]* passed, 0 failed" checks.txt
}
suite_lan() {
    # v5.5: the Server edition on a LAN without a DHCP server: the fallback
    # address, mDNS (with a name conflict), then a DHCP server appearing;
    # tools/test_lan.py is the rest of the LAN, in raw Ethernet frames
    local simg; simg=$(ls "$top"/build-server/smolos-*-server.img 2>/dev/null | head -1)
    if [ -z "$simg" ]; then result lan FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    cp "$simg" "$OUT/lan.img"; mkdir -p "$OUT/lan"
    python3 "$top/tools/test_lan.py" "$OUT/lan.img" "$OUT/lan" > "$OUT/lan/driver.log" 2>&1; local r=$?
    if [ $r != 0 ]; then result lan FAIL "$(grep -m1 '^FAIL' "$OUT/lan/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check lan 0 want lan "test_lan: [0-9]* passed, 0 failed" checks.txt
}
suite_grow() {
    # v5.5: C: grows over a disk that was made bigger (a new server by
    # itself; when asked, also from the web admin in Chromium; after a
    # power cut in the middle); tools/test_grow.py checks the files on the host
    local simg; simg=$(ls "$top"/build-server/smolos-*-server.img 2>/dev/null | head -1)
    if [ -z "$simg" ]; then result grow FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    mkdir -p "$OUT/grow"
    python3 "$top/tools/test_grow.py" "$simg" "$OUT/grow" > "$OUT/grow/driver.log" 2>&1; local r=$?
    cat "$OUT"/grow/*/serial.log > "$OUT/grow/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result grow FAIL "$(grep -m1 '^FAIL' "$OUT/grow/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check grow 0 want grow "test_grow: [0-9]* passed, 0 failed" checks.txt
}
suite_vmdesk() {
    # v5.5: the guest agent, the power button and "update" (over SSH) on
    # the Desktop Edition's image: tools/test_vm.py ... desktop
    cp "$IMG" "$OUT/vmdesk.img"; mkdir -p "$OUT/vmdesk"
    python3 "$top/tools/test_vm.py" "$OUT/vmdesk.img" "$OUT/vmdesk" desktop > "$OUT/vmdesk/driver.log" 2>&1; local r=$?
    cat "$OUT"/vmdesk/*/serial.log > "$OUT/vmdesk/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result vmdesk FAIL "$(grep -m1 '^FAIL' "$OUT/vmdesk/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check vmdesk 0 want vmdesk "test_vm: [0-9]* passed, 0 failed" checks.txt
}
suite_growdesk() {
    # v5.5: C: over a bigger disk on the Desktop Edition: never by itself,
    # "disk grow" + "restart" (over SSH), a power cut: tools/test_grow.py ... desktop
    mkdir -p "$OUT/growdesk"
    python3 "$top/tools/test_grow.py" "$IMG" "$OUT/growdesk" desktop > "$OUT/growdesk/driver.log" 2>&1; local r=$?
    cat "$OUT"/growdesk/*/serial.log > "$OUT/growdesk/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result growdesk FAIL "$(grep -m1 '^FAIL' "$OUT/growdesk/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check growdesk 0 want growdesk "test_grow: [0-9]* passed, 0 failed" checks.txt
}
suite_upgrade() {
    # v5.5: a v5.4 disk with accounts and files upgraded with this CD's
    # Repair; Setup asks for F before formatting a C: with files
    local old=$top/versions/v5.4/smolos-xp-v5.4.img
    if [ ! -f "$old" ]; then result upgrade FAIL "versions/v5.4/smolos-xp-v5.4.img missing"; return; fi
    mkdir -p "$OUT/upgrade"
    python3 "$top/tools/test_upgrade.py" "$old" "$ISO" "$OUT/upgrade" > "$OUT/upgrade/driver.log" 2>&1; local r=$?
    cat "$OUT"/upgrade/*/serial.log > "$OUT/upgrade/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result upgrade FAIL "$(grep -m1 '^FAIL' "$OUT/upgrade/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check upgrade 0 want upgrade "test_upgrade: [0-9]* passed, 0 failed" checks.txt
}
suite_https() {
    cp "$IMG" "$OUT/https.img"
    run https "$OUT/https.img" "$top/tools/qemu_https.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80,hostfwd=tcp:127.0.0.1:10443-:443"
    check https $? want https "fuzz_httpsd: all phases passed" fuzz.txt
}
suite_ssh() {
    cp "$IMG" "$OUT/ssh.img"; python3 "$top/tools/fatput.py" "$OUT/ssh.img" --legacy-account Oliver secret > /dev/null
    run ssh "$OUT/ssh.img" "$top/tools/qemu_ssh.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:10022-:22"
    check ssh $?
}
suite_sftp() {
    cp "$IMG" "$OUT/sftp.img"; python3 "$top/tools/fatput.py" "$OUT/sftp.img" --account Oliver secret > /dev/null
    run sftp "$OUT/sftp.img" "$top/tools/qemu_sftp.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:10022-:22"
    check sftp $? sftp_checks
}
sftp_checks() {
    local d=$OUT/sftp
    wantn sftp "round trip OK" host.log 3 && want sftp "scp -O system refused OK" host.log && want sftp "leaked files: 0" host.log &&
    [ "$(grep -c 'rc=1' "$d/host.log")" -ge 5 ] &&
    python3 - "$top/tools" "$OUT/sftp.img" "$d" <<'PY'
import hashlib, sys
sys.path.insert(0, sys.argv[1])
from fat32 import Fat32
fs = Fat32(open(sys.argv[2], 'rb'), 6144)
d = sys.argv[3]
big = open(d + '/big.bin', 'rb').read(); b = open(d + '/tree/sub/b.bin', 'rb').read()
ok = (fs.read_file('/incoming/big.bin') == big and fs.read_file('/incoming/scp.bin') == big and
      fs.read_file('/incoming/o.bin') == big and fs.read_file('/incoming/tree/sub/b.bin') == b and
      fs.read_file('/incoming/otree/sub/b.bin') == b and fs.read_file('/incoming/renamed.bin') == open(d + '/one.bin', 'rb').read() and
      fs.read_file('/incoming/empty.bin') == b'')
print('files on the disk', 'match' if ok else 'DIFFER')
sys.exit(0 if ok else 1)
PY
}
suite_users() {
    # v5.4: two accounts (Oliver Administrator, bob Standard user), log on, off and on again
    cp "$IMG" "$OUT/users.img"
    python3 "$top/tools/fatput.py" "$OUT/users.img" --users "Oliver:adminpw1:admin:share1,bob:bobpw123:standard" > /dev/null
    run users "$OUT/users.img" "$top/tools/qemu_users.txt"
    check users $? users_checks
}
users_checks() {
    local L=$OUT/users/serial.log
    grep -q "login ok, user='bob' (Standard user)" "$L" && grep -q "login ok, user='Oliver' (Administrator)" "$L" &&
    grep -q "\[session\] 'bob' is logging off" "$L" && grep -q "wrong password for 'Oliver'" "$L" &&
    grep -q "access denied: user 1001 may not read /system/users.cfg" "$L" &&
    grep -q "access denied: user 1001 may not write /evil.txt" "$L" &&
    grep -q "access denied: user 1001 may not look /Users/Oliver" "$L" &&
    ! grep -q "listening on port 22" "$L" &&
    python3 - "$top/tools" "$OUT/users.img" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
from fat32 import Fat32
fs = Fat32(open(sys.argv[2], 'rb'), 6144)
notes = fs.read_file('/Users/bob/notes.txt')
ok = notes is not None and b'written by bob' in notes and fs.resolve('/evil.txt')[1] is None
print('users disk', 'ok' if ok else 'WRONG')
sys.exit(0 if ok else 1)
PY
}
suite_share() {
    cp "$IMG" "$OUT/share.img"; python3 "$top/tools/fatput.py" "$OUT/share.img" --account Oliver secret > /dev/null
    cp "$top/tools/fuzz_smbd.py" "$OUT/"
    run share "$OUT/share.img" "$top/tools/qemu_share.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:10445-:445,hostfwd=tcp:127.0.0.1:10022-:22"
    check share $?
}
suite_account() {
    cp "$IMG" "$OUT/account.img"
    python3 "$top/tools/fatput.py" "$OUT/account.img" system/smb/ 'system/smb/smb.cfg:"user=user\nnthash=b1434479bbb865326afc29c9cf0a7d6e\n"' > /dev/null
    run account "$OUT/account.img" "$top/tools/qemu_account.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:10445-:445,hostfwd=tcp:127.0.0.1:10022-:22"
    check account $?
}
testsite() {   # start tools/browser_testsite.py once
    [ -n "${TS_PID:-}" ] && return
    TS=$OUT/testsite; mkdir -p "$TS"
    python3 "$top/tools/browser_testsite.py" "$TS" > "$TS/server.out" 2>&1 & TS_PID=$!
    for i in $(seq 50); do grep -q "test site up" "$TS/server.out" 2>/dev/null && break; sleep 0.2; done
    # optional saved real-world pages for browser2 (TS/hn.html, TS/wiki.html)
    for f in hn.html wiki.html; do [ -f "$top/build/testpages/$f" ] && cp "$top/build/testpages/$f" "$TS/"; done
}
suite_browser() {
    testsite
    cp "$IMG" "$OUT/browser.img"; python3 "$top/tools/fatput.py" "$OUT/browser.img" system/certs/ "system/certs/testca.pem=$TS/ca.pem" > /dev/null
    : > "$TS/requests.log"
    run browser "$OUT/browser.img" "$top/tools/qemu_browser.txt"; local r=$?
    cp "$TS/requests.log" "$OUT/browser/requests.log"
    check browser $r browser_checks
}
browser_checks() {
    local L=$OUT/browser/requests.log
    grep -q '"path": "/form?q=smol+os+test&lang=en&r=2&h=x%26y&go=Search"' "$L" &&
    grep -q '"body": "user=oliver&pw=s3cret&msg=first+line%0D%0Asecond+line%0D%0Athird+line&b=sent"' "$L" &&
    grep -q '"Cookie": "session=abc123"' "$L" &&
    ! grep -q 'other=zz' "$L" &&
    grep -q "loaded http://10.0.2.2:18090/big" "$OUT/browser/serial.log" &&
    python3 - "$top/tools" "$OUT/browser.img" "$TS/img/blue.jpg" <<'PY'
import hashlib, sys
sys.path.insert(0, sys.argv[1])
from fat32 import Fat32
fs = Fat32(open(sys.argv[2], 'rb'), 6144)
# v5.4: downloads go to the user's own folder (demo mode: the account "user")
dl = fs.read_file('/Users/user/Downloads/test-download.bin')
want = hashlib.sha256(hashlib.sha256(b'smolos').digest() * (300 * 1024 // 32)).hexdigest()
ok = hashlib.sha256(dl).hexdigest() == want and fs.read_file('/Users/user/Downloads/blue.jpg') == open(sys.argv[3], 'rb').read()
print('downloads', 'match' if ok else 'DIFFER')
sys.exit(0 if ok else 1)
PY
}
suite_browser2() {
    testsite
    cp "$IMG" "$OUT/browser2.img"; python3 "$top/tools/fatput.py" "$OUT/browser2.img" system/certs/ "system/certs/testca.pem=$TS/ca.pem" > /dev/null
    run browser2 "$OUT/browser2.img" "$top/tools/qemu_browser2.txt"
    check browser2 $? browser2_checks
}
browser2_checks() {
    want browser2 "loaded https://10.0.2.2:18444/" serial.log &&
    # v5.4: "always trust" pinned that one certificate for that one host, in the user's folder
    python3 - "$top/tools" "$OUT/browser2.img" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
from fat32 import Fat32
fs = Fat32(open(sys.argv[2], 'rb'), 6144)
pin = fs.read_file('/Users/user/.browser/10.0.2.2.pin').decode()
ok = pin.startswith('host=10.0.2.2\nsha256=') and len(pin.split('sha256=')[1].strip()) == 64
print('pin', 'ok' if ok else 'WRONG: ' + repr(pin))
sys.exit(0 if ok else 1)
PY
}

# v5.6: the Server Edition without a desktop (tools/test_srv.py): programs,
# 8 GiB, the network services; and the web test site in Chromium
suite_srvpart() {   # suite part
    local s=$1 part=$2
    if [ -z "$SIMG" ]; then result "$s" FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    mkdir -p "$OUT/$s"
    python3 "$top/tools/test_srv.py" "$SIMG" "$OUT/$s" "$part" > "$OUT/$s/driver.log" 2>&1; local r=$?
    cat "$OUT/$s"/*/serial.log > "$OUT/$s/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result "$s" FAIL "$(grep -m1 '^FAIL' "$OUT/$s/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check "$s" 0 want "$s" "test_srv: [0-9]* passed, 0 failed" checks.txt
}
# the released server (SRV_OLD, server-v5.6 by default) updated to this build
# with its update file, uploaded in its web admin: tools/test_srv_upgrade.py
suite_srvupgrade() {
    local old=${SRV_OLD:-$top/versions/server-v5.6/smolos-server-v5.6.img}
    local sup; sup=$(ls "$top"/build-server/smolos-*-server.sup 2>/dev/null | head -1)
    if [ ! -f "$old" ] || [ -z "$sup" ]; then result srvupgrade FAIL "$old or build-server/*.sup missing"; return; fi
    mkdir -p "$OUT/srvupgrade"
    python3 "$top/tools/test_srv_upgrade.py" "$old" "$sup" "$OUT/srvupgrade" > "$OUT/srvupgrade/driver.log" 2>&1; local r=$?
    cat "$OUT"/srvupgrade/*/serial.log > "$OUT/srvupgrade/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result srvupgrade FAIL "$(grep -m1 '^FAIL' "$OUT/srvupgrade/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check srvupgrade 0 want srvupgrade "test_srv_upgrade: [0-9]* passed, 0 failed" checks.txt
}
suite_srvprog()   { suite_srvpart srvprog programs; }
suite_srvmem8g()  { suite_srvpart srvmem8g mem8g; }
suite_srvnet()    { suite_srvpart srvnet net; }
suite_srvboot()   { suite_srvpart srvboot boot; }
suite_srvsmp()    { suite_srvpart srvsmp smp; }
suite_srvmem()    { suite_srvpart srvmem mem; }      # v5.6 Phase 6: 64, 96, 128 and 1024 MiB; memtest; the disk cache
suite_srvswap()   { suite_srvpart srvswap swap; }    # v5.6 Phase 6: the encrypted swap file (1 GiB disk, 96 MiB)
suite_srvweb() {
    # the web test site (tools/websuite) in C:\www of a server whose web
    # servers are switched on in services.cfg; Chromium against both
    if [ -z "$SIMG" ]; then result srvweb FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    cp "$SIMG" "$OUT/srvweb.img"
    local args=(www/) d f
    while IFS= read -r d; do args+=("www/${d#./}/"); done < <(cd "$top/tools/websuite" && find . -mindepth 1 -type d | sort)
    while IFS= read -r f; do args+=("www/${f#./}=$top/tools/websuite/${f#./}"); done < <(cd "$top/tools/websuite" && find . -type f | sort)
    python3 "$top/tools/fatput.py" "$OUT/srvweb.img" "${args[@]}" 'system/services.cfg:"icmp=1\nwebadmin=1\nhttp=1\nhttps=1\n"' > /dev/null
    run srvweb "$OUT/srvweb.img" "$top/tools/qemu_srv_webpages.txt" --nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:18080-:80,hostfwd=tcp:127.0.0.1:10443-:443"
    check srvweb $? want srvweb "web_pages_check: [0-9]* passed, 0 failed" pages.txt
}

# VM Station and Container Manager (docs/VM_STATION.md), by name only (not
# in ALL): they need QEMU's -cpu EPYC (SVM with nested paging) and a long
# time; Alpine's netboot files are downloaded once into tools/.cache, and
# containers needs the internet from inside its VM
suite_vmtest() {   # suite script
    local s=$1 script=$2
    if [ -z "$SIMG" ]; then result "$s" FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    mkdir -p "$OUT/$s"
    python3 "$top/tools/$script" "$SIMG" "$OUT/$s" > "$OUT/$s/driver.log" 2>&1; local r=$?
    if [ $r != 0 ]; then result "$s" FAIL "$(grep -m1 '^FAIL' "$OUT/$s/checks.txt" 2>/dev/null | cut -c1-150)"; return; fi
    check "$s" 0 want "$s" "[0-9]* passed, 0 failed" driver.log
}
suite_vmstation()  { suite_vmtest vmstation test_vmstation.py; }
suite_containers() { suite_vmtest containers test_containers.py; }

# v5.7: disks, volumes and the write cache (docs/STORAGE.md): the server
# on IDE, SATA and q35 disks and 300 GiB ones; volumes on three more disks
# (checked on the host with fsck.exfat); the write cache and a power cut
suite_pytest() {   # suite script
    local s=$1 script=$2
    if [ -z "$SIMG" ]; then result "$s" FAIL "build-server/*.img missing (make BUILD=build-server SERVER=1)"; return; fi
    mkdir -p "$OUT/$s"
    python3 "$top/tools/$script" "$SIMG" "$OUT/$s" > "$OUT/$s/driver.log" 2>&1; local r=$?
    cat "$OUT/$s"/*/serial.log > "$OUT/$s/serial.log" 2>/dev/null
    if [ $r != 0 ]; then result "$s" FAIL "$(grep -m1 '^FAIL' "$OUT/$s/driver.log" 2>/dev/null | cut -c1-150)"; return; fi
    check "$s" 0 want "$s" "passed, 0 failed" driver.log
}
suite_sata()    { suite_pytest sata test_sata.py; }
suite_volumes() { suite_pytest volumes test_volumes.py; }
suite_wcache()  { suite_pytest wcache test_wcache.py; }

# port groups: suites in one group run one after another
declare -A GROUP=( [net]=p80 [web]=p80 [https]=p80 [webpages]=p80 [srvweb]=p80 [ssh]=p22 [sftp]=p22 [share]=p22 [account]=p22 [browser]=ts [browser2]=ts [vmstation]=vms [containers]=vms )
declare -A QUEUE
for s in $SUITES; do
    g=${GROUP[$s]:-$s}
    QUEUE[$g]="${QUEUE[$g]:-} $s"
done
pids=()
for g in "${!QUEUE[@]}"; do
    ( for s in ${QUEUE[$g]}; do "suite_$s"; done; [ -n "${TS_PID:-}" ] && kill "$TS_PID" 2>/dev/null ) &
    pids+=($!)
    while [ "$(jobs -rp | wc -l)" -ge "$MAXVMS" ]; do sleep 2; done
done
wait "${pids[@]}"
echo "----"
sort "$OUT/summary.txt"
! grep -q FAIL "$OUT/summary.txt"
