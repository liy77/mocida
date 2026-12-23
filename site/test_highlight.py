"""Regression tests for the copyable examples in the guides."""
import html
import re
import unittest

from generate import COUNTER
from highlight import code_block


class HighlightTests(unittest.TestCase):
    def test_round_trip(self):
        for source in [COUNTER, "  {} ", "", 'Text("<&>")\n}\n', "int main(void) { return 0; }\n"]:
            with self.subTest(source=source):
                markup = code_block(source)
                self.assertEqual(html.unescape(re.sub(r"<[^>]*>", "", markup)), source)

    def test_swatch_does_not_duplicate_color(self):
        markup = code_block("Text(color: #112233)")
        self.assertIn('style="--swatch:#112233"', markup)
        self.assertEqual(markup.count(">#112233<"), 1)
