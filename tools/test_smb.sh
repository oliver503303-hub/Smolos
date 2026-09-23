#!/bin/bash
# v5.4: file sharing (user/daemons/smbd) on the Linux host against the real
# smbclient, with ASan/UBSan, and three accounts: tester (Administrator,
# sharing password testshare1), bob (Standard user, bobshare1) and carol
# (Standard user without a sharing password).
#
#   bash tools/test_smb.sh [WORKDIR] [FUZZ_ROUNDS]
#
# Builds build/host_smbd (tools/daemon_host.c, which applies the kernel's
# access rules from src/kernel/acc.c to every file call for the user the
# server acts as), serves a fake C:\ in WORKDIR/root on port 4445 and
# checks: each account logs on with its own sharing password only;
# tester works everywhere but C:\system; bob works in his home and
# C:\Users\Public, reads C:\ and C:\www, and is refused everything in
# tester's home, at the root, in C:\www and C:\system; carol cannot log
# on; then tools/fuzz_smbd.py runs as bob; the sanitizer log must be clean.
# Needs: gcc, smbclient, python3.
set -u
top=$(cd "$(dirname "$0")/.." && pwd)
W=${1:-$top/build/smbtest}
ROUNDS=${2:-2000}
rm -rf "$W"; mkdir -p "$W"; W=$(cd "$W" && pwd)
R=$W/root; L=$W/local
mkdir -p "$R/system/smb" "$R/Users/tester" "$R/Users/bob" "$R/Users/carol" "$R/Users/Public" "$R/www" "$R/Documents" "$L"
printf 'port=4445\nshare=C\n' > "$R/system/smb/smb.cfg"
echo "top secret" > "$R/system/secret.txt"
echo "tester's own" > "$R/Users/tester/private.txt"
echo "hello from SmolOS" > "$R/Documents/hello.txt"
echo "<p>site</p>" > "$R/www/index.html"
export SMOL_USERS="tester:secret:admin:testshare1,bob:bobpw:standard:bobshare1,carol:carolpw:standard"

