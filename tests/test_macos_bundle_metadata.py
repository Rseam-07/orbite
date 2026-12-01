import unittest

from macos_bundle_metadata import binary_macos_minimum, plist_minimums, version_tuple


class MacBundleMetadataTests(unittest.TestCase):
    def test_modern_ignores_sdk_and_other_platforms(self):
        template = "\nLoad command 7\n cmd LC_BUILD_VERSION\n cmdsize 32\n platform {}\n minos {}\n sdk 15.5\n"
        for platform in ("MACOS", "macos", "1"):
            with self.subTest(platform=platform):
                commands = template.format("IOS", "18.1") + template.format(platform, "12.0")
                self.assertEqual(binary_macos_minimum(commands), (12, 0, 0))

    def test_legacy_and_numeric_order(self):
        commands = """
Load command 2
      cmd LC_VERSION_MIN_MACOSX
  cmdsize 16
  version 12.1
      sdk 13.0
Load command 3
      cmd LC_BUILD_VERSION
     platform 1
     minos 12.10.1
     sdk 15.5
"""
        self.assertEqual(binary_macos_minimum(commands), (12, 10, 1))
        self.assertGreater(version_tuple("12.10"), version_tuple("12.9"))

    def test_refuses_missing_or_malformed_minimum(self):
        with self.assertRaises(ValueError):
            binary_macos_minimum("Load command 0\n cmd LC_BUILD_VERSION\n platform IOS\n minos 10.0")
        with self.assertRaises(ValueError):
            binary_macos_minimum("Load command 0\n cmd LC_BUILD_VERSION\n platform 1\n sdk 15.5")

    def test_plist_reads_only_the_selected_architecture_override(self):
        info = {"LSMinimumSystemVersion": "12.0",
                "LSMinimumSystemVersionByArchitecture": {"arm64": "12.0.0", "x86_64": "13.1"}}
        self.assertEqual(dict(plist_minimums(info, "arm64")), {
            "LSMinimumSystemVersion": (12, 0, 0),
            "LSMinimumSystemVersionByArchitecture.arm64": (12, 0, 0),
        })
        self.assertEqual(dict(plist_minimums(info, "x86_64"))[
            "LSMinimumSystemVersionByArchitecture.x86_64"], (13, 1, 0))
