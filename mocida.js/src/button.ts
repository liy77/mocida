import { node, type BoxProps } from "./widget.js";
import { keyword, type Action, type Label, type Expression } from "./syntax.js";

export interface ButtonProps extends BoxProps {
  readonly onClick?: Action;
  readonly font?: string;
  readonly fontSize?: number;
  readonly weight?: "regular" | "bold";
  readonly color?: Expression<"color">;
}

export function Button(label: Label, { weight, ...props }: ButtonProps = {}) {
  return node("Button", { ...props, weight: weight === undefined ? undefined : keyword(weight) }, [], [label]);
}
