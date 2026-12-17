import { node, type BoxProps } from "./widget.js";
import type { Action, Label, Reference } from "./syntax.js";

export interface ProgressBarProps extends BoxProps {
  readonly value?: number | Reference;
  readonly max?: number;
  readonly indeterminate?: boolean;
}
export interface SliderProps extends BoxProps {
  readonly bind?: Reference;
  readonly min?: number;
  readonly max?: number;
  readonly value?: number | Reference;
  readonly onChange?: Action;
}
export interface ToggleProps extends BoxProps {
  readonly isOn?: boolean | Reference;
  readonly onChange?: Action;
}
export interface CheckboxProps extends BoxProps {
  readonly value?: boolean | Reference;
  readonly checked?: boolean;
  readonly onChange?: Action;
  readonly onClick?: Action;
}

export const ProgressBar = (props: ProgressBarProps = {}) => node("ProgressBar", { ...props });
export const Slider = (props: SliderProps = {}) => node("Slider", { ...props });
export const Toggle = (props: ToggleProps = {}, label?: Label) =>
  node("Toggle", { ...props }, [], label === undefined ? [] : [label]);
export const Checkbox = (label: Label, props: CheckboxProps = {}) => node("Checkbox", { ...props }, [], [label]);
export { Switch, Spinner, RadioButton } from "./catalog.generated.js";
