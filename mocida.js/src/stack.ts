import { node, type BoxProps, type Widget } from "./widget.js";
import { keyword } from "./syntax.js";

export type StackAlign = "start" | "center" | "end" | "stretch" | "top" | "bottom" | "leading" | "trailing";
export interface StackProps extends BoxProps {
  readonly padding?: number;
  readonly spacing?: number;
  readonly alignment?: StackAlign;
  readonly freeLayout?: boolean;
}
function stack<N extends "Stack" | "VStack" | "HStack" | "ZStack">(name: N,
  { alignment, ...props }: StackProps, children: readonly Widget[]): Widget<N> {
  return node(name, { ...props, alignment: alignment === undefined ? undefined : keyword(alignment) }, children);
}
export const Stack = (props: StackProps = {}, children: readonly Widget[] = []) => stack("Stack", props, children);
export const VStack = (props: StackProps = {}, children: readonly Widget[] = []) => stack("VStack", props, children);
export const HStack = (props: StackProps = {}, children: readonly Widget[] = []) => stack("HStack", props, children);
export const ZStack = (props: StackProps = {}, children: readonly Widget[] = []) => stack("ZStack", props, children);
