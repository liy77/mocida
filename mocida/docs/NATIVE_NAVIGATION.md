# Native radio groups and navigation bars (experimental)

The standalone desktop host handles three separate patterns.

- [Link / A / Hyperlink](../../mui/examples/native_links.mui) takes a literal label and one literal `to`, `href` or `url` (defaulting to the label). Web targets open through the system browser on activation only, with external launches suppressed for hidden windows and probes. Only HTTP(S) URLs without credentials are supported. Internal topics such as `docs:install` and `mocidad://api/blocks` update existing `docs_topic`, `page` and `docs_nav` signals without passing a custom scheme to the OS. Optional `onClick` supports an integer assignment or increment. Labels and targets are limited to 256 UTF-8 bytes. GTK uses GtkLinkButton, AppKit a borderless NSButton with the link accessibility role and Windows an underlined owner-drawn native button with Enter and Space activation.

- [RadioButton / Radio](../../mui/examples/native_radio_choices.mui) mounts actual grouped platform radio buttons. An explicitly named group uses one integer or string signal. Write a matching equality and assignment, for example `selected: scope == "remote", onClick: { scope = "remote" }`. The group has one initial selection and unique values; optional literal `enabled: false` disables an option. The OS owns the radio role and label. Arrow keys select within the group, not across groups.
- [NavBar / NavigationBar](../../mui/examples/native_navigation_actions.mui) composes an in-content brand label or brand button, radio-like native navigation links and an optional independent Menu button. Give it `selected:` with an integer signal and 2–8 literal `NavItem` / `Item` / `Link` labels. Link `value:` can update an existing string signal named by `page:`; the compatible two-way `onChange` is optional. Brand and Menu callbacks can independently mutate integer signals. Menu stays pinned to the trailing edge on resize. No window chrome, fake title strip or TabBar is used.

The native route doesn't synthesize navigation pages or popups. Render content/mount a menu separately when needed. Logos, custom radio/nav styling and animations, reactive menu visibility, NavBar logo/menu-open effects, and nested or overflowing navigation layouts still need the SDL implementation. The strict preflight doesn't silently drop these options.

```powershell
py -3 mocida/tools/verify-native-navigation.py path/to/mui-native.exe
```

The Windows harness launches hidden standalone frontend fixtures and sends events only to their process-owned HWNDs. It checks both model types, keyboard wrap, route and selected index, independent brand/menu actions, and the menu's trailing anchor. The CTests additionally verify stock accessibility roles, valid group updates, and reversal when a Windows callback vetoes a change. GTK uses GTK radio groups and link styling, rather than simulating selection with unrelated push buttons.
