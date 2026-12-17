/** Values in a MUI document, not JavaScript callbacks or engine handles. */
const token = Symbol("trusted MUI syntax");
const idPattern = /^[A-Za-z_][A-Za-z0-9_]*$/;
const reserved = new Set(["true", "false", "null", "if", "else", "for", "in", "let", "mut", "view", "import", "effect"]);

/** Property positions accept legal names such as Glass.effect even when they are keywords elsewhere. */
export function propertyName(value: string): string {
  if (typeof value !== "string" || !idPattern.test(value))
    throw new TypeError("Invalid MUI property name");
  return value;
}

export function identifier(value: string): string {
  if (typeof value !== "string" || !idPattern.test(value) || reserved.has(value))
    throw new TypeError(`Invalid MUI identifier: ${String(value)}`);
  return value;
}

/** An immutable, validated reference, color, template, call, or action. */
export class Expression<K extends string = string> {
  #source: string;
  constructor(key: typeof token, readonly kind: K, source: string) {
    if (key !== token) throw new TypeError("Use a typed MUI expression factory");
    this.#source = source;
    Object.freeze(this);
  }
  toMUI(): string { return this.#source; }
}

export type Reference = Expression<"ref">;
export type Action = Expression<"action">;
export type Label = string | Expression<"template">;
export type Value = string | number | boolean | Expression | readonly Value[];
export type Props = Readonly<Record<string, Value | undefined>>;
export type Dimension = number | Reference;

export function ref(name: string): Reference {
  if (typeof name !== "string") throw new TypeError("MUI references must be strings");
  return new Expression(token, "ref", name.split(".").map(identifier).join("."));
}

export function keyword(name: string): Expression<"keyword"> {
  return new Expression(token, "keyword", identifier(name));
}

function escapeText(text: string): string {
  if (typeof text !== "string" || text.includes("\0")) throw new TypeError("MUI text must be a string without NUL");
  return text
    .replace(/[\\"$\x00-\x1f\x7f\u2028\u2029]/g, (character) => {
      if (character === "\n") return "\\n";
      if (character === "\r") return "\\r";
      if (character === "\t") return "\\t";
      // Mikasa only collapses \$ inside an actual interpolation. \x24
      // round-trips a literal dollar in both plain strings and templates.
      if (character === "$") return "\\x24";
      if (character === "\\" || character === '"') return "\\" + character;
      return `\\u{${character.charCodeAt(0).toString(16)}}`;
    });
}

export function template(parts: TemplateStringsArray, ...names: Reference[]): Expression<"template"> {
  let source = '"';
  for (let i = 0; i < parts.length; i++) {
    source += escapeText(parts[i]!);
    if (i < names.length) {
      const name = names[i]!;
      if (!(name instanceof Expression) || name.kind !== "ref") throw new TypeError("Interpolate a MUI ref()");
      source += "${" + name.toMUI() + "}";
    }
  }
  return new Expression(token, "template", source + '"');
}

export function decimal(value: number): string {
  if (!Number.isFinite(value) || Math.abs(value) > Number.MAX_SAFE_INTEGER)
    throw new RangeError("MUI numbers must be finite and within the exact integer range");
  const source = String(value);
  if (!source.includes("e")) return source;
  const [mantissa, exponent] = source.replace(/^-/, "").split("e");
  const digits = mantissa!.replace(".", "");
  const offset = (mantissa!.indexOf(".") === -1 ? mantissa!.length : mantissa!.indexOf(".")) + Number(exponent);
  const full = offset <= 0 ? "0." + "0".repeat(-offset) + digits
    : offset >= digits.length ? digits + "0".repeat(offset - digits.length)
    : digits.slice(0, offset) + "." + digits.slice(offset);
  return value < 0 ? "-" + full : full;
}

export function valueToMUI(value: Value): string {
  if (typeof value === "string") return '"' + escapeText(value) + '"';
  if (typeof value === "number") return decimal(value);
  if (typeof value === "boolean") return String(value);
  if (value instanceof Expression) return value.toMUI();
  if (Array.isArray(value)) return "[" + value.map(valueToMUI).join(", ") + "]";
  throw new TypeError("Unsupported MUI value");
}

export function call(name: string, ...args: Value[]): Expression<"call"> {
  return new Expression(token, "call", identifier(name) + "(" + args.map(valueToMUI).join(", ") + ")");
}

export function rgb(red: number, green: number, blue: number): Expression<"color"> {
  const rgba = [red, green, blue].map((component) => {
    if (!Number.isInteger(component) || component < 0 || component > 255)
      throw new RangeError("RGB channels must be integers in [0, 255]");
    return component.toString(16).padStart(2, "0");
  });
  return new Expression(token, "color", "#" + rgba.join(""));
}

export function set(name: string, next: number | string | boolean | Reference): Action {
  if (typeof next === "number" && (!Number.isInteger(next) || next < -2147483648 || next > 2147483647))
    throw new RangeError("Numeric signal assignments require a signed 32-bit integer");
  if (typeof next !== "string" && typeof next !== "boolean" && typeof next !== "number" &&
    (!(next instanceof Expression) || next.kind !== "ref"))
    throw new TypeError("Signal assignment requires a primitive or reference");
  return new Expression(token, "action", `{ ${identifier(name)} = ${valueToMUI(next)} }`);
}

export function add(name: string, change: number): Action {
  if (!Number.isInteger(change) || change < -2147483647 || change > 2147483647)
    throw new RangeError("Signal delta must fit a signed integer");
  return new Expression(token, "action", `{ ${identifier(name)} ${change < 0 ? "-=" : "+="} ${Math.abs(change)} }`);
}

/** Two-way TextField, TabBar and SegmentedControl assignment. */
export function fromEvent(name: string): Action {
  const target = identifier(name);
  const parameter = target === "v" ? "eventValue" : "v";
  return new Expression(token, "action", `{ |${parameter}| ${target} = ${parameter} }`);
}
