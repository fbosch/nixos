import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path


def inputs(lock):
    nodes = lock['nodes']
    return {
        name: nodes[key]
        for name, key in nodes[lock['root']]['inputs'].items()
        if isinstance(key, str) and nodes[key].get('locked', {}).get('rev')
    }


def github_revision(source):
    if source.get('host', 'github.com') != 'github.com':
        return None
    owner, repo = source['owner'], source['repo']
    if not all(re.fullmatch(r'[\w-][\w.-]*', part, re.ASCII) for part in (owner, repo)):
        return None
    if 'rev' in source:
        return source['rev']
    ref = source.get('ref')
    if ref and not re.fullmatch(r'[\w./-]+', ref):
        return None
    branch, tag = f'refs/heads/{ref}', f'refs/tags/{ref}'
    refs = [branch, tag, tag + '^{}'] if ref else ['HEAD']
    output = subprocess.check_output(
        ['git', '-c', 'credential.helper=', '-c', 'protocol.version=2', 'ls-remote',
         '--exit-code', f'https://github.com/{owner}/{repo}.git', *refs],
        cwd='/', env=dict(os.environ, GIT_TERMINAL_PROMPT='0', GIT_CONFIG_GLOBAL=os.devnull),
        text=True, stderr=subprocess.DEVNULL, timeout=10,
    )
    found = {name: rev for rev, name in (line.split() for line in output.splitlines())}
    if not ref:
        return found.get('HEAD')
    if branch in found and tag in found:
        return None
    return found.get(branch) or found.get(tag + '^{}') or found.get(tag)


def remote_revision(node):
    source, locked = node.get('original', {}), node['locked']
    try:
        if source.get('type') == 'github':
            rev = github_revision(source)
            if rev and re.fullmatch('[0-9a-f]{40}', rev):
                return rev
        elif source.get('type') == 'tarball' and source['url'].startswith('https://flakehub.com/f/'):
            # A matching immutable URL proves no change. Only Nix resolves a new archive's rev.
            url = source['url'].replace('https://flakehub.com/', 'https://api.flakehub.com/', 1)
            redirect = subprocess.check_output(
                ['curl', '-q', '-fsSI', '--proto', '=https', '--max-time', '8',
                 '-o', os.devnull, '-w', '%{redirect_url}', url],
                text=True, stderr=subprocess.DEVNULL, timeout=10,
            )
            if redirect.startswith('https://api.flakehub.com/f/pinned/') and redirect == locked['url']:
                return locked['rev']
    except (subprocess.SubprocessError, OSError, ValueError, KeyError):
        return None
    return None


def discover(flake, nodes, work):
    with ThreadPoolExecutor(max_workers=4) as pool:
        revisions = dict(zip(nodes, pool.map(remote_revision, nodes.values()), strict=True))
    unresolved = [name for name, rev in revisions.items() if not rev]
    if unresolved:
        print('Checking with Nix:', ', '.join(unresolved), file=sys.stderr)
        candidate = work / 'candidate.lock'
        subprocess.run(
            ['nix', 'flake', 'update', *unresolved, '--flake', str(flake),
             '--reference-lock-file', str(flake / 'flake.lock'), '--output-lock-file', str(candidate)],
            check=True, timeout=180, stdout=subprocess.DEVNULL,
        )
        resolved = inputs(json.loads(candidate.read_bytes()))
        for name in unresolved:
            revisions[name] = resolved[name]['locked']['rev']

    updates = []
    for name, rev in revisions.items():
        current = nodes[name]['locked']['rev']
        if not isinstance(rev, str) or not rev:
            raise ValueError(f'No revision for {name}')
        if current != rev:
            updates.append({
                'name': name, 'currentRev': current, 'currentShort': current[:7],
                'newRev': rev, 'newShort': rev[:7],
            })
    return updates


def fingerprint(flake, lock):
    digest = hashlib.sha256()
    for data in (os.fsencode(flake), lock, (flake / 'flake.nix').read_bytes()):
        digest.update(hashlib.sha256(data).digest())
    return digest.hexdigest()


def fresh(cache, key):
    try:
        data = json.loads(cache.read_bytes())
        # Allow for timer jitter without skipping the next six-hour slot.
        return (data['fingerprint'] == key and len(data['updates']) == data['count']
                and 0 <= time.time() - data['checkedAt'] < 19800)
    except (FileNotFoundError, KeyError, TypeError, ValueError):
        return False


def check(flake, cache, automatic):
    path = flake / 'flake.lock'
    lock = path.read_bytes()
    key = fingerprint(flake, lock)
    if automatic and fresh(cache, key):
        return
    cache.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cache.parent) as tmp:
        work = Path(tmp)
        updates = discover(flake, inputs(json.loads(lock)), work)
        now = time.time()
        result = {
            'count': len(updates), 'updates': updates, 'fingerprint': key, 'checkedAt': now,
            'timestamp': datetime.fromtimestamp(now).astimezone().isoformat(timespec='seconds'),
        }
        output = work / cache.name
        output.write_text(json.dumps(result) + '\n')
        if fingerprint(flake, path.read_bytes()) != key:
            raise SystemExit('Flake changed during update check; keeping previous cache')
        output.replace(cache)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('flake', nargs='?', type=Path, default=Path.home() / 'nixos')
    parser.add_argument('--automatic', action='store_true')
    args = parser.parse_args()
    cache_dir = Path(os.environ.get('XDG_CACHE_HOME') or Path.home() / '.cache')
    try:
        check(args.flake.resolve(), cache_dir / 'flake-updates.json', args.automatic)
    except (OSError, KeyError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f'flake-check-updates: {error}')
