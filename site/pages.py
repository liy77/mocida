"""Assemble the Pages site from the documented toolkit and its examples."""
import json
import shutil
import sys
from pathlib import Path
import generate

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root))
from build import package_mui_examples

out = root / 'build' / 'pages'
web = out / 'play'
sys.stdout.reconfigure(encoding='utf-8')
generate.OUT = out
generate.generate()
shutil.copytree(root / 'site' / 'showcase', out, dirs_exist_ok=True)
shutil.copytree(root / 'mocida-rs' / 'mui-dev' / 'web', web)
for f in ('mui_web.wasm', 'mui-web.js'):
    shutil.copy2(root / 'site' / 'runtime' / f, web)
package_mui_examples(root / 'mui' / 'examples', web)
shutil.copy2(out / 'drop.mui', web)
shutil.copy2(root / 'mocida' / 'licenses' / 'Rune-MIT.txt', out)
shutil.copy2(root / 'LICENSE.md', out)
shutil.copy2(root / 'LICENSE.md', web)
shutil.copy2(out / 'Rune-MIT.txt', web)
index = out / 'index.html'
total = len(json.loads((web / 'examples.json').read_text(encoding='utf8')))
index.write_text(index.read_text(encoding='utf8').replace('{{count}}', str(total)), encoding='utf8')
(out / '.nojekyll').touch()
