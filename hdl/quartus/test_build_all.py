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

"""Exercise the batch driver with a recording single-image build."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest


WORKER = """#!/usr/bin/env python3
import json, os, signal, subprocess, sys, time
from pathlib import Path

if sys.argv[1:] == ['--child']:
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    Path('child-started').touch()
    time.sleep(5)
    Path('orphan-finished').touch()
    sys.exit(0)

args = sys.argv[1:]
name = '-'.join(args[args.index(flag) + 1] for flag in ('-b', '-r', '-s'))
Path(name + '.json').write_text(json.dumps(args))
print(name, flush=True)
if os.getenv('CHECK_PARALLEL'):
    deadline = time.monotonic() + 10
    while len(list(Path('.').glob('*.json'))) < int(os.environ['CHECK_PARALLEL']):
        if time.monotonic() >= deadline:
            sys.exit('release image workers did not start together')
        time.sleep(0.02)
if os.getenv('HOSTED_FAILURE'):
    if name == os.environ['HOSTED_FAILURE']:
        sys.exit(7)
    time.sleep(0.2)
    Path(name + '.done').touch()
if os.getenv('FAIL_IMAGE'):
    if name == 'bladeRF-hosted-40':
        subprocess.run([sys.executable, __file__, '--child'])
    elif name == os.environ['FAIL_IMAGE']:
        deadline = time.monotonic() + 8
        while not Path('child-started').exists() and time.monotonic() < deadline:
            time.sleep(0.02)
        sys.exit(7)
    else:
        time.sleep(6)
