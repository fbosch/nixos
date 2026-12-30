import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import check_updates as checker

OLD = 'a' * 40
NEW = 'b' * 40


def github(**options):
    return {
        'original': {'type': 'github', 'owner': 'example', 'repo': 'project', **options},
        'locked': {'rev': OLD},
    }


class RevisionTests(unittest.TestCase):
    @patch('check_updates.subprocess.check_output')
    def test_tag_and_branch(self, lookup):
        lookup.return_value = f'{OLD}\trefs/tags/v1\n{NEW}\trefs/tags/v1^{{}}\n'
        self.assertEqual(checker.remote_revision(github(ref='v1')), NEW)
        lookup.return_value += f'{OLD}\trefs/heads/v1\n'
        self.assertIsNone(checker.remote_revision(github(ref='v1')))
        lookup.return_value = f'{NEW}\trefs/heads/v1\n'
        self.assertEqual(checker.remote_revision(github(ref='v1')), NEW)

    @patch('check_updates.subprocess.check_output')
    def test_flakehub(self, lookup):
        pinned = 'https://api.flakehub.com/f/pinned/example/project/1/archive'
        node = {
            'original': {'type': 'tarball', 'url': 'https://flakehub.com/f/example/project/1'},
            'locked': {'rev': OLD, 'url': pinned},
        }
        lookup.return_value = pinned
        self.assertEqual(checker.remote_revision(node), OLD)
        lookup.return_value = pinned + '-changed'
        self.assertIsNone(checker.remote_revision(node))

    def test_fallback_and_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / 'flake-updates.json'
            nodes = {
                'root': {'inputs': {'fixed': 'a', 'remote': 'b', 'alias': ['fixed']}},
                'a': github(rev=OLD),
                'b': github(),
            }
            lock = root / 'flake.lock'
            lock.write_text(json.dumps({'root': 'root', 'nodes': nodes}))
            (root / 'flake.nix').touch()

            def fallback(cmd, **kwargs):
                self.assertEqual(cmd[:5], ['nix', 'flake', 'update', 'remote', '--flake'])
                nodes['b']['locked']['rev'] = NEW
                Path(cmd[-1]).write_text(json.dumps({'root': 'root', 'nodes': nodes}))

            timeout = subprocess.TimeoutExpired('git', 10)
            with patch('check_updates.subprocess.check_output', side_effect=timeout), \
                    patch('check_updates.subprocess.run', side_effect=fallback):
                checker.check(root, cache, True)
            saved = cache.read_bytes()
            self.assertEqual(json.loads(saved)['updates'], [{
                'name': 'remote', 'currentRev': OLD, 'newRev': NEW,
                'currentShort': OLD[:7], 'newShort': NEW[:7],
            }])
            with patch('check_updates.discover', side_effect=timeout):
                checker.check(root, cache, True)
                with self.assertRaises(subprocess.TimeoutExpired):
                    checker.check(root, cache, False)
                (root / 'flake.nix').write_text('# changed')
                with self.assertRaises(subprocess.TimeoutExpired):
                    checker.check(root, cache, True)
            self.assertEqual(cache.read_bytes(), saved)
