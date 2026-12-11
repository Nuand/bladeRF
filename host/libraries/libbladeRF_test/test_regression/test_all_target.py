#!/usr/bin/env python3
#
# This file is part of the bladeRF project:
#   http://www.github.com/nuand/bladeRF
#
# Copyright (C) 2026 Nuand LLC
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

"""Run the production test_all target with recording build and test commands."""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


class TestAllTarget(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        source = self.root / 'host/libraries/libbladeRF_test/test_regression'
        source.mkdir(parents=True)
        self.build = self.root / 'host/build'
        quartus = self.root / 'hdl/quartus'
        quartus.mkdir(parents=True)
        self.log = self.root / 'calls'
        # Configure just the real target, without building its host prerequisites.
        rules = Path(__file__).with_name('CMakeLists.txt').read_text()
        target = re.search(r'^add_custom_target\(test_all\s.*?\)\s*$',
                           rules, re.MULTILINE | re.DOTALL).group()
        (source / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.11)\nproject(regression NONE)\n'
            'add_executable(regression IMPORTED)\n'
            'set_target_properties(regression PROPERTIES IMPORTED_LOCATION '
            '"${CMAKE_CURRENT_SOURCE_DIR}/regression")\n' + target + '\n')
        for path, label in [(source / 'regression', 'gtest'),
                            (quartus / 'build_bladerf.sh', 'quartus')]:
            path.write_text('#!/bin/sh\nprintf "%s\\n" "' + label +
                            ' $*" >> "$TEST_ALL_LOG"\n'
                            'test "$TEST_ALL_FAIL" != "' + label + '"\n')
            path.chmod(0o755)
        self.build.mkdir(parents=True)
        subprocess.run([CMAKE, str(source)], cwd=str(self.build),
                       check=True, stdout=subprocess.PIPE)

    def run_target(self, fail=''):
        result = subprocess.run([CMAKE, '--build', str(self.build), '--target',
                                 'test_all'], stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, universal_newlines=True,
                                env=dict(os.environ, TEST_ALL_LOG=str(self.log),
                                         TEST_ALL_FAIL=fail))
        return result, self.log.read_text().splitlines()

    def selected(self, selector):
        listing = subprocess.check_output([RUNNER, '--gtest_list_tests', selector],
                                          universal_newlines=True)
        names = set()
        for line in listing.splitlines():
            item = line.split('#', 1)[0].rstrip()
            if item.endswith('.'):
                suite = item.strip()
            elif item.startswith('  ') and item.strip():
                name = suite + item.strip()
                if 'DISABLED_' not in name:
                    names.add(name)
        return names

    def test_aggregate_selection(self):
        result, calls = self.run_target()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual([line.split()[0] for line in calls],
                         ['gtest', 'gtest', 'gtest', 'quartus'])
        self.assertEqual(calls[3], 'quartus --all -D')
        filters = [next(arg for arg in line.split() if arg.startswith('--gtest_filter='))
                   for line in calls if line.startswith('gtest ')]
        ordinary = self.selected('--gtest_filter=*')
        synthesis = self.selected('--gtest_filter=synthesize_defaults/*:bitfile_ci/*')
        env = self.selected(filters[0]) | self.selected(filters[1])
        self.assertEqual(env, {'environment.hdl', 'environment.synthesis'})
        self.assertEqual(self.selected(filters[2]), ordinary - env - synthesis)
        self.assertIn('--gtest_output=json', calls[2].split())

    def test_agc_response_verdict(self):
        (self.root / 'hdl/fpga/platforms/bladerf-micro/modelsim').mkdir(parents=True)
        vsim = self.root / 'vsim'
        vsim.write_text('#!/bin/sh\nprintf "%s\\n" "$SIM_REPORT"\nexit "$SIM_STATUS"\n')
        vsim.chmod(0o755)
        complete = 'AGC response crossing: 36/36 cases passed'
        for report, status, expected in [
                ('Fatal: vsim caught SIGTERM. Closing vsimk kernel.', 0, 1),
                ('AGC response crossing: 35/36 cases passed', 0, 1),
                (complete, 1, 1), (complete, 0, 0)]:
            with self.subTest(report=report, status=status):
                result = subprocess.run([RUNNER, '--gtest_filter=hdl.agc_responses'],
                    cwd=self.build, env=dict(os.environ, PATH=str(self.root) + os.pathsep +
                    os.environ['PATH'], SIM_REPORT=report, SIM_STATUS=str(status)),
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
                self.assertIn(report, result.stdout)
                self.assertEqual(result.returncode, expected, result.stdout)

    def test_batch_failure_stops_target(self):
        result, calls = self.run_target(fail='quartus')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(calls[-1], 'quartus --all -D')


if __name__ == '__main__':
    CMAKE, RUNNER = sys.argv[1:3]
    del sys.argv[1:3]
    unittest.main()
