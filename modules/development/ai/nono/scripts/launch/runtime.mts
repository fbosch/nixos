import { createHash } from "node:crypto";
import { lstatSync, mkdirSync, realpathSync } from "node:fs";
import { homedir, tmpdir } from "node:os";
import { join } from "node:path";
import { UnsafeFileError } from "../shared/errors.mts";
import type { Environment, ErrnoError } from "../shared/types.mts";

function sandboxRuntimeEnvironment(home: string): Environment {
  const cache = join(home, ".cache", "pi");
  return {
    PI_LOCKFILE_DIR: join(cache, "locks"),
    GH_CONFIG_DIR: join(cache, "gh"),
    npm_config_cache: join(cache, "npm"),
    UV_CACHE_DIR: join(cache, "uv"),
    UV_PYTHON_INSTALL_DIR: join(cache, "uv-python"),
    UV_TOOL_DIR: join(cache, "uv-tools"),
  };
}

export function prepareSandboxRuntime(home: string): void {
  // Landlock grants must resolve these paths before the sandbox starts.
  for (const path of Object.values(sandboxRuntimeEnvironment(home))) {
    mkdirSync(path!, { recursive: true, mode: 0o700 });
  }
}

export function prepareRuntimeLocks(home: string): string {
  const directory = sandboxRuntimeEnvironment(home).PI_LOCKFILE_DIR!;
  mkdirSync(directory, { recursive: true, mode: 0o700 });
  return directory;
}

interface WorkspaceStorage {
  XDG_CACHE_HOME: string;
  XDG_STATE_HOME: string;
}

export function prepareWorkspaceStorage(home: string, workspace: string): WorkspaceStorage {
  const id = createHash("sha256").update(workspace).digest("hex");
  // Keep the backing directories outside the shared host-cache grants.
  let root = realpathSync(home);
  for (const name of [".local", "state", "pi-workspaces", id]) {
    root = ensureStorageDirectory(join(root, name));
  }
  return {
    XDG_CACHE_HOME: ensureStorageDirectory(join(root, "cache")),
    XDG_STATE_HOME: ensureStorageDirectory(join(root, "state")),
  };
}

function ensureStorageDirectory(path: string): string {
  try {
    mkdirSync(path, { mode: 0o700 });
  } catch (error) {
    if ((error as ErrnoError).code !== "EEXIST") throw error;
  }
  const entry = lstatSync(path);
  if (!entry.isDirectory() || entry.uid !== process.getuid!() || (entry.mode & 0o022) !== 0) {
    throw new UnsafeFileError({ message: `Unsafe Pi workspace storage directory: ${path}` });
  }
  return path;
}

export function sandboxRuntimeCommand(home: string, rawPi: string, envBinary: string, workspaceStorage: WorkspaceStorage): string[] {
  // Set child-only config after confinement; supervisor capture keeps the real store.
  const environment = {
    ...sandboxRuntimeEnvironment(home),
    ...workspaceStorage,
    // A nested sandbox launch must not retain a parent raw-launch notice.
    PI_NONO_MODE: "sandboxed",
    // Reload code from protected sources, never from a writable cache left by a previous session.
    JITI_FS_CACHE: "false",
    // Nono strips Node options; restore only this fixed warning filter after confinement.
    NODE_OPTIONS: "--disable-warning=UNDICI-EHPA",
  };
  return [envBinary, "--", ...Object.entries(environment).map(([name, value]) => `${name}=${value}`), rawPi];
}

export function prepareJitiCache(temporaryDirectory: string = tmpdir(), platform: NodeJS.Platform = process.platform): void {
  // Landlock grants bind existing paths; create the cache before nono resolves the profile.
  if (platform === "linux") mkdirSync(join(temporaryDirectory, "jiti"), { recursive: true, mode: 0o700 });
}

export function prepareNpmCache(home: string = homedir()): void {
  // Like Jiti's cache, these narrow profile paths must exist before Landlock grants are built.
  for (const directory of ["_cacache", "_logs"]) {
    mkdirSync(join(home, ".npm", directory), { recursive: true, mode: 0o700 });
  }
}
