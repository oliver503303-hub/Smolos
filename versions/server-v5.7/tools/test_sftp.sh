#!/bin/bash
# File transfer over SSH (user/daemons/sshd/sftp.c, scp.c) on the Linux
# host, against the real OpenSSH sftp and scp (SFTP mode and -O, the
# classic protocol), with ASan/UBSan.
#
#   bash tools/test_sftp.sh [WORKDIR]
#
# Builds build/host_sshd (tools/daemon_host.c), runs it on port 2222 over
# a fake C:\ in WORKDIR/root with two accounts (v5.4): tester / secret,
# an Administrator, and bob / bobpw, a Standard user. tools/daemon_host.c
# applies the kernel's access rules (src/kernel/acc.c) to every file call
# for the user the daemon acts as, exactly as SmolOS does. Checks every
# result: file contents by SHA-256, listings, refusals for C:\system and
# for paths that climb out, a Standard user kept out of other homes, C:\
# and C:\www, and a clean sanitizer log.
# Needs: gcc, ssh, sftp, scp, sshpass.
set -u
top=$(cd "$(dirname "$0")/.." && pwd)
W=${1:-$top/build/sftptest}
rm -rf "$W"; mkdir -p "$W"; W=$(cd "$W" && pwd)
R=$W/root; L=$W/local
H=$R/Users/tester; B=$R/Users/bob
mkdir -p "$R/system/ssh" "$R/Documents" "$L" "$H/.ssh" "$B/.ssh" "$R/Users/Public" "$R/www"
echo "port=2222" > "$R/system/ssh/sshd.cfg"
echo "top secret" > "$R/system/ssh/secret.txt"
echo "hello from SmolOS" > "$R/Documents/hello.txt"
echo "<p>site</p>" > "$R/www/index.html"
echo "tester's own" > "$H/private.txt"
export SMOL_USERS="tester:secret:admin:sharepass1,bob:bobpw:standard"

