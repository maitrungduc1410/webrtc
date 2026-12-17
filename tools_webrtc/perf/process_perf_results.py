#!/usr/bin/env vpython3

# Copyright (c) 2022 The WebRTC project authors. All Rights Reserved.
#
# Use of this source code is governed by a BSD-style license
# that can be found in the LICENSE file in the root of the source
# tree. An additional intellectual property rights grant can be found
# in the file PATENTS.  All contributing project authors may
# be found in the AUTHORS file in the root of the source tree.
"""Adds build info to perf results and uploads them.

The tests don't know which bot executed the tests or at what revision, so we
need to take their output and enrich it with this information. We load the
proto from the tests, add the build information as shared diagnostics and then
upload it to the dashboard.

This script can't be in recipes, because we can't access the catapult APIs from
there. It needs to be here source-side.
"""

import argparse
import json
import os
import sys

from pathlib import Path


def _prepend_sys_path(path):
    if sys.path[:1] != [path]:
        if path in sys.path:
            sys.path.remove(path)
        sys.path.insert(0, path)


def _assert_in_tree_module(mod_name, expected_dir):
    mod = sys.modules.get(mod_name)
    if mod is None:
        return
    mod_file = getattr(mod, '__file__', None)
    expected_prefix = os.path.realpath(expected_dir) + os.sep
    if (not mod_file
            or not os.path.realpath(mod_file).startswith(expected_prefix)):
        raise RuntimeError('%s was imported from %s instead of in-tree %s' %
                           (mod_name, mod_file, expected_dir))


def _configure_python_path(outdir):
    # Avoid writing __pycache__/*.pyc into //third_party/protobuf/python/.
    sys.dont_write_bytecode = True
    os.environ['PROTOCOL_BUFFERS_PYTHON_IMPLEMENTATION'] = 'python'

    script_dir = os.path.dirname(os.path.realpath(__file__))
    checkout_root = os.path.abspath(
        os.path.join(script_dir, os.pardir, os.pardir))

    _prepend_sys_path(
        os.path.join(checkout_root, 'third_party', 'catapult', 'tracing'))
    protobuf_python_dir = os.path.join(checkout_root, 'third_party',
                                       'protobuf', 'python')
    _prepend_sys_path(protobuf_python_dir)

    for mod_name in ('google', 'google.protobuf'):
        _assert_in_tree_module(mod_name, protobuf_python_dir)

    # The webrtc_dashboard_upload gn rule will build the protobuf stub for
    # python, so put it in the path for this script before we attempt to import
    # it.
    histogram_proto_path = os.path.join(outdir, 'pyproto', 'tracing',
                                        'tracing', 'proto')
    _prepend_sys_path(histogram_proto_path)

    # Fail early in case the proto hasn't been built.
    from tracing.proto import histogram_proto
    for mod_name in ('google', 'google.protobuf'):
        _assert_in_tree_module(mod_name, protobuf_python_dir)
    if not histogram_proto.HAS_PROTO:
        print('Could not find histogram_pb2. You need to build the '
              'webrtc_dashboard_upload target before invoking this '
              'script. Expected to find '
              'histogram_pb2.py in %s.' % histogram_proto_path)
        return 1
    return 0


def _upload_to_dashboard(args):
    build_properties = json.loads(args.build_properties)
    exit_code = _configure_python_path(build_properties['outdir'])
    if exit_code != 0:
        return exit_code

    import catapult_uploader

    perftest_outputs = [
        path.absolute()
        for path in Path(args.task_output_dir).rglob('perftest-output*')
        if path.is_file()
    ]
    for perftest_output in perftest_outputs:
        uploader_options = catapult_uploader.UploaderOptions(
            perf_dashboard_machine_group=(
                build_properties['perf_dashboard_machine_group']),
            bot=build_properties['bot'],
            webrtc_git_hash=build_properties['webrtc_git_hash'],
            commit_position=build_properties['commit_position'],
            build_page_url=build_properties['build_page_url'],
            dashboard_url=build_properties['dashboard_url'],
            test_suite=args.test_suite,
            input_results_file=perftest_output,
        )
        exit_code = catapult_uploader.UploadToDashboard(uploader_options)
        if exit_code != 0:
            return exit_code
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-properties', help=argparse.SUPPRESS)
    parser.add_argument('--summary-json', help=argparse.SUPPRESS)
    parser.add_argument('--task-output-dir', help=argparse.SUPPRESS)
    parser.add_argument('--test-suite', help=argparse.SUPPRESS)
    parser.add_argument('-o', '--output-json', help=argparse.SUPPRESS)
    parser.add_argument('json_files', nargs='*', help=argparse.SUPPRESS)
    args = parser.parse_args()

    exit_code = _upload_to_dashboard(args)
    if exit_code != 0:
        with open(args.output_json, 'w') as output_file:
            json.dump({
                "global_tags": ["UNRELIABLE_RESULTS"],
                "missing_shards": [0]
            }, output_file)
        return exit_code
    return 0


if __name__ == '__main__':
    sys.exit(main())
