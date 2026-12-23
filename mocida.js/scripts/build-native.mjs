import { execFileSync } from "node:child_process";
import { copyFileSync, existsSync } from "node:fs";
import { homedir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const source = fileURLToPath(new URL("..", import.meta.url));
const version = process.versions.node;
const windows = process.platform === "win32";
const cacheRoots = [
  process.env.LOCALAPPDATA && join(process.env.LOCALAPPDATA, "node-gyp", "Cache"),
  join(process.env.XDG_CACHE_HOME || join(homedir(), ".cache"), "node-gyp"),
  join(homedir(), ".node-gyp"),
].filter(Boolean);
const headers = process.env.MOCIDA_NODE_INCLUDE_DIR
  || [resolve(dirname(process.execPath), "../include/node"),
      ...cacheRoots.map((p) => join(p, version, "include", "node"))]
    .find((p) => existsSync(join(p, "node_api.h")));
if (!headers || !existsSync(join(headers, "node_api.h"))) {
  throw new Error("Node SDK headers not found. Set MOCIDA_NODE_INCLUDE_DIR to include/node.");
}
const build = join(source, "build");
const args = ["-S", source, "-B", build,
  `-DNODE_INCLUDE_DIR=${resolve(headers)}`, `-DMOCIDA_NODE_SCENE=${process.env.MOCIDA_NODE_SCENE ?? "off"}`,
  `-DMOCIDA_NODE_TEST_HELPERS=${process.env.MOCIDA_NODE_TEST_HELPERS === "1" ? "ON" : "OFF"}`];

if (windows) {
  const architecture = process.arch === "ia32" ? "x86" : process.arch;
  const lib = process.env.MOCIDA_NODE_IMPORT_LIBRARY
    || join(headers, "..", "..", architecture, "node.lib");
  if (!existsSync(lib)) {
    throw new Error("Matching node.lib not found. Set MOCIDA_NODE_IMPORT_LIBRARY to its path.");
  }
  args.push(`-DNODE_IMPORT_LIBRARY=${resolve(lib)}`);
}
execFileSync("cmake", args, { stdio: "inherit" });
execFileSync("cmake", ["--build", build, "--config", "Release", "--parallel", "2"], { stdio: "inherit" });
copyFileSync(join(source, "..", "LICENSE.md"), join(build, "native", "LICENSE.md"));
copyFileSync(join(source, "..", "mocida", "licenses", "Rune-MIT.txt"), join(build, "native", "Rune-MIT.txt"));
