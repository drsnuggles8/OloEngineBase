"""The parts of build_graph_report.py that a wrong answer would come out of unnoticed."""
from pathlib import Path
import struct
import tempfile
import unittest

import build_graph_report as report


def path_record(name, index):
    data = name.encode()
    data += b"\0" * (-len(data) % 4)
    return struct.pack("<I", len(data) + 4) + data + struct.pack("<I", ~index & 0xFFFFFFFF)


def deps_record(output, inputs):
    body = struct.pack("<iQ", output, 1) + struct.pack(f"<{len(inputs)}i", *inputs)
    return struct.pack("<I", len(body) | 0x80000000) + body


class NinjaDepsTest(unittest.TestCase):
    def read(self, data):
        with tempfile.TemporaryDirectory(prefix="olo-build-graph-") as directory:
            path = Path(directory) / ".ninja_deps"
            path.write_bytes(data)
            return report.read_ninja_deps(path)

    def test_later_record_wins_and_a_cut_off_one_is_ignored(self):
        data = b"# ninjadeps\n" + struct.pack("<i", 4)
        data += path_record("a.obj", 0) + path_record("..\\x.h", 1) + path_record("y.h", 2)
        data += deps_record(0, [1]) + deps_record(0, [1, 2])
        self.assertEqual(self.read(data), {"a.obj": ["../x.h", "y.h"]})
        self.assertEqual(self.read(data + deps_record(0, [2])[:-2]), {"a.obj": ["../x.h", "y.h"]})

    def test_unknown_version_is_refused(self):
        with self.assertRaises(SystemExit):
            self.read(b"# ninjadeps\n" + struct.pack("<i", 9))


class NinjaEdgesTest(unittest.TestCase):
    def test_inputs_stop_at_the_libraries_and_escapes_are_undone(self):
        graph = ("rule X\n  command = y\n"
                 "build tests\\T.exe | T.lib$:Debug: LINK__T a\\one.cpp.obj a\\two$ b.cpp.obj | E.lib || order\n"
                 "build a\\one.cpp.obj: CXX C$:\\repo\\one.cpp || order\n")
        with tempfile.TemporaryDirectory(prefix="olo-build-graph-") as directory:
            (Path(directory) / "CMakeFiles").mkdir()
            (Path(directory) / "CMakeFiles/impl-Debug.ninja").write_text(graph, encoding="utf-8")
            edges = report.read_ninja_edges(Path(directory), "Debug")
        self.assertEqual(edges["tests/T.exe"], ["a/one.cpp.obj", "a/two b.cpp.obj"])
        self.assertEqual(edges["a/one.cpp.obj"], ["C:/repo/one.cpp"])


class ObjectSecondsTest(unittest.TestCase):
    def test_a_source_compiled_by_two_targets_counts_twice(self):
        own = "OloCtl/CMakeFiles/oloctl.dir/Debug/src/OloCtl/A.cpp.obj"
        other = "OloEngine/tests/CMakeFiles/OloEngine-Tests.dir/Debug/__/__/OloCtl/src/OloCtl/A.cpp.obj"
        source = "C:/repo/OloCtl/src/OloCtl/A.cpp"
        edges = {own: [source], other: [source], "never/built.cpp.obj": [source], "x.obj": ["C:/vendor/x.cpp"]}
        weights = report.object_seconds(edges, {own, other, "x.obj"}, {own: 2.0, other: 3.0}, "C:/Repo",
                                        {"oloctl/src/oloctl/a.cpp": "OloCtl/src/OloCtl/A.cpp"})
        self.assertEqual(weights, {"OloCtl/src/OloCtl/A.cpp": [2.0, 3.0]})


class GraphTest(unittest.TestCase):
    def test_largest_cycle_comes_first(self):
        edges = {"a": ["b"], "b": ["c"], "c": ["a", "d"], "d": ["e"], "e": ["d"], "f": ["a"]}
        found = report.cycles("abcdef", edges)
        self.assertEqual([sorted(component) for component in found[:2]], [["a", "b", "c"], ["d", "e"]])
        self.assertEqual(report.reachable(["d"], edges), {"d", "e"})


class RebuildsTest(unittest.TestCase):
    # hub.h includes leaf.h; both files include hub.h, and direct.cpp includes leaf.h itself.
    INCLUDES = {"leaf.h": [], "hub.h": ["leaf.h"], "through.cpp": ["hub.h"], "direct.cpp": ["hub.h", "leaf.h"]}
    WEIGHTS = {"through.cpp": [10.0], "direct.cpp": [1.0]}

    def rebuilds(self, *commits):
        return report.Rebuilds(self.WEIGHTS, [set(commit) for commit in commits], {"leaf.h", "hub.h"})

    def saved(self, rebuilds):
        cut = report.without(self.INCLUDES, [("hub.h", "leaf.h")])
        return rebuilds.lost(rebuilds.bits(self.INCLUDES), rebuilds.bits(cut))

    def test_a_commit_compiles_each_file_once(self):
        rebuilds = self.rebuilds(["leaf.h", "hub.h", "through.cpp"], ["through.cpp"], ["notes.md"])
        self.assertEqual(rebuilds.count(rebuilds.bits(self.INCLUDES)), (3, 21.0))

    def test_a_cut_saves_only_files_that_no_longer_reach_the_header(self):
        self.assertEqual(self.saved(self.rebuilds(["leaf.h"])), (1, 10.0))
        self.assertEqual(self.saved(self.rebuilds(["leaf.h", "hub.h"])), (0, 0.0))

    def test_a_cut_does_not_save_a_file_the_commit_changed(self):
        self.assertEqual(self.saved(self.rebuilds(["leaf.h", "through.cpp"])), (0, 0.0))

    def test_a_source_of_two_targets_is_two_objects(self):
        rebuilds = report.Rebuilds({"through.cpp": [10.0, 4.0]}, [{"leaf.h"}, {"through.cpp"}], {"leaf.h", "hub.h"})
        self.assertEqual(rebuilds.count(rebuilds.bits(self.INCLUDES)), (4, 28.0))
        self.assertEqual(self.saved(rebuilds), (2, 14.0))

    def test_headers_that_include_each_other(self):
        includes = {"a.h": ["b.h"], "b.h": ["a.h"], "x.cpp": ["a.h"], "y.cpp": ["b.h"]}
        bits = report.header_bits(includes, {"a.h": 0, "b.h": 1})
        self.assertEqual((bits["x.cpp"], bits["y.cpp"]), (3, 3))


if __name__ == "__main__":
    unittest.main()
