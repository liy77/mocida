"""UI + curated page copy for Mocida docs (en / pt / ja)."""

from __future__ import annotations

LANGS = ("en", "pt", "ja")
LANG_LABELS = {"en": "English", "pt": "Português", "ja": "日本語"}
HTML_LANG = {"en": "en", "pt": "pt-BR", "ja": "ja"}


def t(lang: str, key: str) -> str:
    return UI[lang][key]


UI = {
    "en": {
        "mikasa_title": "Mikasa inside MocidaUI",
        "mikasa_body": "Mikasa supplies the expression syntax in .mui views. Press +1 to change the count signal and watch the label update. This example runs here in MocidaUI.",
        "mikasa_build": "To build the runtime from source, clone mikasa beside mocida. The Rust runtime uses the mui-syntax and mikasa-syntax crates from that checkout. The web build includes the parser in WebAssembly.",
        "counter": "Open full example",
        "copy": "Copy",
        "copied": "Copied",
        "short_docs": "Docs",
        "hero_copy": "Build native and web interfaces with MocidaUI. Start with a .mui view, style it with Liquid Glass, and bring 3D scenes to life.",
        "search": "Search docs",
        "nothing": "No results",
        "pause": "Pause rotation",
        "play": "Resume rotation",
        "explore": "API reference",
        "examples": "Examples",
        "mui_intro": "Create views, bind data and handle events in .mui files.",
        "style_intro": "Set up layouts, typography and adaptive sizing.",
        "visual_intro": "Explore Liquid Glass, reflections and animation.",
        "api_intro": "Look up C functions and types across {n} modules.",
        "nav_home": "Home",
        "nav_guide": "Guide",
        "nav_style": "Style",
        "nav_visual": "Visual",
        "nav_api": "API",
        "nav_mui": "MUI",
        "guides": "Guides",
        "api": "API",
        "overview": "Overview",
        "footer": "Mocida · docs generated from headers + guides",
        "hero_eyebrow": "UI toolkit · C · MUI",
        "hero_title": "Documentation",
        "hero_lead": "Native UIKit with Stack, Grid, Gaussian blur, sticky layout and the MUI dialect — generated straight from headers and repo guides.",
        "hero_start": "Get started",
        "hero_api": "Explore API · {n} symbols",
        "map_eyebrow": "map",
        "map_title": "Explore the docs",
        "card_style_p": "MUI properties, units (% / vw / vh / rem), animations and srcset.",
        "card_visual_p": "Blur, glass, reflection, fade, sheen — the visual engine underneath.",
        "card_api_p": "{n} UIKit modules indexed from `src/headers/uikit`.",
        "chip_guide": "guide",
        "chip_ref": "reference",
        "api_title": "UIKit API",
        "api_lead": "Index generated from `src/headers/uikit/*.h`. `/** … */` comments become docs; `UI*` prototypes without docs still appear.",
        "module": "module",
        "symbols": "symbols",
        "filter": "Filter symbols…",
        "params": "Parameters",
        "returns": "Returns",
        "notes": "Notes",
        "members": "Members",
        "col_name": "Name",
        "col_type": "Type / signature",
        "col_desc": "Description",
        "tech_en_note": "Technical guide kept in English; UI follows your language.",
        "docs_title": "Docs",
        "guide_fallback": """# Get started with Mocida

Mocida is the native C UI toolkit used by the **Astra** / **MocidaUI** host.

## Include

```c
#include <mocida/uikit/uikit.h>
```

## Typical flow

1. Create the window / app
2. Build the widget tree (`Stack`, `Grid`, `Text`, `Button`, …)
3. Apply fill, blur, sticky, etc.
4. Run the loop

## MUI

`.mui` / `.mika` files with a `view` are UI documents. With the Mikasa toolchain:

```bash
mikasa run app.mui
```

## Next steps

- [STYLE](style.html) — properties and units
- [VISUAL](visual.html) — visual effects
- [API](api.html) — C reference
""",
    },
    "pt": {
        "mikasa_title": "Mikasa no MocidaUI",
        "mikasa_body": "O MocidaUI usa expressões do Mikasa nas telas .mui. Clique em +1 para mudar o sinal count e veja o texto atualizar. O exemplo roda aqui mesmo no MocidaUI.",
        "mikasa_build": "Para compilar o runtime, clone mikasa ao lado de mocida. O runtime em Rust usa os crates mui-syntax e mikasa-syntax desse repositório. Na web, o parser já vem no WebAssembly.",
        "counter": "Abrir exemplo completo",
        "copy": "Copiar",
        "copied": "Copiado",
        "short_docs": "Docs",
        "hero_copy": "Crie interfaces nativas e web com MocidaUI. Comece com uma tela .mui, aplique Liquid Glass e dê vida a cenas 3D.",
        "search": "Buscar nos docs",
        "nothing": "Nenhum resultado",
        "pause": "Pausar rotação",
        "play": "Continuar rotação",
        "explore": "Referência da API",
        "examples": "Exemplos",
        "mui_intro": "Crie telas, vincule dados e trate eventos em arquivos .mui.",
        "style_intro": "Defina layouts, tipografia e tamanhos adaptáveis.",
        "visual_intro": "Explore Liquid Glass, reflexos e animações.",
        "api_intro": "Consulte funções e tipos em C de {n} módulos.",
        "nav_home": "Início",
        "nav_guide": "Guia",
        "nav_style": "Estilo",
        "nav_visual": "Efeitos",
        "nav_api": "API",
        "nav_mui": "MUI",
        "guides": "Guias",
        "api": "API",
        "overview": "Visão geral",
        "footer": "Mocida · docs gerados de headers + guias",
        "hero_eyebrow": "UI toolkit · C · MUI",
        "hero_title": "Documentação",
        "hero_lead": "UIKit nativo com Stack, Grid, blur gaussiano, sticky e o dialeto MUI — gerado direto dos headers e dos guias do repositório.",
        "hero_start": "Começar",
        "hero_api": "Explorar API · {n} símbolos",
        "map_eyebrow": "mapa",
        "map_title": "Explore a documentação",
        "card_style_p": "Propriedades MUI, unidades (% / vw / vh / rem), animações e srcset.",
        "card_visual_p": "Blur, glass, reflection, fade, sheen — o motor visual por baixo.",
        "card_api_p": "{n} módulos UIKit indexados a partir de `src/headers/uikit`.",
        "chip_guide": "guia",
        "chip_ref": "referência",
        "api_title": "API UIKit",
        "api_lead": "Índice gerado a partir de `src/headers/uikit/*.h`. Comentários `/** … */` viram documentação; protótipos `UI*` sem doc ainda entram no índice.",
        "module": "módulo",
        "symbols": "símbolos",
        "filter": "Filtrar símbolos…",
        "params": "Parâmetros",
        "returns": "Retorno",
        "notes": "Notas",
        "members": "Membros",
        "col_name": "Nome",
        "col_type": "Tipo / assinatura",
        "col_desc": "Descrição",
        "tech_en_note": "Guia técnico mantido em inglês; a interface segue o seu idioma.",
        "docs_title": "Docs",
        "guide_fallback": """# Começar com Mocida

Mocida é o toolkit de UI nativo (C) usado pelo host **Astra** / **MocidaUI**.

## Incluir

```c
#include <mocida/uikit/uikit.h>
```

## Fluxo típico

1. Criar a janela / app
2. Montar a árvore de widgets (`Stack`, `Grid`, `Text`, `Button`, …)
3. Aplicar fill, blur, sticky, etc.
4. Rodar o loop

## MUI

Arquivos `.mui` / `.mika` com `view` são documentos de UI. No toolchain Mikasa:

```bash
mikasa run app.mui
```

## Próximos passos

- [STYLE](style.html) — propriedades e unidades
- [VISUAL](visual.html) — efeitos visuais
- [API](api.html) — referência C
""",
    },
    "ja": {
        "mikasa_title": "MocidaUI と Mikasa",
        "mikasa_body": "MocidaUI の .mui ビューでは Mikasa の式が使えます。+1 を押すと count シグナルが変化し、表示が更新されます。",
        "mikasa_build": "ソースからビルドする場合は mocida と同じ親ディレクトリに mikasa をクローンしてください。Rust ランタイムはその mui-syntax と mikasa-syntax を使います。ウェブ版ではパーサーは WebAssembly に含まれます。",
        "counter": "サンプルを開く",
        "copy": "コピー",
        "copied": "コピー済み",
        "short_docs": "ドキュメント",
        "hero_copy": "MocidaUI でネイティブとウェブの UI を開発。.mui で画面を作り、Liquid Glass と 3D シーンを組み合わせましょう。",
        "search": "ドキュメントを検索",
        "nothing": "結果なし",
        "pause": "回転を停止",
        "play": "回転を再開",
        "explore": "API リファレンス",
        "examples": "サンプル",
        "mui_intro": ".mui ファイルで画面、データ連携、イベントを定義します。",
        "style_intro": "レイアウト、文字組み、サイズ調整の仕組み。",
        "visual_intro": "Liquid Glass、反射、アニメーションの活用方法。",
        "api_intro": "{n} モジュールの C 関数と型を調べます。",
        "nav_home": "ホーム",
        "nav_guide": "ガイド",
        "nav_style": "Style",
        "nav_visual": "Visual",
        "nav_api": "API",
        "nav_mui": "MUI",
        "guides": "ガイド",
        "api": "API",
        "overview": "概要",
        "footer": "Mocida · ヘッダとガイドから生成したドキュメント",
        "hero_eyebrow": "UI toolkit · C · MUI",
        "hero_title": "ドキュメント",
        "hero_lead": "Stack、Grid、ガウシアンブラー、sticky、そして MUI 方言を備えたネイティブ UIKit。ヘッダとリポジトリのガイドから直接生成。",
        "hero_start": "はじめる",
        "hero_api": "API を見る · {n} シンボル",
        "map_eyebrow": "マップ",
        "map_title": "ここにあるもの",
        "card_style_p": "MUI プロパティ、単位（% / vw / vh / rem）、アニメーション、srcset。",
        "card_visual_p": "Blur、glass、reflection、fade、sheen — 下層のビジュアルエンジン。",
        "card_api_p": "`src/headers/uikit` から索引付けされた {n} 個の UIKit モジュール。",
        "chip_guide": "ガイド",
        "chip_ref": "リファレンス",
        "api_title": "UIKit API",
        "api_lead": "`src/headers/uikit/*.h` から自動生成。`/** … */` がドキュメントになり、ドキュメントのない `UI*` プロトタイプも一覧に入ります。",
        "module": "モジュール",
        "symbols": "シンボル",
        "filter": "シンボルを絞り込み…",
        "params": "パラメータ",
        "returns": "戻り値",
        "notes": "メモ",
        "members": "メンバ",
        "col_name": "名前",
        "col_type": "型 / 署名",
        "col_desc": "説明",
        "tech_en_note": "技術ガイド本文は英語のままです。UI はブラウザ言語に合わせています。",
        "docs_title": "Docs",
        "guide_fallback": """# Mocida をはじめる

Mocida は **Astra** / **MocidaUI** ホストで使うネイティブ C UI ツールキットです。

## インクルード

```c
#include <mocida/uikit/uikit.h>
```

## 典型的な流れ

1. ウィンドウ / アプリを作る
2. ウィジェット木を組む（`Stack`, `Grid`, `Text`, `Button`, …）
3. fill、blur、sticky などを適用
4. ループを回す

## MUI

`view` のある `.mui` / `.mika` は UI ドキュメントです。Mikasa ツールチェーンでは:

```bash
mikasa run app.mui
```

## 次のステップ

- [STYLE](style.html) — プロパティと単位
- [VISUAL](visual.html) — ビジュアル効果
- [API](api.html) — C リファレンス
""",
    },
}
