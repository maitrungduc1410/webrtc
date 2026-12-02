#!/usr/bin/env vpython3

# Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
#
# Use of this source code is governed by a BSD-style license
# that can be found in the LICENSE file in the root of the source
# tree. An additional intellectual property rights grant can be found
# in the file PATENTS.  All contributing project authors may
# be found in the AUTHORS file in the root of the source tree.

import unittest
from unittest import mock

import gn_lib

_GN_OUTPUT = {
    ('refs', '//x.cc'): ['//:x'],
    ('refs', '//a.h'): ['//:a'],
    ('desc', '//:x', 'deps'): ['//:a'],
    ('desc', '//:x', 'sources'): ['//x.cc', '//y.cc'],
    ('desc', '//:a', 'public'): ['//a.h'],
}

_EDIT_CALL = mock.call((mock.ANY, 'edit', 'remove deps //:a', '//:x'),
                       capture_output=True,
                       text=True,
                       check=False)


def _prune(included, edit_result):
    with mock.patch.object(
            gn_lib,
            '_included_headers',
            side_effect=lambda path: included.get(path, set())), mock.patch(
                'subprocess.run', return_value=edit_result) as run:
        gn_lib.prune_unused_deps('main', [], 'out')
    return run.call_args_list


@mock.patch.object(gn_lib, 'removed_includes', return_value={'x.cc': {'a.h'}})
@mock.patch.object(gn_lib,
                   '_gn_list',
                   side_effect=lambda _, *args: _GN_OUTPUT.get(args, []))
class PruneUnusedDepsTest(unittest.TestCase):

    def test_removes_unused_dep(self, *_):
        edit = mock.Mock(returncode=0, stdout='', stderr='')
        self.assertEqual(_prune({}, edit), [_EDIT_CALL])

    def test_keeps_dep_still_included(self, *_):
        edit = mock.Mock(returncode=0, stdout='', stderr='')
        self.assertEqual(_prune({'y.cc': {'a.h'}}, edit), [])

    def test_reports_failed_edit(self, *_):
        for edit in (mock.Mock(returncode=0, stdout='WARNING: x', stderr=''),
                     mock.Mock(returncode=1, stdout='', stderr='error')):
            with self.subTest(edit=edit), mock.patch('builtins.print') as out:
                self.assertEqual(_prune({}, edit), [_EDIT_CALL])
                self.assertIn('Not removing //:a from //:x',
                              out.call_args.args[0])


class RemovedIncludesTest(unittest.TestCase):

    def test_parses_diff(self):
        diff = '\n'.join([
            'diff --git a/x.cc b/x.cc',
            '--- a/x.cc',
            '+++ b/x.cc',
            '@@ -3,3 +3,1 @@',
            '-#include "a.h"',
            '-#include <map>',
            '+#include "b.h"',
            'diff --git a/gone.cc b/gone.cc',
            '--- a/gone.cc',
            '+++ /dev/null',
            '-#include "c.h"',
        ])
        with mock.patch('subprocess.run',
                        side_effect=[
                            mock.Mock(stdout='base\n'),
                            mock.Mock(stdout=diff)
                        ]):
            self.assertEqual(gn_lib.removed_includes('main', []),
                             {'x.cc': {'a.h'}})


if __name__ == '__main__':
    unittest.main()
