"""Run the shipped world, stream and snapshot code against deterministic native calls."""
from pathlib import Path
import subprocess
import tempfile
import unittest

def function(text, signature):
    start = text.index(signature)
    brace = text.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'src/probe/src'


class SimulationTest(unittest.TestCase):
    def test_independent_worlds(self):
        replay = (SRC / 'probe_replay.mm').read_text()
        branch = (SRC / 'probe_replay_branch.inc').read_text()
        fixture = (ROOT / 'tests/host/simulation.cpp').read_text()
        source = fixture.replace('// WORLD IMPLEMENTATION', '\n'.join((
            function(replay, 'template <class T>\nT field('),
            replay[replay.index('struct ReplaySnapshotView {'):replay.index('dispatch_queue_t prediction_queue()')],
            function(replay, 'std::uint32_t next_generation('),
            function(replay, 'void *advance_replay_packet('),
            function(branch, 'void retain_submitted('),
            function(branch, 'bool branch_recordable('),
        )))
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'simulation'
            subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(SRC), '-x', 'c++', '-', '-o', str(exe)],
                           input=source, text=True, check=True)
            subprocess.run([str(exe)], check=True)
