import { spawn } from "node:child_process";
import { existsSync } from "node:fs";
import { resolve } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { botProfile } from "./bot-profiles.mjs";
import { apply, initial } from "./game.ts";
import { BOT_PROFILE } from "./release-bot.mjs";

const root = fileURLToPath(new URL("../../", import.meta.url));
const script = resolve(root, "source/scripts/web-bots.py");
const exactLibrary = resolve(
  root,
  "runs/first-capture-search-20261215/web/virus-war-web-exact-captures.dll",
);
const adaptiveLibrary = resolve(
  root,
  "runs/opening-width-20261215/web/cnn-hybrid-web-opening-wide-combined-adaptive.dll",
);
const openingLibrary = resolve(
  root,
  "runs/opening-width-20261215/web/cnn-hybrid-web-opening-wide-combined.dll",
);
const legacyLibrary = resolve(
  root,
  "runs/cnn-hybrid-20261214/cnn-hybrid-web-cached-reach.dll",
);
const library =
  process.env.VIRUS_WAR_BOT_LIBRARY === undefined
    ? ([exactLibrary, adaptiveLibrary, openingLibrary].find(existsSync) ??
      legacyLibrary)
    : resolve(root, process.env.VIRUS_WAR_BOT_LIBRARY);
const checkpoint = resolve(
  root,
  process.env.VIRUS_WAR_CNN_CHECKPOINT ??
    "runs/overnight-cnn-20261213/models/cnn.pt",
);
const python = process.env.VIRUS_WAR_PYTHON ?? "python";

export function botsAvailable() {
  return [script, library, checkpoint].every(existsSync);
}

export async function availableBotProfiles() {
  if (!botsAvailable()) return [];
  const service = (worker ??= start());
  return service.ready;
}

export function botPosition(input) {
  if (!input || typeof input !== "object") return null;
  const { bot, board, turn, steps, passed } = input;
  const profile = botProfile(bot);
  if (!profile || bot === BOT_PROFILE) return null;
  const { budgetMs = profile.policy.budgetMs ?? 25 } = input;
  if (
    !Array.isArray(board) ||
    board.length !== 100 ||
    board.some((cell) => !Number.isInteger(cell) || cell < -2 || cell > 2) ||
    ![1, 2].includes(turn) ||
    ![0, 1, 2].includes(steps) ||
    typeof passed !== "boolean" ||
    (steps && passed) ||
    !Number.isInteger(budgetMs) ||
    budgetMs < 1 ||
    budgetMs > profile.maxBudgetMs
  )
    return null;
  return { bot, board, turn, steps, passed, budgetMs };
}

function verifyTurn(input, actions) {
  if (
    !Array.isArray(actions) ||
    !actions.length ||
    actions.length > 3 - input.steps
  ) {
    throw new Error("Bot did not send a full turn");
  }
  let game = {
    ...initial(1, input.turn),
    board: input.board,
    steps: input.steps,
    passed: input.passed,
  };
  for (const at of actions) {
    if (
      !Number.isInteger(at) ||
      at < -1 ||
      at > 99 ||
      game.turn !== input.turn ||
      game.outcome
    ) {
      throw new Error("Bot sent an invalid action");
    }
    game = apply(
      game,
      input.turn,
      at === -1 ? { action: "pass" } : { action: "move", at },
      0,
    );
  }
  if (!game.outcome && game.turn === input.turn)
    throw new Error("Bot turn was truncated");
  return actions;
}

let worker;
let nextId = 0;

function stop(service, error) {
  if (worker === service) worker = undefined;
  clearTimeout(service.startupTimer);
  service.resolveReady([]);
  for (const { reject, timer } of service.pending.values()) {
    clearTimeout(timer);
    reject(error);
  }
  service.pending.clear();
  service.lines.close();
  if (service.child.exitCode === null && !service.child.killed)
    service.child.kill();
}

function start() {
  const child = spawn(
    python,
    ["-B", "-u", script, "--library", library, "--checkpoint", checkpoint],
    {
      cwd: root,
      windowsHide: true,
      stdio: ["pipe", "pipe", "pipe"],
    },
  );
  const lines = createInterface({ input: child.stdout, crlfDelay: Infinity });
  let resolveReady;
  const ready = new Promise((resolve) => {
    resolveReady = resolve;
  });
  const service = { child, lines, pending: new Map(), ready, resolveReady };
  service.startupTimer = setTimeout(
    () => stop(service, new Error("Bot worker did not start")),
    30000,
  );
  lines.on("line", (line) => {
    let reply;
    try {
      reply = JSON.parse(line);
    } catch {
      stop(service, new Error("Invalid bot response"));
      return;
    }
    if (reply?.ready === true) {
      clearTimeout(service.startupTimer);
      const profiles = Array.isArray(reply.profiles)
        ? reply.profiles.filter(botProfile)
        : [];
      service.resolveReady(profiles);
      return;
    }
    const pending = service.pending.get(reply?.id);
    if (!pending) return;
    service.pending.delete(reply.id);
    clearTimeout(pending.timer);
    if (reply.error) pending.reject(new Error(String(reply.error)));
    else pending.resolve(reply.actions);
  });
  child.stderr.on("data", (chunk) => process.stderr.write(chunk));
  child.on("error", (error) => stop(service, error));
  child.stdin.on("error", (error) => stop(service, error));
  child.on("close", (code) =>
    stop(service, new Error(`Bot worker closed (${code})`)),
  );
  return service;
}

export async function playBot(input) {
  const service = (worker ??= start());
  const id = ++nextId;
  const actions = await new Promise((resolve, reject) => {
    const timer = setTimeout(
      () => stop(service, new Error("Bot worker timed out")),
      30000,
    );
    service.pending.set(id, { resolve, reject, timer });
    service.child.stdin.write(JSON.stringify({ id, ...input }) + "\n");
  });
  return verifyTurn(input, actions);
}

export function closeBots() {
  if (worker) stop(worker, new Error("Local server closed"));
}
