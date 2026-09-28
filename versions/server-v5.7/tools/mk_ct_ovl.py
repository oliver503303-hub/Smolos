#!/usr/bin/env python3
"""Container Manager's settings for its Alpine VM -> src/kernel/srv_ct_ovl.h

    python3 tools/mk_ct_ovl.py [OUT.h]

Alpine's netboot initramfs takes an "apkovl" (a .tar.gz laid over / at
boot, kernel parameter apkovl=PATH). This one is put in a small newc cpio
appended to initramfs-virt (VM Station's "second initrd"), at
/smolos/containers.apkovl.tar.gz. It holds:
  /etc/hostname, /etc/network/interfaces (DHCP on eth0), the v3.24 main and
  community repositories, the networking and local services;
  /etc/local.d/smolos.start: at every start, the data disk /dev/vda (ext4,
  made the first time) on /data; Docker's folder and apk's package cache on
  it (the second start installs Docker from the cache); dockerd; the images
  of a `docker save` file set as the VM's disk 2 (/dev/vdb), for servers
  that cannot reach Docker Hub; the agent;
  /usr/local/bin/smolos-agent: requests on COM2 (/dev/ttyS1) from the web
  admin, one a line "ID COMMAND ARG..." (each ARG base64), answered with
  "ID OUT <base64 of the output, at most 32 KiB of it>" and "ID END <exit
  code>" (an empty ARG is sent as "-", which decodes to nothing). Only these:
  info, ps, images, pull IMAGE, run NAME IMAGE [HOSTPORT:PORT] [KEY=VALUE],
  start/stop/restart/rm/logs NAME, rmi IMAGE, poweroff (the server asks for it
  when it shuts down: vm_stop_all); every name and image checked.
The output is reproducible (fixed times, gzip without a time stamp).
"""
import gzip, io, os, sys, tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
MTIME = 1767225600          # 2026-01-01: fixed, so the file does not change from build to build

START = r'''#!/bin/sh
# SmolOS Container Manager: the data disk, Docker and the agent (every start)
say() { echo "smolos: $*" > /dev/console; }
DEV=/dev/vda
for i in $(seq 1 20); do [ -b $DEV ] && break; sleep 1; done
if [ -b $DEV ]; then
    if ! blkid $DEV 2>/dev/null | grep -q 'TYPE="ext4"'; then
        say "making the data disk (ext4)"
        # (the inode tables written now: done later in the background, that
        # writing held the disk for most of an hour under emulation)
        apk add -q e2fsprogs && mkfs.ext4 -q -F -L smolos-data -E lazy_itable_init=0,lazy_journal_init=0 $DEV
    fi
    mkdir -p /data && mount -t ext4 $DEV /data && say "data disk: $(df -h /data | awk 'NR==2 {print $2" ("$4" free)"}')"
fi
if mountpoint -q /data; then
    mkdir -p /data/docker /data/apk-cache /var/lib/docker
    mount --bind /data/docker /var/lib/docker
    rm -rf /etc/apk/cache && ln -s /data/apk-cache /etc/apk/cache
else
    say "NO DATA DISK: containers and images are lost at the next start"
fi
say "installing Docker (from the cache after the first start)"
if apk add -q docker; then say "Docker $(docker --version 2>/dev/null | cut -d' ' -f3 | tr -d ,) installed"
else say "Docker could NOT be installed (no internet?)"; fi
# OpenRC starts no service while it still goes through the runlevel this
# script is part of (rc-service did nothing here): Docker, disk 2's images
# and the agent come once the start is over
(
    for i in $(seq 1 300); do pgrep -x openrc >/dev/null || break; sleep 1; done
    # (dockerd gives up when its containerd is slow to read its state from
    # the disk: a later try finds that in memory)
    for try in 1 2 3; do
        rc-service docker start >/dev/null 2>&1
        for i in $(seq 1 600); do
            docker info >/dev/null 2>&1 && break
            rc-service docker status >/dev/null 2>&1 || break
            sleep 1
        done
        docker info >/dev/null 2>&1 && break
        say "Docker did not start (try $try): $(tail -n 1 /var/log/docker.log 2>/dev/null)"
        rc-service docker stop >/dev/null 2>&1; rc-service docker zap >/dev/null 2>&1; sleep 5
    done
    if docker info >/dev/null 2>&1; then
        say "Docker runs"
        # images without Docker Hub: a `docker save` file set as the VM's disk 2
        if [ -b /dev/vdb ]; then
            say "loading the images of disk 2"
            docker load -i /dev/vdb 2>&1 | while read -r l; do say "$l"; done
        fi
    else
        say "Docker did NOT start: $(tail -n 3 /var/log/docker.log 2>/dev/null | tr '\n' ' ')"
    fi
    setsid /usr/local/bin/smolos-agent </dev/null >/dev/null 2>&1 &
    say "ready: $(ip -4 -o addr show eth0 | awk '{print $4}')"
) </dev/null >/dev/null 2>&1 &
'''

