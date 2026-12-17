#!/usr/bin/env vpython3

# Copyright (c) 2022 The WebRTC project authors. All Rights Reserved.
#
# Use of this source code is governed by a BSD-style license
# that can be found in the LICENSE file in the root of the source
# tree. An additional intellectual property rights grant can be found
# in the file PATENTS.  All contributing project authors may
# be found in the AUTHORS file in the root of the source tree.

import os
import sys

import unittest
from unittest import mock

_SCRIPT_DIR = os.path.dirname(os.path.realpath(__file__))
_SRC_DIR = os.path.normpath(os.path.join(_SCRIPT_DIR, '..', '..'))

if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)
import process_perf_results


class ProcessPerfResultsTest(unittest.TestCase):
    def test_configure_python_path(self):
        # pylint: disable=protected-access
        self.assertEqual(
            0,
            process_perf_results._configure_python_path(
                os.path.join(_SRC_DIR, 'out/Default')))

        from google.protobuf.internal import api_implementation
        expected_dir = os.path.realpath(
            os.path.join(_SRC_DIR, 'third_party', 'protobuf', 'python'))
        for mod_name in ('google', 'google.protobuf',
                         'google.protobuf.runtime_version'):
            self.assertIn(mod_name, sys.modules)
            mod_file = getattr(sys.modules[mod_name], '__file__', None)
            self.assertIsNotNone(mod_file)
            self.assertTrue(
                os.path.realpath(mod_file).startswith(expected_dir + os.sep),
                f'Expected {mod_name} under {expected_dir}, got {mod_file}')
        self.assertNotIn('google._upb', sys.modules)
        self.assertEqual(api_implementation.Type(), 'python')
        self.assertTrue(sys.dont_write_bytecode)

    def test_non_in_tree_modules_raise(self):
        cases = [
            ('google',
             mock.Mock(__file__=None,
                       __path__=['/fake/site-packages/google'])),
            ('google',
             mock.Mock(__file__='/fake/site-packages/google/__init__.py')),
            ('google.protobuf',
             mock.Mock(__file__='/fake/site-packages/google/protobuf')),
        ]
        orig_sys_path = list(sys.path)
        try:
            for mod_name, fake_mod in cases:
                with self.subTest(mod_name=mod_name):
                    with mock.patch.dict(sys.modules, {mod_name: fake_mod}):
                        # pylint: disable=protected-access
                        with self.assertRaises(RuntimeError):
                            process_perf_results._configure_python_path(
                                os.path.join(_SRC_DIR, 'out/Default'))
        finally:
            sys.path[:] = orig_sys_path

    def test_upload_to_dashboard(self):
        outdir = os.path.join(_SRC_DIR, 'out/Default')
        args = mock.Mock(
            build_properties='{' + '"outdir":"' + outdir + '", ' +
            '"perf_dashboard_machine_group":"mock_machine_group", ' +
            '"bot":"mock_bot", ' +
            '"webrtc_git_hash":"mock_webrtc_git_hash", ' +
            '"commit_position":"123456", ' +
            '"build_page_url":"mock_build_page_url", ' +
            '"dashboard_url":"mock_dashboard_url"' + '}',
            summary_json='mock_sumary_json',
            task_output_dir='mock_task_output_dir',
            test_suite='mock_test_suite',
        )
        perftest_output = mock.Mock(
            absolute=lambda: 'dummy_path/perftest-output.pb',
            is_file=lambda: True,
        )
        with mock.patch('pathlib.Path.rglob') as mocked_rglob:
            with mock.patch(
                    'catapult_uploader.UploadToDashboard') as mocked_upload:
                mocked_rglob.return_value = [perftest_output]
                mocked_upload.return_value = 0
                # pylint: disable=protected-access
                self.assertEqual(
                    0, process_perf_results._upload_to_dashboard(args))

                import catapult_uploader
                mocked_upload.assert_called_once_with(
                    catapult_uploader.UploaderOptions(
                        perf_dashboard_machine_group='mock_machine_group',
                        bot='mock_bot',
                        test_suite='mock_test_suite',
                        webrtc_git_hash='mock_webrtc_git_hash',
                        commit_position='123456',
                        build_page_url='mock_build_page_url',
                        dashboard_url='mock_dashboard_url',
                        input_results_file=perftest_output.absolute()))


if (__name__) == '__main__':
    unittest.main()
