/**
 * OhMyGame Native Plugin Entrypoint for Genesis-Render
 *
 * Implements OhMyGame's native `gameUse` runtime hook (`open`, `inspect`,
 * `act`, `capture`, `captureFrame`, `close`) by driving
 * `build/bin/genesis_player --playtest-ipc` over stdio NDJSON.
 */
import { spawn, execFile } from "node:child_process";
import path from "node:path";
import readline from "node:readline";
import { promisify } from "node:util";

const execFileAsync = promisify(execFile);

function mapOhMyGameActions(actions = []) {
  const out = [];
  for (const a of actions) {
    if (!a || typeof a !== "object") continue;
    if (a.type === "click" && a.target && typeof a.target.x === "number" && typeof a.target.y === "number") {
      out.push({ type: "click", x: a.target.x, y: a.target.y, button: 0, frames: 1 });
    } else if (a.type === "press" && typeof a.key === "string") {
      out.push({ type: "press", key: a.key, duration_ms: typeof a.duration === "number" ? a.duration : 50 });
    } else if (a.type === "wait" && typeof a.milliseconds === "number") {
      out.push({ type: "wait", ms: a.milliseconds });
    }
  }
  return out;
}

class GenesisIpcClient {
  constructor(playerBin, backend) {
    this.proc = spawn(playerBin, ["--playtest-ipc", "--backend", backend], {
      stdio: ["pipe", "pipe", "pipe"],
    });
    this.rl = readline.createInterface({ input: this.proc.stdout });
    this.pending = [];
    this.seq = 0;
    this.rl.on("line", (line) => {
      const next = this.pending.shift();
      if (!next) return;
      try {
        next.resolve(JSON.parse(line));
      } catch (err) {
        next.reject(err);
      }
    });
    this.proc.on("exit", () => {
      while (this.pending.length > 0) {
        this.pending.shift().reject(new Error("genesis_player IPC process exited"));
      }
    });
  }

  send(payload) {
    return new Promise((resolve, reject) => {
      this.seq += 1;
      this.pending.push({ resolve, reject });
      this.proc.stdin.write(JSON.stringify({ ...payload, id: this.seq }) + "\n");
    });
  }

  async close() {
    try {
      await this.send({ op: "close" });
    } catch {
      this.proc.kill();
    }
  }
}

export function activate(context) {
  const sessions = new Map();
  let sessionSeq = 0;

  function resolvePaths() {
    const root = String(context.configuration?.genesisRoot || process.env.GENESIS_RENDER_ROOT || "");
    const backend = String(context.configuration?.backend || "metal");
    const playerBin = path.join(root, "build", "bin", "genesis_player");
    const cliPy = path.join(root, "tools", "genesis_cli.py");
    return { root, backend, playerBin, cliPy };
  }

  context.registerProjectType("genesis-game", {
    async gameUse(input) {
      const { backend, playerBin } = resolvePaths();
      const projectRoot = context.projectRoot || process.cwd();

      if (input.operation === "open") {
        const client = new GenesisIpcClient(playerBin, backend);
        const res = await client.send({
          op: "open",
          project: projectRoot,
          backend,
          headless: true,
          width: input.viewport?.width || 640,
          height: input.viewport?.height || 360,
        });
        if (!res.ok) {
          await client.close();
          throw new Error(res.error || "genesis_player open failed");
        }
        const sid = `genesis_${++sessionSeq}`;
        sessions.set(sid, client);
        return {
          session: sid,
          viewport: { width: res.width, height: res.height },
          gameState: { snapshot: res.snapshot ?? null, ui_widgets: res.ui_widgets ?? [], script_errors: res.script_errors ?? [] },
        };
      }

      const client = sessions.get(input.session);
      if (!client) throw new Error(`Unknown Genesis session: ${input.session}`);

      if (input.operation === "inspect") {
        const res = await client.send({ op: "inspect" });
        return {
          viewport: { width: res.width, height: res.height },
          gameState: { snapshot: res.snapshot ?? null, ui_widgets: res.ui_widgets ?? [], script_errors: res.script_errors ?? [] },
        };
      }
      if (input.operation === "act") {
        await client.send({ op: "act", actions: mapOhMyGameActions(input.actions) });
        const res = await client.send({ op: "inspect" });
        return {
          viewport: { width: res.width, height: res.height },
          gameState: { snapshot: res.snapshot ?? null, ui_widgets: res.ui_widgets ?? [], script_errors: res.script_errors ?? [] },
        };
      }
      if (input.operation === "capture") {
        const res = await client.send({ op: "capture", path: input.output });
        return { frame: res.frame, notes: res.is_blank ? "warning: blank frame detected" : undefined };
      }
      if (input.operation === "captureFrame") {
        const res = await client.send({ op: "captureFrame", frame: input.frame, path: input.output });
        return { frame: res.frame, notes: res.is_blank ? "warning: blank frame detected" : undefined };
      }
      if (input.operation === "close") {
        sessions.delete(input.session);
        await client.close();
        return { closed: true };
      }
      throw new Error(`Unsupported gameUse operation: ${input.operation}`);
    },
  });

  context.registerTool?.("genesis_validate", async (args = {}) => {
    const { cliPy, playerBin } = resolvePaths();
    const target = args.target ? path.resolve(context.projectRoot || ".", args.target) : (context.projectRoot || ".");
    const { stdout } = await execFileAsync("python3", [cliPy, "validate", target, "--player", playerBin, "--json"]);
    return JSON.parse(stdout);
  });

  context.registerTool?.("genesis_pack", async (args = {}) => {
    const { cliPy } = resolvePaths();
    const projectRoot = context.projectRoot || ".";
    const cmdArgs = [cliPy, "pack", projectRoot];
    if (args.output) cmdArgs.push("-o", path.resolve(projectRoot, args.output));
    const { stdout } = await execFileAsync("python3", cmdArgs);
    return { ok: true, output: stdout.trim() };
  });

  context.onDispose?.(async () => {
    for (const client of sessions.values()) await client.close();
    sessions.clear();
  });
}
