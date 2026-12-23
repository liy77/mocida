# Mocida docs site

Gerador estático a partir dos headers UIKit (`mocida/src/headers/uikit`) e dos guias (`VISUAL.md`, `mui/STYLE.md`, …).

```bash
python site/generate.py           # gera site/out
python site/generate.py --serve   # gera + serve em http://127.0.0.1:8765
```

O backend de documentos do MocidaUI usa Python 3 e Node 20+. A página
inicial vem de `views/Home.mui` e o layout dos artigos de `views/Guide.mui`.
O compilador importa o conteúdo rico dos guias, tabelas e a referência C.
Cada rota tem uma árvore completa em `*.page.mui`, inclusive títulos, texto,
links, imagens, blocos de código e rodapé. O parser `mui-syntax` em WebAssembly
valida a árvore. O backend emite HTML semântico a partir dela durante o build,
com CSS para o tema e layout responsivo. O build falha se perder conteúdo.
As views de documento são específicas do alvo web.

A camada de sinais em `static/docs.mui` ativa busca, filtros, animação
e o exemplo do Mikasa. O desenho em `static/cube.js` projeta a malha no Canvas.
Os artigos continuam acessíveis com JavaScript desativado.

Para recompilar o parser, use o repositório Mikasa ao lado de Mocida, com
as crates da revisão 5ef57b2, e execute na raiz de Mocida

```sh
rustup target add wasm32-unknown-unknown
cargo build --manifest-path mocida-rs/mui-document/Cargo.toml --release --locked --target wasm32-unknown-unknown
cp mocida-rs/mui-document/target/wasm32-unknown-unknown/release/mui_document.wasm site/document/
```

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
