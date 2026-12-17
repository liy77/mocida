import { ref } from "./syntax.js";

/** Live MUI layout coordinates resolved by the real host. */
export const Window = Object.freeze({ width: ref("Window.width"), height: ref("Window.height") });
