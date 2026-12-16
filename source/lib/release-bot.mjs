import { execFile } from "node:child_process";
import { existsSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";
import { apply, initial } from "./game.ts";
import { searchMcts } from "./mcts-session.mjs";

const cachedProfile = "cached-reach";
export const BOT_PROFILE = "mcts";

const root = new URL("../../", import.meta.url);
const binaryName =
  process.platform === "win32" ? "virus-war-bot.exe" : "virus-war-bot";
const executable =
  process.env.VIRUS_WAR_BOT_EXECUTABLE ||
  fileURLToPath(new URL(`.local/bin/${binaryName}`, root));
const run = promisify(execFile);
const maxConcurrentTurns = 2;
let activeTurns = 0;

export function botsAvailable() {
  return existsSync(executable);
}

export function availableBotProfiles() {
  return botsAvailable() ? [BOT_PROFILE] : [];
}

export function botPosition(input) {
  if (!input || typeof input !== "object") return null;
  const { bot, board, turn, steps, passed } = input;
  if (
    ![cachedProfile, BOT_PROFILE].includes(bot) ||
    !Array.isArray(board) ||
    board.length !== 100 ||
    ![1, 2].includes(turn) ||
    ![0, 1, 2].includes(steps) ||
    typeof passed !== "boolean" ||
    (steps > 0 && passed)
  ) {
    return null;
  }
  for (const cell of board) {
    if (!Number.isInteger(cell) || cell < -2 || cell > 2) return null;
  }
  return { bot, board, turn, steps, passed };
}

export function mctsRequest(input, position) {
  const { command, sessionId, revision, prefix } = input;
  if (
    (command !== "choose" && command !== "ponder") ||
    typeof sessionId !== "string" ||
    !/^[a-f\d]{8}(?:-[a-f\d]{4}){3}-[a-f\d]{12}$/i.test(sessionId) ||
    !Number.isSafeInteger(revision) ||
    revision < 1 ||
    position.steps !== 0 ||
    !Array.isArray(prefix) ||
    prefix.length > (command === "choose" ? 0 : 2)
  )
    return null;

  const { board, turn, passed } = position;
  let game = { ...initial(1, turn), board, passed };
  try {
    for (const at of prefix) {
      if (!Number.isInteger(at) || at < 0 || at >= 100) return null;
      game = apply(game, turn, { action: "move", at }, 0);
      if (game.outcome || game.turn !== turn) return null;
    }
  } catch {
    return null;
  }
  return { command, sessionId, revision, prefix, position };
}

export async function playMcts(request, signal) {
  const result = await searchMcts(request, executable, signal);
  if (request.command === "choose" && result !== undefined)
    return verifyTurn(request.position, result);
}

function verifyTurn(position, actions) {
  if (
    !Array.isArray(actions) ||
    actions.length < 1 ||
    actions.length > 3 - position.steps
  ) {
    throw new Error("Bot did not return a complete turn");
  }
  const { board, turn, steps, passed } = position;
  let game = { ...initial(1, turn), board, steps, passed };
  for (const at of actions) {
    if (
      !Number.isInteger(at) ||
      at < -1 ||
      at >= 100 ||
      game.turn !== turn ||
      game.outcome
    ) {
      throw new Error("Bot returned an invalid action");
    }
    game = apply(
      game,
      turn,
      at === -1 ? { action: "pass" } : { action: "move", at },
      0,
    );
  }
  if (!game.outcome && game.turn === turn)
    throw new Error("Bot did not finish its turn");
  return actions;
}

export async function playBot(position) {
  if (activeTurns >= maxConcurrentTurns)
    throw new Error("All bot workers are busy");
  const { board, turn, steps, passed } = position;
  const args = [
    board.map((cell) => cell + 2).join(""),
    String(turn),
    String(steps),
    passed ? "1" : "0",
  ];

  activeTurns += 1;
  try {
    const { stdout } = await run(executable, args, {
      timeout: 5000,
      maxBuffer: 4096,
      windowsHide: true,
    });
    return verifyTurn(position, JSON.parse(stdout));
  } finally {
    activeTurns -= 1;
  }
}
