"""Regression tests for localized documentation shell assets and links."""
import hashlib
import unittest

from generate import STATIC, page_shell


class PageShellTests(unittest.TestCase):
    def test_css_version_tracks_source_bytes_without_changing_route_links(self):
        expected = hashlib.sha256((STATIC / "site.css").read_bytes()).hexdigest()[:12]
        for lang in ("en", "pt", "ja"):
            with self.subTest(lang=lang):
                markup = page_shell("Test", "<main>Test</main>", lang=lang,
                                    page="mui.html", active="mui")
                self.assertIn(f'href="../site.css?v={expected}"', markup)
                self.assertIn('data-ui="mui" href="mui.html" aria-current="page"', markup)
                self.assertIn(f'hreflang="{lang}" href="../{lang}/mui.html"', markup)
