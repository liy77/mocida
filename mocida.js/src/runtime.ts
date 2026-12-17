import { spawn } from "node:child_process";
import { lstat, mkdtemp, realpath, rm, stat, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, dirname, isAbsolute, join, resolve } from "node:path";
import { App } from "./app.js";
import { encodeScript, type ScriptStep } from "./automation.js";

export type UiBackend = "auto" | "native" | "sdl";
export type ActualBackend = "win32" | "appkit" | "gtk3" | "sdl";
export type DocumentInput = App | string; // A string is an existing .mui path, not inline source.
type HostKind = "mui-native" | "mui-dev";
type Mode = "run" | "probe" | "automation";

export interface RuntimeOptions {
  readonly executable: string;
  readonly host: HostKind;
  readonly backend?: UiBackend;
}
export interface RunOptions {
  readonly hidden?: boolean;
  readonly timeoutMs?: number;
  readonly signal?: AbortSignal;
  /** SDL Scene3D hardware MSAA request; the driver may select a lower count. */
  readonly sceneMSAA?: 1 | 2 | 4;
}
export interface RunResult {
  readonly backend: ActualBackend;
  readonly stdout: string;
  readonly stderr: string;
  readonly nativeEvents?: number;
}
export interface Session {
  readonly done: Promise<RunResult>;
  /** Terminates only the process spawned for this session. */
  close(): Promise<void>;
}

export class RuntimeError extends Error {
  constructor(message: string, readonly stdout = "", readonly stderr = "", readonly status?: number | null) {
    super(message);
    this.name = "RuntimeError";
  }
}

const SOURCE_LIMIT = 1024 * 1024;
const OUTPUT_LIMIT = 512 * 1024;
const allowedHostEnvironment = new Set([
  "PATH", "PATHEXT", "SYSTEMROOT", "WINDIR", "TEMP", "TMP", "TMPDIR", "USERPROFILE",
  "HOME", "APPDATA", "LOCALAPPDATA", "DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "XAUTHORITY",
  "LANG", "LC_ALL", "LC_CTYPE", "XDG_DATA_DIRS", "XDG_CONFIG_HOME",
]);

function environment(mode: Mode, options: RunOptions): NodeJS.ProcessEnv {
  // Do not inherit arbitrary env, MOCIDA_SCRIPT/CONTROL, loaders, OAuth or API credentials.
  const env: NodeJS.ProcessEnv = {};
  for (const [key, value] of Object.entries(process.env)) {
    if (value !== undefined && allowedHostEnvironment.has(key.toUpperCase())) env[key] = value;
  }
  if (options.hidden ?? mode !== "run") env.MOCIDA_WINDOW_HIDDEN = "1";
  if (options.sceneMSAA !== undefined) {
    if (![1, 2, 4].includes(options.sceneMSAA)) throw new RangeError("Scene MSAA must be 1, 2 or 4");
    env.MOCIDA_MSAA = options.sceneMSAA === 1 ? "0" : String(options.sceneMSAA);
  }
  return env;
}

async function removeScratch(directory: string, parent: string): Promise<void> {
  // Purge only the verified private temp directory we created. Render drivers
  // can write incidental cache files in their process working directory.
  if (dirname(directory) !== parent || !basename(directory).startsWith("mocida-js-") ||
    (await realpath(directory)) !== directory || !(await lstat(directory)).isDirectory())
    throw new Error("Refusing to remove an unexpected MUI temp directory");
  await rm(directory, { recursive: true, force: true, maxRetries: 2 });
}

