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

from unittest.mock import MagicMock


_SCRIPT_DIR = os.path.dirname(os.path.realpath(__file__))
_SRC_DIR = os.path.abspath(os.path.join(_SCRIPT_DIR, os.pardir, os.pardir))


# This test requires the webrtc_dashboard_upload target to be built before
# running the tests.
def _configure_python_path():
    if _SCRIPT_DIR not in sys.path:
        sys.path.insert(0, _SCRIPT_DIR)
    import process_perf_results
    outdir = os.path.join(_SRC_DIR, 'out', 'Default')
    # pylint: disable=protected-access
    if process_perf_results._configure_python_path(outdir) != 0:
        raise ImportError(
            'Failed to configure Python path for catapult_uploader_test.')


def _create_histogram(name='hist',
                      master=None,
                      bot=None,
                      benchmark=None,
                      benchmark_description=None,
                      commit_position=None,
                      samples=None):
    hists = [catapult_uploader.histogram.Histogram(name, 'count')]
    if samples:
        for sample in samples:
            hists[0].AddSample(sample)
    histograms = catapult_uploader.histogram_set.HistogramSet(hists)
    if master:
        histograms.AddSharedDiagnosticToAllHistograms(
            catapult_uploader.reserved_infos.MASTERS.name,
            catapult_uploader.generic_set.GenericSet([master]))
    if bot:
        histograms.AddSharedDiagnosticToAllHistograms(
            catapult_uploader.reserved_infos.BOTS.name,
            catapult_uploader.generic_set.GenericSet([bot]))
    if commit_position:
        histograms.AddSharedDiagnosticToAllHistograms(
            catapult_uploader.reserved_infos.CHROMIUM_COMMIT_POSITIONS.name,
            catapult_uploader.generic_set.GenericSet([commit_position]))
    if benchmark:
        histograms.AddSharedDiagnosticToAllHistograms(
            catapult_uploader.reserved_infos.BENCHMARKS.name,
            catapult_uploader.generic_set.GenericSet([benchmark]))
    if benchmark_description:
        histograms.AddSharedDiagnosticToAllHistograms(
            catapult_uploader.reserved_infos.BENCHMARK_DESCRIPTIONS.name,
            catapult_uploader.generic_set.GenericSet([benchmark_description]))
    return histograms


class CatapultUploaderTest(unittest.TestCase):
    def setUp(self):
        mock_request = MagicMock(return_value=[200, None])
        catapult_uploader.httplib2.Http.request = mock_request

        self.histogram = _create_histogram(
            master='master',
            bot='bot',
            benchmark='benchmark',
            commit_position=123,
            benchmark_description='Benchmark description.',
            samples=[1, 2, 3])

    def test_send_histograms_set(self):
        url = 'http://notlocalhost'
        # pylint: disable=protected-access
        response, content = catapult_uploader._SendHistogramSet(
            url, self.histogram)
        self.assertEqual(response, 200)
        self.assertEqual(content, None)

    def test_send_histograms_set_localhost(self):
        url = 'http://localhost'
        # pylint: disable=protected-access
        response, content = catapult_uploader._SendHistogramSet(
            url, self.histogram)
        self.assertEqual(response, 200)
        self.assertEqual(content, None)


if (__name__) == '__main__':
    _configure_python_path()
    import catapult_uploader

    unittest.main()
