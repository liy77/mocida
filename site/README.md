# Mocida docs site

Gerador estático a partir dos headers UIKit (`mocida/src/headers/uikit`) e dos guias (`VISUAL.md`, `mui/STYLE.md`, …).

```bash
python site/generate.py           # gera site/out
python site/generate.py --serve   # gera + serve em http://127.0.0.1:8765
```

A interface em `static/docs.mui` controla navegação, busca, filtros, animação
e o exemplo de sinais do Mikasa. O host monta os controles no fluxo do HTML
com `documentFlow`. O texto dos guias e os links são gerados em HTML para
leitura sem JavaScript. O desenho em `static/cube.js` projeta uma malha
arredondada no Canvas do MocidaUI. A página respeita a redução de movimento.
O gerador colore os exemplos durante o build com `highlight.py`.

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