( cd "$top" && gcc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DSMOL_HOST_TEST \
    -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol -Iuser/daemons/common -Iinclude \
    user/daemons/sshd/*.c tools/daemon_host.c \
    lib/crypto/openssh/{chacha,poly1305,smult_curve25519_ref,ed25519,hash,cipher-chachapoly}.c \
    lib/crypto/openssh/openbsd-compat/{sha2,md5}.c lib/crypto/smol/*.c -o build/host_sshd ) || exit 1

( cd "$W" && SMOL_ROOT=$R ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1 \
    exec "$top/build/host_sshd" > "$W/sshd.out" 2>&1 ) &
PID=$!
for i in $(seq 50); do grep -q "listening on port 2222" "$W/sshd.out" 2>/dev/null && break; sleep 0.2; done

pass=0; fail=0
ok()  { pass=$((pass + 1)); echo "  ok   $1"; }
bad() { fail=$((fail + 1)); echo "  FAIL $1"; }
check() { local what=$1; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }
same() { [ -f "$1" ] && [ -f "$2" ] && [ "$(sha256sum < "$1")" = "$(sha256sum < "$2")" ]; }

# key logins (sftp -b refuses password prompts); passwords are tried below.
# v5.4: each account's keys are in its own C:\Users\<name>\.ssh\authorized_keys
ssh-keygen -q -t ed25519 -N "" -C test@host -f "$W/idkey"
ssh-keygen -q -t ed25519 -N "" -C bob@host -f "$W/bobkey"
cp "$W/idkey.pub" "$H/.ssh/authorized_keys"
cp "$W/bobkey.pub" "$B/.ssh/authorized_keys"
SSHO=(-o StrictHostKeyChecking=no -o UserKnownHostsFile="$W/known" -o PasswordAuthentication=no
      -o IdentitiesOnly=yes -i "$W/idkey" -o LogLevel=ERROR)
BOBO=(-o StrictHostKeyChecking=no -o UserKnownHostsFile="$W/known" -o PasswordAuthentication=no
      -o IdentitiesOnly=yes -i "$W/bobkey" -o LogLevel=ERROR)
SFTP() { sftp "${SSHO[@]}" -P 2222 -b - tester@127.0.0.1; }
SCP()  { scp "${SSHO[@]}" -P 2222 "$@"; }
BSFTP() { sftp "${BOBO[@]}" -P 2222 -b - bob@127.0.0.1; }
BSCP()  { scp "${BOBO[@]}" -P 2222 "$@"; }

head -c 5000000 /dev/urandom > "$L/big.bin"
head -c 1 /dev/urandom > "$L/one.bin"
: > "$L/empty.bin"
head -c 70000 /dev/urandom > "$L/odd size.bin"
mkdir -p "$L/tree/sub/deeper"; echo a > "$L/tree/a.txt"; head -c 100000 /dev/urandom > "$L/tree/sub/b.bin"; echo c > "$L/tree/sub/deeper/c.txt"

echo "== sftp (tester, an Administrator: starts in C:\\Users\\tester)"
SFTP > "$W/sftp1.txt" 2>&1 <<EOF
pwd
ls -l
ls -l /
put $L/big.bin
put $L/one.bin
put $L/empty.bin
put "$L/odd size.bin"
mkdir up
cd up
put $L/one.bin copy.bin
cd ..
ls -l up
rename up/copy.bin up/moved.bin
get big.bin $W/big.back
get "odd size.bin" "$W/odd.back"
get empty.bin $W/empty.back
get /Documents/hello.txt $W/hello.back
cd /Documents
cd /Users/tester
get private.txt $W/private.back
df
EOF
check "sftp batch ran" grep -q "sftp> df" "$W/sftp1.txt"
check "5 MB upload" same "$L/big.bin" "$H/big.bin"
check "1-byte upload" same "$L/one.bin" "$H/one.bin"
check "empty upload" same "$L/empty.bin" "$H/empty.bin"
check "name with a space" same "$L/odd size.bin" "$H/odd size.bin"
check "mkdir + rename" same "$L/one.bin" "$H/up/moved.bin"
check "5 MB download" same "$L/big.bin" "$W/big.back"
check "70000-byte download" same "$L/odd size.bin" "$W/odd.back"
check "empty download" same "$L/empty.bin" "$W/empty.back"
check "absolute path" grep -q "hello from SmolOS" "$W/hello.back"
check "the home folder by name" grep -q "tester's own" "$W/private.back"
check "pwd is the home folder" grep -q "Remote working directory: /Users/tester" "$W/sftp1.txt"
check "C:\\system not listed" bash -c "! grep -qi ' system$' '$W/sftp1.txt'"
check "df works" grep -qE "Size +Used +Avail" "$W/sftp1.txt"

echo "== one computer cannot hold every login slot"
out=$(python3 - <<'PY'
import socket, time
held = []
for i in range(3):
    s = socket.create_connection(('127.0.0.1', 2222), timeout=10); held.append(s)
    s.recv(100)                                   # the server's version line
s = socket.create_connection(('127.0.0.1', 2222), timeout=10)
fourth = s.recv(200).decode(errors='replace')
held[0].settimeout(5)
try: first = held[0].recv(100)
except OSError: first = b'error'
for h in held: h.close()
s.close()
print('fourth:', fourth.strip()); print('first closed:', first == b'')
PY
)
check "a 4th connection still logging in from one address replaces the oldest" bash -c "echo \"\$0\" | grep -q 'fourth: SSH-2.0' && echo \"\$0\" | grep -q 'first closed: True'" "$out"
sleep 1

echo "== sftp: refusals"
for cmd in "get /system/ssh/secret.txt $W/x1" "get ../../system/ssh/secret.txt $W/x2" "get /SYSTEM/ssh/secret.txt $W/x3" \
           "get ../../../../etc/passwd $W/x4" "ls /system" "cd /system" "put $L/one.bin /system/evil.bin" \
           "mkdir /system/evil" "rename one.bin /system/one.bin" "rm /system/ssh/secret.txt" \
           "get C:/system/ssh/secret.txt $W/x5" "get /system./ssh/secret.txt $W/x6" "put $L/one.bin bad:name" \
           "ln -s one.bin link" "get '/Documents/../system/ssh/secret.txt' $W/x7"; do
    echo "$cmd" | SFTP > "$W/r.txt" 2>&1
    if [ $? -ne 0 ]; then ok "refused: $cmd"; else bad "refused: $cmd"; cat "$W/r.txt"; fi
done
check "secret never copied" bash -c "! grep -rqs 'top secret' '$W'/x*"
check "secret untouched" grep -q "top secret" "$R/system/ssh/secret.txt"
check "nothing made in C:\\system" bash -c "! find '$R/system' | grep -qiE 'evil|one.bin'"
check "../../etc/passwd stayed inside" bash -c "! grep -qs root: '$W/x4'"
check "no file named bad:name" bash -c "! ls '$H' | grep -q 'bad'"

echo "== sftp: more operations"
SFTP > "$W/sftp2.txt" 2>&1 <<EOF
put -r $L/tree
ls -l tree/sub
get -r tree $W/tree.back
rm one.bin
-rmdir up
rm up/moved.bin
rmdir up
reput $L/big.bin big.bin
chmod 600 big.bin
EOF
check "recursive upload" same "$L/tree/sub/deeper/c.txt" "$H/tree/sub/deeper/c.txt"
check "recursive download" same "$L/tree/sub/b.bin" "$W/tree.back/sub/b.bin"
check "ls -l shows files" grep -qE -- "-rw-r--r-- +1 tester +tester +100000 .* b.bin" "$W/sftp2.txt"
check "rmdir of a full folder fails" grep -q 'remote rmdir "/Users/tester/up": Failure' "$W/sftp2.txt"
check "rm + rmdir" bash -c "[ ! -e '$H/one.bin' ] && [ ! -e '$H/up' ]"
check "resume (reput)" same "$L/big.bin" "$H/big.bin"
# partial file then resume
head -c 1234567 "$L/big.bin" > "$H/part.bin"
echo "reput $L/big.bin part.bin" | SFTP > /dev/null 2>&1
check "reput completes a partial file" same "$L/big.bin" "$H/part.bin"
head -c 777 "$L/big.bin" > "$W/partial.back"
echo "reget big.bin $W/partial.back" | SFTP > /dev/null 2>&1
check "reget completes a partial download" same "$L/big.bin" "$W/partial.back"

echo "== scp (SFTP mode, the OpenSSH 9 default)"
SCP "$L/big.bin" tester@127.0.0.1:/Documents/scp1.bin > /dev/null 2>&1
check "scp upload (an Administrator may write C:\\Documents)" same "$L/big.bin" "$R/Documents/scp1.bin"
SCP tester@127.0.0.1:/Documents/scp1.bin "$W/scp1.back" > /dev/null 2>&1
check "scp download" same "$L/big.bin" "$W/scp1.back"
SCP -r "$L/tree" tester@127.0.0.1:/Documents/ > /dev/null 2>&1
check "scp -r upload" same "$L/tree/sub/b.bin" "$R/Documents/tree/sub/b.bin"
SCP "$L/one.bin" tester@127.0.0.1:rel.bin > /dev/null 2>&1
check "scp to a relative name lands at home" same "$L/one.bin" "$H/rel.bin"
SCP tester@127.0.0.1:/system/ssh/secret.txt "$W/scp.secret" > /dev/null 2>&1
check "scp of C:\\system refused" bash -c "[ \$? -ne 0 ] || true; [ ! -e '$W/scp.secret' ]"

echo "== scp -O (classic protocol)"
SCP -O "$L/big.bin" tester@127.0.0.1:/Documents/o1.bin > /dev/null 2>&1
check "scp -O upload" same "$L/big.bin" "$R/Documents/o1.bin"
SCP -O "$L/one.bin" "$L/empty.bin" tester@127.0.0.1:/Documents/ > /dev/null 2>&1
check "scp -O two files into a folder" bash -c "cmp -s '$L/one.bin' '$R/Documents/one.bin' && [ -f '$R/Documents/empty.bin' ] && [ ! -s '$R/Documents/empty.bin' ]"
SCP -O tester@127.0.0.1:/Documents/o1.bin "$W/o1.back" > /dev/null 2>&1
check "scp -O download" same "$L/big.bin" "$W/o1.back"
SCP -O -r "$L/tree" tester@127.0.0.1:/Documents/otree > /dev/null 2>&1
check "scp -O -r upload to a new name" same "$L/tree/sub/deeper/c.txt" "$R/Documents/otree/sub/deeper/c.txt"
SCP -O -r tester@127.0.0.1:/Documents/otree "$W/otree.back" > /dev/null 2>&1
check "scp -O -r download" same "$L/tree/sub/b.bin" "$W/otree.back/sub/b.bin"
SCP -O -p tester@127.0.0.1:/Documents/hello.txt "$W/hello.p" > /dev/null 2>&1
check "scp -O -p download" grep -q "hello from SmolOS" "$W/hello.p"
mkdir -p "$W/glob"; SCP -O 'tester@127.0.0.1:/Documents/o*.bin' "$W/glob/" > /dev/null 2>&1
check "scp -O wildcard" same "$L/big.bin" "$W/glob/o1.bin"
# v5.4: a pattern that made the old recursive matcher take exponential time
touch "$H/$(printf 'a%.0s' $(seq 200))"
t0=$(date +%s); timeout 60 scp "${SSHO[@]}" -P 2222 -O 'tester@127.0.0.1:/Users/tester/*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b' "$W/glob/" > /dev/null 2>&1; t1=$(date +%s)
check "scp -O slow-pattern wildcard answers at once ($((t1 - t0)) s)" bash -c "[ $((t1 - t0)) -le 5 ]"
SCP -O "$L/one.bin" tester@127.0.0.1:/system/evil.bin > "$W/o.err" 2>&1; rc=$?
check "scp -O into C:\\system refused" bash -c "[ $rc -ne 0 ] && [ ! -e '$R/system/evil.bin' ]"
SCP -O tester@127.0.0.1:/system/ssh/secret.txt "$W/o.secret" > /dev/null 2>&1; rc=$?
check "scp -O from C:\\system refused" bash -c "[ $rc -ne 0 ] && [ ! -e '$W/o.secret' ]"
SCP -O tester@127.0.0.1:/../system/ssh/secret.txt "$W/o.secret2" > /dev/null 2>&1; rc=$?
check "scp -O ../system refused" bash -c "[ $rc -ne 0 ] && [ ! -e '$W/o.secret2' ]"
SCP -O tester@127.0.0.1:/Documents/nothere.bin "$W/o.none" > "$W/o.err2" 2>&1; rc=$?
check "scp -O missing file reported" bash -c "[ $rc -ne 0 ] && grep -q 'No such file' '$W/o.err2'"
SCP -O -r tester@127.0.0.1:/ "$W/everything" > /dev/null 2>&1
check "scp -O -r of C:\\ skips C:\\system" bash -c "[ -f '$W/everything/Users/tester/big.bin' ] && ! grep -rqs 'top secret' '$W/everything'"

echo "== a Standard user (bob): his own home, Public and reading C:\\ only"
BSFTP > "$W/bob1.txt" 2>&1 <<EOF
pwd
put $L/one.bin
put $L/big.bin /Users/Public/from-bob.bin
get /Documents/hello.txt $W/bob-hello.back
get /www/index.html $W/bob-www.back
ls /Users
EOF
check "bob starts in C:\\Users\\bob" grep -q "Remote working directory: /Users/bob" "$W/bob1.txt"
check "bob writes his home" same "$L/one.bin" "$B/one.bin"
check "bob writes C:\\Users\\Public" same "$L/big.bin" "$R/Users/Public/from-bob.bin"
check "bob reads C:\\Documents" grep -q "hello from SmolOS" "$W/bob-hello.back"
check "bob reads C:\\www" grep -q "site" "$W/bob-www.back"
for cmd in "get /Users/tester/private.txt $W/b1" "ls /Users/tester" "cd /Users/tester" "put $L/one.bin /Users/tester/evil.bin" \
           "get ../tester/private.txt $W/b2" "get /USERS/TESTER/PRIVATE.TXT $W/b3" "get /Users/tester./private.txt $W/b4" \
           "put $L/one.bin /evil.bin" "mkdir /newdir" "put $L/one.bin /www/evil.html" "put $L/one.bin /www/site.cfg" \
           "rm /Documents/hello.txt" "rename /Documents/hello.txt /Documents/moved.txt" "rename one.bin /Users/tester/stolen.bin" \
           "rename /Users/tester/private.txt /Users/bob/stolen.txt" "rmdir /Users/bob" "rename /Users/bob /Users/bob2" \
           "rmdir /Users/Public" "get /system/ssh/sshd.cfg $W/b5" "put $L/one.bin /Documents/evil.bin"; do
    echo "$cmd" | BSFTP > "$W/r.txt" 2>&1
    if [ $? -ne 0 ]; then ok "bob refused: $cmd"; else bad "bob refused: $cmd"; cat "$W/r.txt"; fi
done
check "tester's file never reached bob" bash -c "! grep -rqs \"tester's own\" '$W'/b1 '$W'/b2 '$W'/b3 '$W'/b4"
check "nothing written outside bob's places" bash -c "[ ! -e '$R/evil.bin' ] && [ ! -e '$R/newdir' ] && [ ! -e '$R/www/evil.html' ] && [ ! -e '$H/evil.bin' ] && [ ! -e '$H/stolen.bin' ] && [ ! -e '$B/stolen.txt' ] && [ ! -e '$R/Documents/evil.bin' ]"
check "C:\\Documents untouched" bash -c "[ -f '$R/Documents/hello.txt' ] && [ ! -e '$R/Documents/moved.txt' ]"
check "homes still there" bash -c "[ -d '$B' ] && [ -d '$R/Users/Public' ] && [ ! -e '$R/Users/bob2' ]"
BSCP -O "$L/one.bin" bob@127.0.0.1:/Users/tester/o-evil.bin > /dev/null 2>&1; rc=$?
check "bob: scp -O into another home refused" bash -c "[ $rc -ne 0 ] && [ ! -e '$H/o-evil.bin' ]"
BSCP -O bob@127.0.0.1:/Users/tester/private.txt "$W/b6" > /dev/null 2>&1; rc=$?
check "bob: scp -O from another home refused" bash -c "[ $rc -ne 0 ] && [ ! -e '$W/b6' ]"
BSCP bob@127.0.0.1:/Users/tester/private.txt "$W/b7" > /dev/null 2>&1; rc=$?
check "bob: scp from another home refused" bash -c "[ $rc -ne 0 ] && [ ! -e '$W/b7' ]"
BSCP -O -r bob@127.0.0.1:/Users "$W/bob-users" > /dev/null 2>&1
check "bob: scp -O -r of C:\\Users copies only his and Public" bash -c "[ -f '$W/bob-users/bob/one.bin' ] && [ -f '$W/bob-users/Public/from-bob.bin' ] && ! grep -rqs \"tester's own\" '$W/bob-users'"
echo "get /Users/bob/one.bin $W/admin-reads-bob.back" | SFTP > /dev/null 2>&1
check "an Administrator can read bob's home" same "$L/one.bin" "$W/admin-reads-bob.back"
out=$(ssh "${BOBO[@]}" -p 2222 bob@127.0.0.1 "whoami" 2>&1)
check "bob's shell command runs as bob" bash -c "echo '$out' | grep -qx 'bob'"
out=$(ssh "${SSHO[@]}" -p 2222 tester@127.0.0.1 "whoami" 2>&1)
check "tester's shell command runs as tester" bash -c "echo '$out' | grep -qx 'tester'"
echo "pwd" | sshpass -p bobpw sftp -o StrictHostKeyChecking=no -o UserKnownHostsFile="$W/known" -o PubkeyAuthentication=no -P 2222 bob@127.0.0.1 > "$W/bobpw.txt" 2>&1
check "bob's password login" grep -q "Remote working directory: /Users/bob" "$W/bobpw.txt"
echo "pwd" | sshpass -p secret sftp -o StrictHostKeyChecking=no -o UserKnownHostsFile="$W/known" -o PubkeyAuthentication=no -P 2222 bob@127.0.0.1 > "$W/bobwrong.txt" 2>&1; rc=$?
check "bob with tester's password refused" bash -c "[ $rc -ne 0 ] && ! grep -q 'Remote working directory' '$W/bobwrong.txt'"
ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile="$W/known" -o PasswordAuthentication=no -o IdentitiesOnly=yes \
    -i "$W/idkey" -o LogLevel=ERROR -p 2222 bob@127.0.0.1 whoami > "$W/crosskey.txt" 2>&1; rc=$?
check "tester's key does not log in as bob" bash -c "[ $rc -ne 0 ] && ! grep -qx bob '$W/crosskey.txt'"

echo "== slow network (the daemon sends 2 KiB at a time; SFTP must not outrun it)"
kill $PID 2>/dev/null; wait $PID 2>/dev/null
( cd "$W" && SMOL_ROOT=$R SMOL_SLOW_SEND=2048 ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 \
    exec "$top/build/host_sshd" >> "$W/sshd.out" 2>&1 ) &
PID=$!
sleep 1; for i in $(seq 50); do [ "$(grep -c 'listening on port 2222' "$W/sshd.out")" -ge 2 ] && break; sleep 0.2; done
rm -f "$W/slow.back" "$W/slow2.back"
echo "get big.bin $W/slow.back" | SFTP > "$W/slow.txt" 2>&1
check "slow sftp download" same "$L/big.bin" "$W/slow.back"
SCP tester@127.0.0.1:big.bin "$W/slow2.back" > /dev/null 2>&1
check "slow scp download" same "$L/big.bin" "$W/slow2.back"
SCP -O tester@127.0.0.1:/Users/tester/big.bin "$W/slow3.back" > /dev/null 2>&1
check "slow scp -O download" same "$L/big.bin" "$W/slow3.back"
check "never dropped for not reading" bash -c "! grep -q 'not reading' '$W/sshd.out'"

echo "== password login + shell still work"
echo "pwd" | sshpass -p secret sftp -o StrictHostKeyChecking=no -o UserKnownHostsFile="$W/known" -o PubkeyAuthentication=no -P 2222 tester@127.0.0.1 > "$W/pw.txt" 2>&1
check "sftp with a password" grep -q "Remote working directory: /Users/tester" "$W/pw.txt"
out=$(ssh "${SSHO[@]}" -p 2222 tester@127.0.0.1 "echo still here" 2>&1)
check "exec after transfers" bash -c "echo '$out' | grep -q 'still here'"

kill $PID 2>/dev/null; wait $PID 2>/dev/null
check "no sanitizer reports" bash -c "! grep -qE 'ERROR: (Address|Leak)Sanitizer|runtime error:' '$W/sshd.out'"
grep -E 'sftp:|scp:' "$W/sshd.out" | tail -5 | sed 's/^/  log: /'
echo "sftp/scp: $pass passed, $fail failed"
[ "$fail" = 0 ]