AGENT = r'''#!/bin/sh
# SmolOS Container Manager agent (see tools/mk_ct_ovl.py in SmolOS)
T=/dev/ttyS1
stty -F $T 115200 raw -echo 2>/dev/null
exec 3<$T 4>$T
ok() { case "$1" in ''|-*|*[!A-Za-z0-9_.:/@-]*) return 1;; esac; }
dec() { printf '%s' "$1" | base64 -d 2>/dev/null; }
# (at most 32 KiB of output: the server keeps the last 64 KiB the agent wrote)
reply() { printf '%s OUT %s\n' "$1" "$(printf '%s' "$2" | head -c 32768 | base64 | tr -d '\n')" >&4; printf '%s END %s\n' "$1" "$3" >&4; }
printf '0 READY %s\n' "$(docker version --format '{{.Server.Version}}' 2>/dev/null)" >&4
while IFS= read -r line <&3; do
    set -f; set -- $line; set +f
    id=$1; cmd=$2
    case "$id" in ''|*[!0-9]*) continue;; esac
    a1=$(dec "$3"); a2=$(dec "$4"); a3=$(dec "$5"); a4=$(dec "$6")
    rc=2; out="refused: $cmd"
    case "$cmd" in
    info) out=$(docker version --format 'docker={{.Server.Version}}' 2>&1; printf 'ip=%s\n' "$(ip -4 -o addr show eth0 | awk '{print $4}')";
                df -k /data 2>/dev/null | awk 'NR==2 {print "disk_kib="$2; print "free_kib="$4}'); rc=$? ;;
    ps) out=$(docker ps -a --no-trunc --format '{{.ID}}|{{.Names}}|{{.Image}}|{{.State}}|{{.Status}}|{{.Ports}}' 2>&1); rc=$? ;;
    images) out=$(docker images --format '{{.Repository}}:{{.Tag}}|{{.ID}}|{{.Size}}' 2>&1); rc=$? ;;
    pull) ok "$a1" && { out=$(docker pull -q "$a1" 2>&1); rc=$?; } ;;
    run)
        if ok "$a1" && ok "$a2"; then
            set -- docker run -d --restart unless-stopped --name "$a1"
            case "$a3" in '') ;; *[!0-9:]*) out="refused: ports"; a2=- ;; *) set -- "$@" -p "$a3" ;; esac
            case "$a4" in '') ;; *=*) k=${a4%%=*}; case "$k" in *[!A-Za-z0-9_]*|'') out="refused: variable"; a2=- ;; *) set -- "$@" -e "$a4" ;; esac ;; *) out="refused: variable"; a2=- ;; esac
            [ "$a2" != - ] && { out=$("$@" "$a2" 2>&1); rc=$?; }
        fi ;;
    start|stop|restart) ok "$a1" && { out=$(docker $cmd "$a1" 2>&1); rc=$?; } ;;
    rm) ok "$a1" && { out=$(docker rm -f "$a1" 2>&1); rc=$?; } ;;
    rmi) ok "$a1" && { out=$(docker rmi "$a1" 2>&1); rc=$?; } ;;
    logs) ok "$a1" && { out=$(docker logs --tail 200 "$a1" 2>&1); rc=$?; out=$(printf '%s' "$out" | tail -c 32768); } ;;
    poweroff) reply "$id" "powering off" 0; poweroff; exit 0 ;;
    esac
    reply "$id" "$out" "$rc"
done
'''


