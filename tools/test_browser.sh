#!/bin/sh
# Build the browser's portable code (user/browser minus the window code)
# with BearSSL for Linux under AddressSanitizer + UBSan, then run the
# unit checks. Other modes: see tools/test_browser.c.
#   sh tools/test_browser.sh            build + unit checks
#   build/host_browser fetch https://example.com/
set -e
top=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$top/build/hostbr"
cd "$top/build/hostbr"
B="$top/lib/bearssl"
if [ ! -f libbearssl_host.a ] || [ -n "$(find "$B/src" -newer libbearssl_host.a -name '*.c' | head -1)" ]; then
    rm -f *.o
    for f in $(find "$B/src" -name '*.c'); do
        # (BearSSL reads unaligned words on x86 on purpose: BR_LE_UNALIGNED)
        cc -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -I"$B/inc" -I"$B/src" -c "$f" -o "$(echo "$f" | sed "s|$B/src/||; s|/|_|g; s|\.c$|.o|")" &
        while [ "$(jobs -r | wc -l)" -ge 8 ]; do sleep 0.1; done
    done
    wait
    ar rcs libbearssl_host.a *.o
fi
SRCS="util url cookies tls http html layout image roots"
OBJS=""
for s in $SRCS; do
    cc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-format-truncation \
       $( [ $s = image ] && echo -fwrapv ) -DSMOL_HOST_TEST -I"$B/inc" -I"$top/include" -c "$top/user/browser/$s.c" -o "br_$s.o"
    OBJS="$OBJS br_$s.o"
done
cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -DSMOL_HOST_TEST -I"$B/inc" -I"$top/include" -c "$top/tools/browser_host.c" -o host.o
cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -DSMOL_HOST_TEST -I"$B/inc" -I"$top/include" -c "$top/tools/test_browser.c" -o test.o
cc -fsanitize=address,undefined -o "$top/build/host_browser" $OBJS host.o test.o libbearssl_host.a
"$top/build/host_browser" unit