( cd "$top" && gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DSMOL_HOST_TEST \
    -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol -Iuser/daemons/common -Iuser/daemons/smbd -Iinclude \
    user/daemons/smbd/*.c tools/daemon_host.c lib/crypto/openssh/openbsd-compat/{sha2,md5}.c \
    lib/crypto/smol/{util,hmac,md4}.c -o build/host_smbd ) || exit 1

( cd "$W" && SMOL_ROOT=$R ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1 \
    exec "$top/build/host_smbd" > "$W/smbd.out" 2>&1 ) &
PID=$!
for i in $(seq 50); do grep -q "sharing" "$W/smbd.out" 2>/dev/null && break; sleep 0.2; done

pass=0; fail=0
ok()  { pass=$((pass + 1)); echo "  ok   $1"; }
bad() { fail=$((fail + 1)); echo "  FAIL $1"; }
check() { local what=$1; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }
same() { [ -f "$1" ] && [ -f "$2" ] && [ "$(sha256sum < "$1")" = "$(sha256sum < "$2")" ]; }
SMB() { local who=$1; shift; ( cd "$L" && timeout 60 smbclient //127.0.0.1/C -p 4445 -U "$who" -c "$*" 2>&1 ); }

head -c 300000 /dev/urandom > "$L/up.bin"

echo "== logons: each account with its own sharing password"
check "tester logs on" bash -c "SMB() { cd '$L' && timeout 60 smbclient //127.0.0.1/C -p 4445 -U \"\$1\" -c ls 2>&1; }; SMB tester%testshare1 | grep -q Documents"
out=$(SMB bob%bobshare1 ls); check "bob logs on" bash -c "echo \"\$0\" | grep -q Users" "$out"
out=$(SMB bob%testshare1 ls); check "bob with tester's sharing password refused" bash -c "echo \"\$0\" | grep -q NT_STATUS_LOGON_FAILURE" "$out"
out=$(SMB bob%bobpw ls); check "bob's account password is not his sharing password" bash -c "echo \"\$0\" | grep -q NT_STATUS_LOGON_FAILURE" "$out"
out=$(SMB carol%carolpw ls); check "carol (no sharing password) refused" bash -c "echo \"\$0\" | grep -q NT_STATUS_LOGON_FAILURE" "$out"
out=$(SMB nobody%x ls); check "unknown user refused" bash -c "echo \"\$0\" | grep -q NT_STATUS_LOGON_FAILURE" "$out"
out=$(SMB "%" ls); check "anonymous refused" bash -c "echo \"\$0\" | grep -qE 'NT_STATUS_(LOGON_FAILURE|ACCESS_DENIED|INVALID_PARAMETER)'" "$out"
check "the log names the account without a sharing password" grep -q "carol' (that account has no sharing password)" "$W/smbd.out"

echo "== tester (Administrator)"
SMB tester%testshare1 'put up.bin Users\tester\up.bin; get Users\tester\up.bin t.back; put up.bin Documents\admin.bin; get Users\bob\..\tester\private.txt nope.txt' > "$W/t1.txt"
check "tester writes his home" same "$L/up.bin" "$R/Users/tester/up.bin"
check "tester reads it back" same "$L/up.bin" "$L/t.back"
check "tester writes C:\\Documents" same "$L/up.bin" "$R/Documents/admin.bin"
out=$(SMB tester%testshare1 'ls system\*; get system\secret.txt s.txt'); check "C:\\system hidden even for tester" bash -c "[ ! -e '$L/s.txt' ] && echo \"\$0\" | grep -qE 'NT_STATUS_(ACCESS_DENIED|OBJECT_NAME_NOT_FOUND|NO_SUCH_FILE)'" "$out"

echo "== bob (Standard user)"
SMB bob%bobshare1 'put up.bin Users\bob\mine.bin; put up.bin Users\Public\shared.bin; get Documents\hello.txt b-hello.txt; get www\index.html b-www.html; mkdir Users\bob\sub; put up.bin Users\bob\sub\x.bin; rename Users\bob\sub\x.bin Users\bob\sub\y.bin' > "$W/b1.txt"
check "bob writes his home" same "$L/up.bin" "$R/Users/bob/mine.bin"
check "bob writes C:\\Users\\Public" same "$L/up.bin" "$R/Users/Public/shared.bin"
check "bob reads C:\\Documents" grep -q "hello from SmolOS" "$L/b-hello.txt"
check "bob reads C:\\www" grep -q site "$L/b-www.html"
check "bob makes folders and renames at home" same "$L/up.bin" "$R/Users/bob/sub/y.bin"
for cmd in 'get Users\tester\private.txt b1.txt' 'ls Users\tester\*' 'put up.bin Users\tester\evil.bin' 'put up.bin evil.bin' \
           'mkdir NewFolder' 'del Documents\hello.txt' 'rename Documents\hello.txt Documents\moved.txt' 'put up.bin www\evil.html' \
           'put up.bin www\site.cfg' 'rmdir Users\bob' 'rename Users\bob Users\bob2' 'rename Users\bob\mine.bin Users\tester\stolen.bin' \
           'get USERS\TESTER\PRIVATE.TXT b2.txt' 'get system\secret.txt b3.txt' 'del Users\tester\private.txt' 'rmdir Users\Public' \
           'put up.bin Users\carol\evil.bin' 'mkdir Users\newhome'; do
    out=$(SMB bob%bobshare1 "$cmd")
    if echo "$out" | grep -qE 'NT_STATUS_(ACCESS_DENIED|OBJECT_NAME_NOT_FOUND|OBJECT_PATH_NOT_FOUND|NO_SUCH_FILE|CANNOT_DELETE)'; then ok "bob refused: $cmd"
    else bad "bob refused: $cmd"; echo "$out" | tail -3; fi
done
check "tester's file never reached bob" bash -c "! grep -qs \"tester's own\" '$L/b1.txt' '$L/b2.txt'"
check "nothing written outside bob's places" bash -c "[ ! -e '$R/evil.bin' ] && [ ! -e '$R/NewFolder' ] && [ ! -e '$R/www/evil.html' ] && [ ! -e '$R/Users/tester/evil.bin' ] && [ ! -e '$R/Users/tester/stolen.bin' ] && [ ! -e '$R/Users/carol/evil.bin' ] && [ ! -e '$R/Users/newhome' ]"
check "C:\\Documents and homes untouched" bash -c "[ -f '$R/Documents/hello.txt' ] && [ -f '$R/Users/tester/private.txt' ] && [ -d '$R/Users/bob' ] && [ -d '$R/Users/Public' ] && [ ! -e '$R/Users/bob2' ]"
mkdir -p "$R/Users/Public/emptydir"
out=$(SMB tester%testshare1 'rmdir Users\carol'); check "an Administrator cannot remove a home either (User Accounts does that)" bash -c "[ -d '$R/Users/carol' ] && echo \"\$0\" | grep -q NT_STATUS_ACCESS_DENIED" "$out"
out=$(SMB bob%bobshare1 'rmdir Users\Public\emptydir'); check "bob removes an empty folder in Public" bash -c "[ ! -e '$R/Users/Public/emptydir' ]"
SMB bob%bobshare1 'del Users\bob\mine.bin' > /dev/null
check "bob deletes his own file" bash -c "[ ! -e '$R/Users/bob/mine.bin' ]"
SMB tester%testshare1 'get Users\bob\sub\y.bin a-reads-bob.bin' > /dev/null
check "an Administrator reads bob's home" same "$L/up.bin" "$L/a-reads-bob.bin"
# v5.4: a search pattern that made the old recursive matcher take exponential time
touch "$R/Users/bob/$(printf 'a%.0s' $(seq 200))"
t0=$(date +%s); out=$(SMB bob%bobshare1 'ls Users\bob\*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b'); t1=$(date +%s)
check "a slow wildcard pattern answers at once ($((t1 - t0)) s)" bash -c "[ $((t1 - t0)) -le 5 ] && echo \"\$0\" | grep -qE 'NO_SUCH_FILE|No such file|blocks'" "$out"
out=$(SMB bob%bobshare1 'ls Users\bob\a*a'); check "the long name matches a*a" bash -c "echo \"\$0\" | grep -q aaaaaaaaaa" "$out"

echo "== address lockout"
for i in 1 2 3 4 5 6; do
    grep -q "too many failed logons: address refused" "$W/smbd.out" && break
    SMB bob%wrong$i ls > /dev/null
done
check "six failed logons lock the address out" grep -q "too many failed logons: address refused" "$W/smbd.out"
out=$(SMB tester%testshare1 ls); check "while locked out even the right password is refused" bash -c "! echo \"\$0\" | grep -q Documents" "$out"

echo "== fuzz as bob ($ROUNDS rounds)"
# a fresh server, since this address is locked out now
kill $PID 2>/dev/null; wait $PID 2>/dev/null
( cd "$W" && SMOL_ROOT=$R ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1 \
    exec "$top/build/host_smbd" >> "$W/smbd.out" 2>&1 ) &
PID=$!
sleep 1; for i in $(seq 50); do [ "$(grep -c 'sharing' "$W/smbd.out")" -ge 2 ] && break; sleep 0.2; done
( cd "$W" && SMB_FD_DIR='Users\bob' timeout 1800 python3 "$top/tools/fuzz_smbd.py" 127.0.0.1 4445 bob bobshare1 "$ROUNDS" > "$W/fuzz.txt" 2>&1 ); rc=$?
tail -4 "$W/fuzz.txt" | sed 's/^/  fuzz: /'
check "fuzz_smbd.py as bob" bash -c "[ $rc = 0 ]"
check "open-file budget (16 per connection, freed when a connection ends)" bash -c "grep -q 'ok    16 open files per connection' '$W/fuzz.txt' && grep -q 'ok    the handles come back' '$W/fuzz.txt'"
check "the fuzzer did not reach tester's home or C:\\" bash -c "[ -f '$R/Users/tester/private.txt' ] && grep -q \"tester's own\" '$R/Users/tester/private.txt' && [ -f '$R/Documents/hello.txt' ] && [ -f '$R/www/index.html' ] && [ \"\$(ls -A '$R/Users/tester' | sort | tr '\n' ' ')\" = 'private.txt up.bin ' ]"

kill $PID 2>/dev/null; wait $PID 2>/dev/null
check "no sanitizer reports" bash -c "! grep -qE 'ERROR: (Address|Leak)Sanitizer|runtime error:' '$W/smbd.out'"
echo "smb: $pass passed, $fail failed"
[ "$fail" = 0 ]
