import { createRequire } from "node:module";
import { isMainThread } from "node:worker_threads";

export type NativeSceneBackend = "d3d12" | "vulkan" | "metal";
export type SceneSampleCount = 1 | 2 | 4;
export interface NativeSceneCamera {
  readonly x: number;
  readonly y: number;
  readonly z: number;
  readonly yaw: number;
  readonly pitch: number;
  readonly verticalFov: number;
  readonly nearZ: number;
  readonly farZ: number;
}
export interface NativeMesh {
  /** Interleaved x, y, z, prelit linear r, g, b, u, v. World space, +Y down. */
  readonly vertices: Float32Array<ArrayBuffer>;
  readonly indices: Uint32Array<ArrayBuffer>;
  readonly texture?: {
    readonly width: number;
    readonly height: number;
    readonly rgba: Uint8Array<ArrayBuffer>;
  };
}
export interface NativeSceneFrame {
  readonly width: number;
  readonly height: number;
  readonly camera: NativeSceneCamera;
  readonly clear?: readonly [r: number, g: number, b: number, a: number];
}
const require = createRequire(import.meta.url);
interface GpuBinding {
  readonly sceneBackend?: () => NativeSceneBackend;
  readonly createScene?: () => unknown;
  readonly sceneCall?: (handle: unknown, op: number, ...args: unknown[]) => unknown;
}
let binding: GpuBinding | undefined;
function addon(): GpuBinding {
  try { return binding ??= require("../build/native/mocida_napi.node") as GpuBinding; }
  catch (cause) { throw new Error("Cannot load Mocida's native addon; build it for this Node platform.", { cause }); }
}
export function nativeScene3DBackend(): NativeSceneBackend | "none" {
  return addon().sceneBackend?.() ?? "none";
}

/** Experimental SDL-free indexed GPU mesh with synchronous offscreen RGBA8 readback. */
export class NativeScene3D {
  #handle: unknown;
  #call: NonNullable<GpuBinding["sceneCall"]>;

  constructor() {
    const { sceneBackend, createScene, sceneCall } = addon();
    if (!sceneBackend || !createScene || !sceneCall)
      throw new Error("NativeScene3D was not built; configure MOCIDA_NODE_SCENE");
    if (sceneBackend() === "metal" && !isMainThread)
      throw new Error("Metal must run on the Node main thread");
    this.#handle = createScene();
    this.#call = sceneCall;
  }

  #invoke(op: number, ...args: unknown[]): unknown {
    if (!this.#handle) throw new Error("NativeScene3D is closed");
    return this.#call(this.#handle, op, ...args);
  }

  get adapter(): string { return this.#invoke(1) as string; }

  close(): void {
    if (!this.#handle) return;
    this.#invoke(0);
    this.#handle = undefined;
  }

  [Symbol.dispose](): void { this.close(); }

  supportsSamples(samples: SceneSampleCount): boolean { return this.#invoke(2, samples) as boolean; }
  setSamples(samples: SceneSampleCount): void { this.#invoke(3, samples); }

  upload({ vertices, indices, texture }: NativeMesh): void {
    this.#invoke(4, vertices, indices, texture?.width ?? 0, texture?.height ?? 0, texture?.rgba ?? null);
  }

  render({ width, height, camera, clear = [0, 0, 0, 255] }: NativeSceneFrame): Uint8Array {
    const { x, y, z, yaw, pitch, verticalFov, nearZ, farZ } = camera;
    // Explicit fields prevent implicit string conversions or getter re-entry at the C boundary.
    return this.#invoke(5, width, height, x, y, z, yaw, pitch, verticalFov, nearZ, farZ,
      clear[0], clear[1], clear[2], clear[3]) as Uint8Array;
  }
}
