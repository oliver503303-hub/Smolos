#!/usr/bin/env python3
"""A Docker Hub image as a `docker load` archive, made on the test host
(tools/test_containers.py uses it when the guest cannot reach Docker Hub).

    python3 tools/docker_image_tar.py REPO TAG OUT.tar      (e.g. library/nginx alpine)

The anonymous token flow: auth.docker.io token -> registry-1.docker.io
manifest (the linux/amd64 one of a list) -> config and layers, each checked
against its SHA-256 digest. The archive is padded to whole 512-byte
sectors (it is attached to a VM as a disk). HTTPS goes through whatever CA
bundle the host's Python uses (SSL_CERT_FILE): a test tool only.
"""
import hashlib, io, json, sys, tarfile, urllib.request

ACCEPT = ('application/vnd.oci.image.index.v1+json,application/vnd.docker.distribution.manifest.list.v2+json,'
          'application/vnd.docker.distribution.manifest.v2+json,application/vnd.oci.image.manifest.v1+json')


def get(url, headers=None):
    with urllib.request.urlopen(urllib.request.Request(url, headers=headers or {}), timeout=120) as r:
        return r.read()


def main():
    repo, tag, out = sys.argv[1], sys.argv[2], sys.argv[3]
    tok = json.loads(get('https://auth.docker.io/token?service=registry.docker.io&scope=repository:%s:pull' % repo))['token']
    H = {'Authorization': 'Bearer ' + tok}
    base = 'https://registry-1.docker.io/v2/%s/' % repo
    m = json.loads(get(base + 'manifests/' + tag, dict(H, Accept=ACCEPT)))
    if 'manifests' in m:
        d = [x for x in m['manifests'] if x.get('platform', {}).get('architecture') == 'amd64'
             and x['platform'].get('os') == 'linux'][0]['digest']
        m = json.loads(get(base + 'manifests/' + d, dict(H, Accept=ACCEPT)))
    cfg = get(base + 'blobs/' + m['config']['digest'], H)
    cid = m['config']['digest'].split(':')[1]
    assert hashlib.sha256(cfg).hexdigest() == cid, 'config digest'
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w', format=tarfile.USTAR_FORMAT) as t:
        def add(name, data):
            ti = tarfile.TarInfo(name)
            ti.size = len(data)
            t.addfile(ti, io.BytesIO(data))
        add(cid + '.json', cfg)
        layers = []
        for i, l in enumerate(m['layers']):
            b = get(base + 'blobs/' + l['digest'], H)
            assert hashlib.sha256(b).hexdigest() == l['digest'].split(':')[1], 'layer digest'
            add('layer%d/layer.tar.gz' % i, b)
            layers.append('layer%d/layer.tar.gz' % i)
        add('manifest.json', json.dumps([{'Config': cid + '.json', 'RepoTags': ['%s:%s' % (repo.replace('library/', ''), tag)],
                                          'Layers': layers}]).encode())
    data = buf.getvalue()
    data += b'\0' * ((512 - len(data) % 512) % 512)
    with open(out, 'wb') as f:
        f.write(data)
    print('%s:%s -> %s (%d bytes, %d layers)' % (repo, tag, out, len(data), len(layers)))


if __name__ == '__main__':
    main()
