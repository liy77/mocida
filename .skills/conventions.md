# Conventions

## Security / privacy (this repo is public)

- **Never commit secrets**: tokens, API keys, credentials, `.env` files,
  signing keys, or personal data (emails, real names tied to private info,
  home directory paths). Keep everything in `.skills/` public-safe.
- Use **repo-relative paths** in docs and scripts, not machine-specific
  absolute paths.

## UI rule: no decorative top bars

Start a window, panel or HUD with the actual content or controls. Do not add
a second title strip, a glossy rectangle across the top edge, or an empty
ribbon above a heading. Light must follow the silhouette and stay inside
rounded corners. This does **not** mean hiding native caption buttons,
system menus, drag regions, keyboard focus or a toolbar with real actions.

Share semantic focus, ink, paper, control radius and accent tokens across
SDL and the native hosts. Do not add backend-specific decorative chrome to
hide a layout mismatch. Retain host keyboard, caption and accessibility
behavior.

Before shipping a surface, check a screenshot at minimum and normal size
and run again with `MOCIDA_REDUCE_TRANSPARENCY=1`. Labels, focus indicators
and control state must remain legible without reflections or blur.

## Commits

- **Do not attribute AI tools as co-authors.** No `Co-Authored-By:` trailers
  for assistants, no AI "Generated with" footers in commit messages or PRs.
  Authorship stays human.
- Keep commits focused; update docs in the same commit as the behavior change
  (see `code-doc-parity.md`).

## Formatting (pre-commit)

- **C** — `clang-format` (`.clang-format`), scoped to `mocida/src` only; the
  vendored SDL trees are excluded.
- **Rust** — `cargo fmt` (`rustfmt.toml`) over the `mocida-rs/` workspace.
- The hooks only touch staged files — never mass-reformat the tree.

## Cross-platform

- Build/release scripts are **pure stdlib Python 3** and must run on Windows,
  Linux and macOS. Don't hardcode `cmd`/`bash`-only behavior; branch on the
  platform when needed.

## C logging format (for parity in docs/illustrations)

Terminal output is:

```
HH:MM:SS.mmm LEVEL [category] (file:line func) message
```

- Level is one of `TRACE DEBUG INFO WARN ERROR FATAL`, color-coded on a TTY
  (INFO green, WARN yellow, ERROR red).
- Categories are dotted, e.g. `mocida.core`, `mocida.render`, `mocida.layout`,
  `mocida.memory`. Any logger example in docs/SVGs must use this real format.
