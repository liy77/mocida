import {
  getAppearancePalette,
  renderBackdrop,
  sampleBackdrop,
  type AppearancePalette,
  type BackdropOptions,
} from "mocida.js";

const palette: AppearancePalette = getAppearancePalette("dark");
const options: BackdropOptions = { material: "liquid-metal", paper: palette.paper };
const color: number = sampleBackdrop(0.5, 0.5, options);
const pixels: Uint8Array = renderBackdrop(1, 1, { ...options, material: "vibrancy" });
void [color, pixels];

// @ts-expect-error Material names are a closed union.
sampleBackdrop(0, 0, { material: "blur" });
// @ts-expect-error RGB is a number, not a CSS color string.
renderBackdrop(16, 16, { ...options, paper: "#feffed" });
// @ts-expect-error Theme names are not arbitrary strings.
getAppearancePalette("neon");
