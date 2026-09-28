#!/bin/bash
# The web admin (user/daemons/webadmind) on a Linux host, under
# AddressSanitizer + UBSan, with the platform layer of tools/daemon_host.c
# (a folder stands for C:\, accounts from SMOL_USERS / none with
# SMOL_NOACCOUNTS), then tools/test_webadmin.py drives it over HTTP and
# HTTPS: setup, sign-in, sessions, CSRF, host names, every API, File
# Station, and a fuzzer. Fails on any failed check or sanitizer report.
#
#   bash tools/test_webadmin.sh [fuzz rounds]
set -u
top=$(cd "$(dirname "$0")/.." && pwd)
B="$top/lib/bearssl"
H="$top/build/hostwa"
mkdir -p "$H"
# BearSSL for the host (shared with test_browser.sh when it is there)
LIB="$top/build/hostbr/libbearssl_host.a"
if [ ! -f "$LIB" ]; then
    mkdir -p "$top/build/hostbr"
    ( cd "$top/build/hostbr" && for f in $(find "$B/src" -name '*.c'); do
        cc -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -I"$B/inc" -I"$B/src" -c "$f" -o "$(echo "$f" | sed "s|$B/src/||; s|/|_|g; s|\.c$|.o|")" &
        while [ "$(jobs -r | wc -l)" -ge 8 ]; do sleep 0.1; done
      done; wait; ar rcs libbearssl_host.a *.o ) || exit 1
fi
python3 "$top/tools/gen_webui.py" "$top/user/daemons/webadmind/ui" "$top/user/daemons/webadmind/ui_assets.c" || exit 1
# v5.5: the kernel's update file checker, for "update check|apply"
for f in src/kernel/update_fmt.c lib/crypto/openssh/openbsd-compat/sha2.c; do
    cc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -DSMOL_HOST_TEST \
       -I"$top/lib/crypto/compat" -I"$top/lib/crypto/openssh" -I"$top/src/kernel" -c "$top/$f" -o "$H/upd_$(basename "$f" .c).o" || exit 1
done
cc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -Wall -Wextra -Wno-unused-parameter \
   -DSMOL_HOST_TEST -DSMOL_HOST_UPDATE -I"$B/inc" -I"$top/include" -I"$top/user/daemons/common" -I"$top/user/daemons/webadmind" \
   "$top"/user/daemons/webadmind/*.c "$top/tools/daemon_host.c" "$H/upd_update_fmt.o" "$H/upd_sha2.o" "$LIB" -o "$H/host_webadmind" || exit 1
echo "built $H/host_webadmind"
[ "${1:-}" = build ] && exit 0
exec python3 "$top/tools/test_webadmin.py" "$H/host_webadmind" "${1:-3000}"
