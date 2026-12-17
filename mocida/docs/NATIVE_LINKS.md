# Native links

`Link`, `A`, and `Hyperlink` share the same native desktop route. Use a
plain text label and one literal `to`, `href`, or `url` property. Without
one, the label must be the URL. The OS paints a focusable link; its browser
opens only when you activate it. A native probe, mount, layout, or resize
never opens the destination.

```mui
Link("Release notes", to: "https://example.test/releases")
```

The strict native route is limited to trusted authors and bounded, absolute
ASCII HTTP(S) URLs with a host. It rejects credentials, whitespace, malformed
ports, other schemes, relative paths, and interpolated destinations. Encode
non-ASCII path characters and use the domain's ASCII form. Native labels
cannot contain angle brackets or line breaks. Custom text styling and internal
or deep-link URI schemes remain with the existing SDL route where supported;
this feature does not change the legacy SDL URL policy. Don't import
untrusted UI documents on the assumption that a link is harmless.

For callers of the raw ABI, `UI_NATIVE_LINK` takes its label in `text` and
immutable URL in `assetPath`. Its event carries the slot, `value = 1`, and
the URL. The toolkit itself does not open a browser for raw callers; use
`UINative_OpenLink` after an accepted event if that is what your application
should do. It applies the same policy again before requesting the OS handler.

The C regression for Windows checks the SysLink accessibility link role and
its Enter activation using only a mock event observer. GTK exercises the
same UTF-8/ASCII boundary; in the stock `GtkLinkButton`, the default opener
is suppressed so that only the application decides whether to act.
