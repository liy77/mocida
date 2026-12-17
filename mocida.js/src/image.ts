import { node, type BoxProps } from "./widget.js";
import { keyword } from "./syntax.js";

export interface ImageProps extends BoxProps {
  readonly src: string;
  readonly fillMode?: "fit" | "cover" | "stretch" | "none" | "center";
}

export function Image({ fillMode, ...props }: ImageProps) {
  return node("Image", { ...props, fillMode: fillMode === undefined ? undefined : keyword(fillMode) });
}