function analyze(stdout: string, stderr: string, mode: Mode, requested: UiBackend, code: number | null): RunResult {
  const lines = (stderr + "\n" + stdout).split(/\r?\n/);
  const match = lines.map((line) => /^(?:mui-dev|mui-native): ui-backend=(win32|appkit|gtk3|sdl)$/.exec(line))
    .find((entry) => entry !== null);
  const backend = match?.[1] as ActualBackend | undefined;
  if (code !== 0) {
    const detail = lines.find((line) => /native UI unavailable:/.test(line));
    throw new RuntimeError(detail ?? `MUI host exited with status ${code ?? "signal"}`, stdout, stderr, code);
  }
  if (!backend || (requested === "native" && backend === "sdl") || (requested === "sdl" && backend !== "sdl"))
    throw new RuntimeError("The MUI host did not report the requested UI backend", stdout, stderr, code);
  if (mode === "automation") {
    const script = lines.filter((line) => line.startsWith("[mocida.script] "));
    const failed = script.find((line) => /^\[mocida\.script\] (?:FAIL\b|error:|cannot read|\d+ failure\(s\))/.test(line));
    if (failed || !script.includes("[mocida.script] bye"))
      throw new RuntimeError(failed ?? "SDL automation did not reach quit", stdout, stderr, code);
  }
  if (mode === "probe") {
    const eventCount = lines.map((line) =>
      /^(?:mui-dev|mui-native): native-probe ok events=(\d+)$/.exec(line)).find((entry) => entry !== null);
    if (!eventCount) throw new RuntimeError("Native probe did not finish", stdout, stderr, code);
    return { backend, stdout, stderr, nativeEvents: Number(eventCount[1]) };
  }
  return { backend, stdout, stderr };
}

/**
 * Launch an explicitly supplied Mocida executable. OS input stays on that
 * executable's own UI thread. A document cannot opt itself into a fallback.
 */
export class MuiRuntime {
  #executable: string;
  #host: HostKind;
  #backend: UiBackend;

  constructor({ executable, host, backend = host === "mui-native" ? "native" : "auto" }: RuntimeOptions) {
    if (typeof executable !== "string" || !isAbsolute(executable) || executable.includes("\0"))
      throw new TypeError("Pass an absolute path to the trusted MUI executable");
    if (host !== "mui-native" && host !== "mui-dev") throw new TypeError("Unknown MUI host kind");
    if (!["native", "sdl", "auto"].includes(backend) || (host === "mui-native" && backend !== "native"))
      throw new TypeError("mui-native only supports strict native UI");
    this.#executable = executable;
    this.#host = host;
    this.#backend = backend;
  }

  open(document: DocumentInput, options: RunOptions = {}): Promise<Session> {
    return this.#start(document, "run", options);
  }

  async run(document: DocumentInput, options: RunOptions = {}): Promise<RunResult> {
    return (await this.open(document, options)).done;
  }

