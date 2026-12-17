import { decimal } from "./syntax.js";

export type SelectorField = "text" | "id" | "type" | "tip" | "img";
export interface Selector {
  readonly value: string;
  readonly field?: SelectorField;
  readonly contains?: boolean;
  readonly index?: number;
}
export interface Point { readonly x: number; readonly y: number }
export type Target = string | Selector | Point;

export type ScriptStep =
  | { readonly kind: "click" | "hover"; readonly target: Target }
  | { readonly kind: "expect" | "expect-not" | "find"; readonly selector: string | Selector }
  | { readonly kind: "scroll"; readonly target: Target; readonly delta: number }
  | { readonly kind: "drag"; readonly from: Point; readonly to: Point }
  | { readonly kind: "wait"; readonly ms: number }
  | { readonly kind: "resize"; readonly width: number; readonly height: number }
  | { readonly kind: "text" | "key"; readonly value: string };

const fields = new Set(["text", "id", "type", "tip", "img"]);
const unicodeLine = /[\x00-\x1f\x7f\u2028\u2029]/;

function int(value: number, low: number, high: number, name: string): number {
  if (!Number.isInteger(value) || value < low || value > high) throw new RangeError(`Invalid automation ${name}`);
  return value;
}

function literal(value: string, maxBytes: number, name: string): string {
  if (typeof value !== "string" || !value.trim() || unicodeLine.test(value) || Buffer.byteLength(value) > maxBytes)
    throw new TypeError(`Invalid automation ${name}`);
  return value;
}

function selector(input: string | Selector): string {
  const value = typeof input === "string" ? { value: input } : input;
  if (!value || typeof value !== "object") throw new TypeError("Invalid automation selector");
  const { field, contains, index } = value;
  const text = literal(value.value, 240, "selector");
  if (text.includes('"') || text === "*" ||
    (field !== undefined && !fields.has(field)) || (contains !== undefined && typeof contains !== "boolean"))
    throw new TypeError("Invalid automation selector");
  return (field === undefined ? "" : field + ":") + (contains ? "~" : "")
    + '"' + text + '"' + (index === undefined ? "" : ` #${int(index, 1, 1024, "match index")}`);
}

function point(value: Point): string {
  return int(value.x, 0, 32767, "x") + " " + int(value.y, 0, 32767, "y");
}

function target(value: Target): string {
  return typeof value === "object" && value !== null && "x" in value ? point(value) : selector(value);
}

function line(step: ScriptStep): string {
  if (!step || typeof step !== "object") throw new TypeError("Invalid automation step");
  switch (step.kind) {
    case "click":
    case "hover": return step.kind + " " + target(step.target);
    case "expect":
    case "expect-not":
    case "find": return step.kind + " " + selector(step.selector);
    case "scroll": {
      const delta = step.delta;
      if (!Number.isFinite(delta) || Math.abs(delta) > 1000 || delta === 0)
        throw new RangeError("Invalid automation scroll delta");
      return "scroll " + target(step.target) + " " + decimal(delta);
    }
    case "drag": return "drag " + point(step.from) + " " + point(step.to);
    case "wait": return "wait " + int(step.ms, 0, 10000, "wait time");
    case "resize": return "resize " + int(step.width, 1, 8192, "width") + " " + int(step.height, 1, 8192, "height");
    case "text": return "text " + literal(step.value, 1024, "text");
    case "key": {
      const key = literal(step.value, 64, "key");
      if (!/^(?:(?:ctrl|shift|alt|cmd)\+){0,4}[A-Za-z0-9_ -]+$/.test(key))
        throw new TypeError("Unsupported automation key form");
      return "key " + key;
    }
    default: throw new TypeError("Unsupported automation step");
  }
}

export function encodeScript(steps: readonly ScriptStep[]): string {
  if (!Array.isArray(steps) || steps.length < 1 || steps.length > 256)
    throw new RangeError("Supply 1 to 256 automation steps");
  return [...steps.map(line), "quit", ""].join("\n");
}
