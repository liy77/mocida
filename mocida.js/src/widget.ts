import { identifier, propertyName, valueToMUI, type Props, type Value, type Dimension } from "./syntax.js";

export interface BoxProps {
  readonly id?: string;
  readonly width?: Dimension;
  readonly height?: Dimension;
  readonly x?: Dimension;
  readonly y?: Dimension;
}

interface Limits { count: number }
const MAX_DEPTH = 64;
const MAX_NODES = 10000;

/** A declarative MUI node. It has no native pointer and does not start a renderer. */
export class Widget<N extends string = string> {
  readonly name: N;
  #args: readonly string[];
  #children: readonly Widget[];

  constructor(name: N, properties: Props = {}, children: readonly Widget[] = [], positional: readonly Value[] = []) {
    identifier(name);
    this.name = name;
    if (!children.every((child) => child instanceof Widget)) throw new TypeError("Widget children must be MUI nodes");
    this.#children = [...children];
    this.#args = [
      ...positional.map(valueToMUI),
      ...Object.entries(properties)
        .filter((pair): pair is [string, Value] => pair[1] !== undefined)
        .map(([key, value]) => `${propertyName(key)}: ${valueToMUI(value)}`),
    ];
    Object.freeze(this);
  }

  #render(depth: number, limits: Limits): string {
    if (depth > MAX_DEPTH || ++limits.count > MAX_NODES) throw new RangeError("MUI tree is too large");
    const pad = "  ".repeat(depth);
    const head = `${pad}${this.name}(${this.#args.join(", ")})`;
    if (this.#children.length === 0) return head;
    return head + " {\n"
      + this.#children.map((child) => child.#render(depth + 1, limits)).join("\n")
      + "\n" + pad + "}";
  }

  toMUI(depth = 0): string {
    if (!Number.isInteger(depth) || depth < 0 || depth > MAX_DEPTH) throw new RangeError("Invalid MUI indentation");
    return this.#render(depth, { count: 0 });
  }
}

/** An explicitly named structural node (for example, a Scene3D child or a custom view). */
export function node<N extends string>(name: N, properties: Props = {}, children: readonly Widget[] = [],
  positional: readonly Value[] = []): Widget<N> {
  return new Widget(name, properties, children, positional);
}
