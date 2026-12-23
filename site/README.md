# Mocida docs site

Gerador estático a partir dos headers UIKit (`mocida/src/headers/uikit`) e dos guias (`VISUAL.md`, `mui/STYLE.md`, …).

```bash
python site/generate.py           # gera site/out
python site/generate.py --serve   # gera + serve em http://127.0.0.1:8765
```

Logo: `assets/logo.svg` (quadrados `#5271ff` × `#ff3131`).

## GitHub Pages

Rode `python site/pages.py` na raiz e sirva a saída com
`python -m http.server 8765 --bind 127.0.0.1 --directory build/pages`.
A página inicial em inglês e português monta `showcase/mark.mui` com o
host WebGPU. As páginas en, pt e ja continuam disponíveis. A publicação
na main também gera a referência Doxygen.

O Pages usa os dois artefatos em `site/runtime` para dispensar o checkout
externo de Mikasa no servidor. Quando o runtime mudar, compile com
`python build.py mui-web` e atualize `mui-web.js` e `mui_web.wasm`
a partir de `build/mui-web/dist`. O host JS, os exemplos e seus recursos
são incluídos diretamente dos fontes em cada publicação.
