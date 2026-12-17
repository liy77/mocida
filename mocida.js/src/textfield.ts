import { node, type BoxProps } from "./widget.js";
import type { Action, Reference } from "./syntax.js";

export interface TextFieldProps extends BoxProps {
  readonly value?: string | Reference;
  readonly placeholder?: string;
  readonly font?: string;
  readonly fontSize?: number;
  readonly onChange?: Action;
}

export function TextField(props: TextFieldProps = {}) {
  return node("TextField", { ...props });
}
