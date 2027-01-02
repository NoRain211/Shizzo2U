# SPDX-License-Identifier: GPL-3.0-or-later
"""Keeps the player-facing docs in step with each other."""
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
GUIDES = ("test-release.md", "test-release-linux.md", "test-release-macos.md")


def doc(name):
    return (ROOT / "docs" / name).read_text(encoding="utf-8")


class DocsSyncTests(unittest.TestCase):
    def test_release_version_matches(self):
        version = re.search(r"Current release: \*\*([\d.]+)\*\*", doc("features.md")).group(1)
        for name in GUIDES:
            with self.subTest(name):
                self.assertTrue(doc(name).split("\n", 1)[0].endswith(f" - {version}"))

    def test_guides_carry_no_stale_or_copied_claims(self):
        for name in GUIDES:
            with self.subTest(name):
                text = " ".join(doc(name).split())
                self.assertNotIn("voice chat is not supported", text)
                self.assertNotIn("game says a player left", text)
                if name != "test-release.md":
                    self.assertNotIn("On Windows", text)


if __name__ == "__main__":
    unittest.main()