  async probeNative(document: DocumentInput, options: Omit<RunOptions, "sceneMSAA"> = {}): Promise<RunResult> {
    if (this.#backend === "sdl") throw new TypeError("Native probing cannot use an SDL runtime");
    return (await this.#start(document, "probe", options)).done;
  }

  async script(document: DocumentInput, steps: readonly ScriptStep[], options: RunOptions = {}): Promise<RunResult> {
    if (this.#host !== "mui-dev" || this.#backend !== "sdl")
      throw new TypeError("Automation requires an explicit mui-dev SDL runtime");
    return (await this.#start(document, "automation", options, encodeScript(steps))).done;
  }

  async #start(document: DocumentInput, mode: Mode, options: RunOptions, script?: string): Promise<Session> {
    const timeout = options.timeoutMs ?? (mode === "run" ? undefined : 30000);
    if (timeout !== undefined && (!Number.isInteger(timeout) || timeout < 1 || timeout > 3600000))
      throw new RangeError("Timeout must be an integer in [1, 3600000] ms");
    const abort = options.signal;
    abort?.throwIfAborted();
    const requested = mode === "probe" ? "native" : this.#backend;
    if (options.sceneMSAA !== undefined && requested !== "sdl") throw new TypeError("Scene MSAA is an SDL setting");
    const env = environment(mode, options);
    const executable = await realpath(this.#executable);
    const expected = this.#host + (process.platform === "win32" ? ".exe" : "");
    if (basename(executable).toLowerCase() !== expected || !(await stat(executable)).isFile())
      throw new TypeError(`Expected the ${expected} executable`);

    // The path passed to the host stays absolute, so its MUI asset base is
    // unchanged. The driver's cwd is always our temporary directory.
    const parent = await realpath(tmpdir());
    const scratch = await mkdtemp(join(parent, "mocida-js-"));
    async function temp(name: string, content: string): Promise<string> {
      const path = join(scratch, name);
      await writeFile(path, content, { encoding: "utf8", mode: 0o600, flag: "wx" });
      return path;
    }
    try {
      let file: string;
      if (document instanceof App) {
        const source = document.toMUI();
        if (Buffer.byteLength(source) > SOURCE_LIMIT) throw new RangeError("MUI document exceeds 1 MiB");
        file = await temp("scene.mui", source);
      } else {
        if (typeof document !== "string" || !document.toLowerCase().endsWith(".mui"))
          throw new TypeError("Pass an App or an existing .mui file path");
        // Keep the path's parent as the asset root, just as when invoking MUI directly.
        file = resolve(document);
        const size = await stat(file);
        if (!size.isFile() || size.size > SOURCE_LIMIT) throw new RangeError("Expected a .mui file no larger than 1 MiB");
      }
      if (script !== undefined) env.MOCIDA_SCRIPT = await temp("session.smoke", script);
      abort?.throwIfAborted();
      const args = this.#host === "mui-dev" ? ["--ui-backend", requested] : [];
      if (mode === "probe") args.push("--native-probe");
      args.push(file);
      const child = spawn(executable, args, {
        cwd: scratch, env, shell: false, windowsHide: true, stdio: ["ignore", "pipe", "pipe"],
      });
      let total = 0, stopped: string | undefined, hardStop: NodeJS.Timeout | undefined;
      const stdout: Buffer[] = [], stderr: Buffer[] = [];
      function stop(reason: string) {
        if (stopped || child.exitCode !== null || child.signalCode !== null) return;
        stopped = reason;
        child.kill();
        hardStop = setTimeout(() => { child.kill("SIGKILL"); }, 700);
        hardStop.unref();
      }
      const collect = (output: Buffer[]) => (data: Buffer) => {
        total += data.length;
        if (total > OUTPUT_LIMIT) stop("MUI host exceeded the output limit");
        else output.push(data);
      };
      child.stdout.on("data", collect(stdout));
      child.stderr.on("data", collect(stderr));
      const onAbort = () => stop("MUI session aborted");
      abort?.addEventListener("abort", onAbort, { once: true });
      if (abort?.aborted) onAbort();
      const timer = timeout === undefined ? undefined : setTimeout(() => stop("MUI session timed out"), timeout);
      timer?.unref();
      const done = new Promise<RunResult>((accept, reject) => {
        let spawnError: Error | undefined;
        child.once("error", (error) => { spawnError = error; });
        child.once("close", (code) => {
          clearTimeout(timer);
          clearTimeout(hardStop);
          abort?.removeEventListener("abort", onAbort);
          void removeScratch(scratch, parent).then(() => {
            const out = Buffer.concat(stdout).toString("utf8");
            const err = Buffer.concat(stderr).toString("utf8");
            if (spawnError) return reject(new RuntimeError(`MUI host failed to start: ${spawnError.message}`, out, err, code));
            if (stopped) return reject(new RuntimeError(stopped, out, err, code));
            try { accept(analyze(out, err, mode, requested, code)); }
            catch (error) { reject(error); }
          }, reject);
        });
      });
      // open() is an event-loop handle; a fast failing child need not cause
      // an unhandled rejection before the caller can await its done promise.
      void done.catch(() => {});
      return Object.freeze({
        done,
        async close() {
          stop("MUI session closed");
          try { await done; }
          catch (error) {
            if (error instanceof RuntimeError && error.message === "MUI session closed") return;
            throw error;
          }
        },
      });
    } catch (error) {
      await removeScratch(scratch, parent);
      throw error;
    }
  }
}
export type { ScriptStep, Selector, Point, Target } from "./automation.js";