def tar_gz(files):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode='w', format=tarfile.USTAR_FORMAT) as t:
        for name, kind, data, mode in files:
            ti = tarfile.TarInfo(name)
            ti.mtime = MTIME
            ti.uid = ti.gid = 0
            ti.uname = ti.gname = 'root'
            if kind == 'dir':
                ti.type, ti.mode = tarfile.DIRTYPE, 0o755
                t.addfile(ti)
            elif kind == 'link':
                ti.type, ti.linkname, ti.mode = tarfile.SYMTYPE, data, 0o777
                t.addfile(ti)
            else:
                b = data.encode()
                ti.size, ti.mode = len(b), mode
                t.addfile(ti, io.BytesIO(b))
    out = io.BytesIO()
    with gzip.GzipFile(fileobj=out, mode='wb', mtime=0, compresslevel=9) as g:
        g.write(raw.getvalue())
    return out.getvalue()


def newc(entries):
    out = b''
    ino = 1000
    for name, data, mode in entries + [('TRAILER!!!', b'', 0)]:
        nb = name.encode() + b'\0'
        hdr = b'070701' + b''.join(b'%08X' % v for v in [ino, mode, 0, 0, 1, MTIME, len(data), 0, 0, 0, 0, len(nb), 0])
        ino += 1
        rec = hdr + nb
        rec += b'\0' * ((4 - len(rec) % 4) % 4)
        rec += data
        rec += b'\0' * ((4 - len(rec) % 4) % 4)
        out += rec
    return out + b'\0' * ((512 - len(out) % 512) % 512)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', 'src', 'kernel', 'srv_ct_ovl.h')
    D, F, L = 'dir', 'file', 'link'
    ovl = tar_gz([
        ('etc', D, None, 0), ('etc/apk', D, None, 0), ('etc/network', D, None, 0), ('etc/local.d', D, None, 0),
        ('etc/runlevels', D, None, 0), ('etc/runlevels/boot', D, None, 0), ('etc/runlevels/default', D, None, 0),
        ('usr', D, None, 0), ('usr/local', D, None, 0), ('usr/local/bin', D, None, 0),
        ('etc/hostname', F, 'smolos-containers\n', 0o644),
        ('etc/motd', F, '\nSmolOS Container Manager: Docker runs here; manage it from the web admin.\n\n', 0o644),
        ('etc/.default_boot_services', F, '', 0o644),
        ('etc/apk/world', F, 'alpine-base\n', 0o644),
        ('etc/apk/repositories', F, 'http://dl-cdn.alpinelinux.org/alpine/v3.24/main\nhttp://dl-cdn.alpinelinux.org/alpine/v3.24/community\n', 0o644),
        ('etc/network/interfaces', F, 'auto lo\niface lo inet loopback\n\nauto eth0\niface eth0 inet dhcp\n', 0o644),
        ('etc/local.d/smolos.start', F, START, 0o755),
        ('usr/local/bin/smolos-agent', F, AGENT, 0o755),
        ('etc/runlevels/boot/networking', L, '/etc/init.d/networking', 0),
        ('etc/runlevels/default/local', L, '/etc/init.d/local', 0),
    ])
    cp = newc([('smolos', b'', 0o040755), ('smolos/containers.apkovl.tar.gz', ovl, 0o100644)])
    rows = ['    ' + ', '.join('0x%02x' % b for b in cp[i:i + 16]) + ',' for i in range(0, len(cp), 16)]
    text = ('// Generated by tools/mk_ct_ovl.py: do not edit. Container Manager\'s settings for\n'
            '// its Alpine VM (an apkovl in a newc cpio appended to initramfs-virt).\n'
            'static const uint8_t g_ct_ovl[%d] = {\n%s\n};\n' % (len(cp), '\n'.join(rows)))
    with open(out, 'w') as f:
        f.write(text)
    print('overlay %d bytes, cpio %d bytes -> %s' % (len(ovl), len(cp), out))


if __name__ == '__main__':
    main()
