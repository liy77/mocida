"""Assemble the Pages site from the documented toolkit and its examples."""
import json
import shutil
import sys
from pathlib import Path
import generate
from document.pages import build as compile_views
from highlight import highlight

root = Path(__file__).resolve().parents[1]
out = root / 'build' / 'pages'
web = out / 'play'
sys.stdout.reconfigure(encoding='utf-8')
generate.OUT = out
generate.generate()
shutil.copytree(root / 'site' / 'showcase', out, dirs_exist_ok=True)
shutil.copy2(out / 'drop.mui', web)
shutil.copy2(root / 'mocida' / 'licenses' / 'Rune-MIT.txt', out)
shutil.copy2(root / 'LICENSE.md', out)
index = out / 'index.html'
total = len(json.loads((web / 'examples.json').read_text(encoding='utf8')))
sample = highlight((out / 'drop.mui').read_text(encoding='utf8').strip(), 'mui')
compile_views(out, home_only=True)
page = index.read_text(encoding='utf8').replace('{{count}}', str(total))
index.write_text(page.replace('<code></code>', f'<code>{sample}</code>'), encoding='utf8')
(out / '.nojekyll').touch()

compile_views(out)
