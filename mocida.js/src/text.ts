import { node, type BoxProps } from "./widget.js";
import { keyword, type Label, type Expression } from "./syntax.js";

export interface TextProps extends BoxProps {
  readonly size?: number;
  readonly fontSize?: number;
  readonly font?: string;
  readonly weight?: "regular" | "bold";
  readonly italic?: boolean;
  readonly color?: Expression<"color">;
}

export function Text(label: Label, { weight, ...props }: TextProps = {}) {
  return node("Text", { ...props, weight: weight === undefined ? undefined : keyword(weight) }, [], [label]);
}
