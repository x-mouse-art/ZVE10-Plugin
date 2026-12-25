"""Check the private file manifest without importing the device tool."""
import ast
from pathlib import Path
import unittest

SOURCE = Path(__file__).resolve().parents[1] / "tools" / "probe_zve10_runtime.py"
tree = ast.parse(SOURCE.read_text(encoding="utf-8"))


class TestCleanupManifest(unittest.TestCase):
    def test_manifest(self):
        constants = {}
        paths = []
        for n in tree.body:
            if not isinstance(n, ast.Assign) or not isinstance(n.targets[0], ast.Name):
                continue
            key = n.targets[0].id
            if key == "REMOTE_BOOT_GUARD":
                constants[key] = ast.literal_eval(n.value)
            if key == "REMOTE_CONFIG_PATHS":
                paths = [constants[x.id] if isinstance(x, ast.Name) else ast.literal_eval(x)
                         for x in n.value.elts]
        self.assertEqual(len(set(paths)), len(paths))
        files = {"/setting/zvc/cal.cfg", "/setting/zvc/share.ini",
                 "/setting/zvp/zvp_color.cfg", "/setting/zvp/zvp_looks.zplook",
                 "/setting/zvp/zvp_filter_log.cfg", "/setting/zvp/zvp_rec_lock.cfg",
                 "/setting/zvp/movie_snap.bin"}
        self.assertEqual(set(paths), files | {p+".tmp" for p in files} |
                         {"/setting/zvc/.share.ini.tmp",
                          "/tmp/zvp_prefs.bin", "/tmp/zvp_boot_guard", "/tmp/zvp_shutter.bin",
                          "/tmp/ZVP_OFF", "/tmp/ZVP_UNINSTALL"})
        self.assertTrue(all("*" not in p and ".." not in p for p in paths))


if __name__ == "__main__":
    unittest.main()