"""


class BuildAll(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.driver = self.directory / 'driver'
        shutil.copy(Path(__file__).with_name('build_bladerf.sh'), self.driver)
        worker = self.directory / 'build_bladerf.sh'
        worker.write_text(WORKER)
        worker.chmod(0o755)

    def build(self, *args, **env):
        return subprocess.run([str(self.driver), *args], cwd=self.directory,
                              env=dict(os.environ, **env), timeout=12,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              universal_newlines=True)

    public_images = {'{}-{}-{}'.format(board, revision, size)
                     for revision in ('hosted', 'adsb')
                     for board, sizes in (('bladeRF', ('40', '115')),
                                          ('bladeRF-micro', ('A4', 'A5', 'A9')))
                     for size in sizes} | {'bladeRF-micro-wlan-A9'}

    def test_all_images_and_options(self):
        classic = {'bladeRF-{}-{}'.format(revision, size)
                   for revision in ('atsc_tx', 'fsk_bridge', 'headless', 'qpsk_tx')
                   for size in ('40', '115')}
        foxhunt = {'bladeRF-micro-foxhunt-' + size for size in ('A4', 'A5', 'A9')}
        self.check_images('--all', self.public_images | classic | foxhunt)

    def test_public_downloads(self):
        self.check_images('--release', self.public_images)

    def check_images(self, mode, expected):
        options = ['-k', '-D', '-S', '3', '-a', 'probe with spaces.stp']
        result = self.build(mode, *options, CHECK_PARALLEL=str(len(expected)))
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(result.stdout.count('Building '), len(expected), result.stdout)
        self.assertEqual({f.stem for f in self.directory.glob('*.json')}, expected)
        for image in expected:
            args = json.loads((self.directory / (image + '.json')).read_text())
            self.assertEqual(args[6:], options)
            log = self.directory / 'build_logs' / (image + '.log')
            self.assertIn(image, log.read_text())

    def test_first_failure_stops_other_builds(self):
        result = self.build('--all', FAIL_IMAGE='bladeRF-micro-foxhunt-A9')
        self.assertEqual(result.returncode, 7, result.stdout)
        self.assertIn('bladeRF-micro-foxhunt-A9', result.stdout)
        self.assertTrue((self.directory / 'child-started').exists())
        time.sleep(5)
        self.assertFalse((self.directory / 'orphan-finished').exists())

    def test_fitter_seed(self):
        hdl = self.directory / 'hdl'
        (hdl / 'quartus').mkdir(parents=True)
        self.driver = hdl / 'quartus/driver'
        shutil.copy(self.directory / 'driver', self.driver)
        for platform in ('bladerf-micro', 'bladerf'):
            build = Path('fpga/platforms', platform, 'build')
            (hdl / build).mkdir(parents=True)
            shutil.copy(Path(__file__).resolve().parents[1] / build / 'platform.conf',
                        hdl / build)
            (hdl / build / 'ip.ipx').touch()
            (hdl / build.parent / 'software/bladeRF_nios').mkdir(parents=True)
        (hdl / 'fpga/platforms/bladerf-micro/software/foxhunt').mkdir()

        for name, command in (('quartus_sh', 'echo "$@"'),
                              ('nios2-bsp-create-settings', ': > bladeRF_nios_bsp/mem_init.mk'),
                              ('qsys-script', ':'), ('qsys-generate', ':'), ('make', ':')):
            tool = self.directory / name
            tool.write_text('#!/bin/sh\n'
                            'test "$LC_ALL" = C || '
                            '{ echo "$0 inherited LC_ALL=$LC_ALL"; exit 1; }\n'
                            + command + '\n')
            tool.chmod(0o755)
        path = str(self.directory) + os.pathsep + os.environ['PATH']

        for board, rev, size, version, seed in (
                ('bladeRF', 'atsc_tx', '115', '20.1', '2'),
                ('bladeRF', 'atsc_tx', '115', '23.1', '2'),
                ('bladeRF', 'atsc_tx', '40', '20.1', '1'),
                ('bladeRF', 'hosted', '115', '20.1', '1'),
                ('bladeRF-micro', 'hosted', 'A4', '20.1', '8'),
                ('bladeRF-micro', 'hosted', 'A4', '23.1', '8'),
                ('bladeRF-micro', 'hosted', 'A9', '20.1', '1'),
                ('bladeRF-micro', 'hosted', 'A9', '23.1', '2'),
                ('bladeRF-micro', 'adsb', 'A4', '20.1', '4'),
                ('bladeRF-micro', 'adsb', 'A9', '20.1', '4'),
                ('bladeRF-micro', 'adsb', 'A5', '20.1', '1'),
                ('bladeRF-micro', 'adsb', 'A4', '23.1', '2'),
                ('bladeRF-micro', 'adsb', 'A9', '23.1', '1'),
                ('bladeRF-micro', 'foxhunt', 'A4', '20.1', '1'),
                ('bladeRF-micro', 'foxhunt', 'A4', '23.1', '5'),
                ('bladeRF-micro', 'foxhunt', 'A5', '20.1', '5'),
                ('bladeRF-micro', 'foxhunt', 'A5', '23.1', '1'),
                ('bladeRF-micro', 'wlan', 'A9', '20.1', '3'),
                ('bladeRF-micro', 'wlan', 'A9', '23.1', '1')):
            (self.directory / 'version.txt').write_text('Version=' + version + '\n')
            override = '2' if seed == '1' else '1'
            for options, expected in (([], seed), (['-S', override], override)):
                with self.subTest(board=board, rev=rev, size=size, version=version,
                                  options=options):
                    result = self.build('-b', board, '-r', rev, '-s', size, '-l', 'gen',
                                        *options, QUARTUS_ROOTDIR=str(self.directory),
                                        PATH=path, LC_ALL='C.UTF-8')
                    self.assertEqual(result.returncode, 0, result.stdout)
                    self.assertRegex(result.stdout, ' -seed ' + expected + r'\s')

    def test_hosted_seed_override(self):
        for options in ([], ['-S', '1']):
            with self.subTest(options=options):
                result = self.build('-H', *options)
                self.assertEqual(result.returncode, 0, result.stdout)
                records = list(self.directory.glob('*.json'))
                self.assertEqual(len(records), 5)
                for record in records:
                    self.assertEqual(json.loads(record.read_text())[6:], options)

    def test_hosted_finishes_remaining_images_and_returns_one(self):
        result = self.build('-H', HOSTED_FAILURE='bladeRF-micro-hosted-A5')
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertEqual(len(list(self.directory.glob('*.done'))), 4)

    def test_image_submodules(self):
        source = Path(__file__).resolve().parent
        repo = self.directory / 'checkout'
        quartus = repo / 'hdl/quartus'
        quartus.mkdir(parents=True)
        self.driver = quartus / 'driver'
        shutil.copy(source / 'build_bladerf.sh', self.driver)
        shutil.copy(self.directory / 'build_bladerf.sh', quartus)
        for board in ('bladerf', 'bladerf-micro'):
            conf = Path('fpga/platforms', board, 'build/platform.conf')
            (repo / 'hdl' / conf).parent.mkdir(parents=True)
            shutil.copy(source.parent / conf, repo / 'hdl' / conf)

        env = dict(GIT_ALLOW_PROTOCOL='file', GIT_CONFIG_NOSYSTEM='1',
                   GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_COUNT='0',
                   GIT_CONFIG_PARAMETERS='', BLADERF_BATCH_WORKER='',
                   QUARTUS_ROOTDIR=str(self.directory))
        for tool in ('quartus_sh', 'qsys-generate', 'nios2-bsp-create-settings'):
            (self.directory / tool).symlink_to(shutil.which('true'))
        env['PATH'] = str(self.directory) + os.pathsep + os.environ['PATH']
        (self.directory / 'version.txt').write_text('Version=1.0\n')
        marker = 'Detected Quartus II 1.0'

        def git(cwd, *args):
            return subprocess.check_output(
                ['git', '-C', str(cwd), '-c', 'user.name=fixture',
                 '-c', 'user.email=fixture@invalid', *args],
                env=dict(os.environ, **env), stderr=subprocess.STDOUT,
                universal_newlines=True).strip()

        upstream = self.directory / 'no-OS'
        upstream.mkdir()
        git(upstream, 'init', '-q')
        git(upstream, 'commit', '-q', '--allow-empty', '-m', 'pin')
        pin = git(upstream, 'rev-parse', 'HEAD')
        git(upstream, 'commit', '-q', '--allow-empty', '-m', 'newer')
        newer = git(upstream, 'rev-parse', 'HEAD')
        git(repo, 'init', '-q')
        adi = 'thirdparty/analogdevicesinc/no-OS'
        fsk = 'host/utilities/bladeRF-fsk'
        missing = str(self.directory / 'unavailable')
        for path in (adi, fsk):
            key = 'submodule.' + path
            git(repo, 'config', '-f', '.gitmodules', key + '.path', path)
            url = str(upstream) if path == adi else missing
            git(repo, 'config', '-f', '.gitmodules', key + '.url', url)
            git(repo, 'update-index', '--add', '--cacheinfo', '160000', pin, path)
        git(repo, 'add', '.gitmodules', 'hdl')
        git(repo, 'commit', '-q', '-m', 'record image inputs')

        for revision in ('hosted', 'fsk_bridge'):
            result = self.build('-b', 'bladeRF', '-r', revision, '-s', '40', **env)
            self.assertIn(marker, result.stdout)
            self.assertFalse((repo / adi / '.git').exists())
            git(repo, 'config', 'submodule.' + adi + '.url', missing)
        for selection in (('-b', 'bladeRF-micro', '-r', 'foxhunt', '-s', 'A4'),
                          ('--all',), ('--release',), ('-H',)):
            result = self.build(*selection, **env)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(adi, result.stdout)
            self.assertNotIn('Building ', result.stdout)
            self.assertNotIn(marker, result.stdout)

        git(repo, 'config', 'submodule.' + adi + '.url', str(upstream))
        result = self.build('-b', 'bladeRF-micro', '-r', 'hosted', '-s', 'A4', **env)
        self.assertIn(marker, result.stdout)
        self.assertEqual(git(repo / adi, 'rev-parse', 'HEAD'), pin)
        git(repo / adi, 'checkout', '-q', newer)
        result = self.build('--all', **env)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(result.stdout.count('Building '), 22)
        self.assertEqual(git(repo / adi, 'rev-parse', 'HEAD'), pin)
        self.assertFalse((repo / fsk / '.git').exists())

    def test_conflicting_selection(self):
        for args in (('--all', '-H'), ('-s', '115', '--all'), ('--jobs', '2'),
                     ('--release', '--all'), ('-H', '--release'), ('--release', 'extra')):
            with self.subTest(args=args):
                self.assertNotEqual(self.build(*args).returncode, 0)
                self.assertFalse(list(self.directory.glob('*.json')))


if __name__ == '__main__':
    unittest.main()
