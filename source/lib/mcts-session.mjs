import { spawn } from "node:child_process";
import { createInterface } from "node:readline";
import { setTimeout as delay } from "node:timers/promises";

const maxSessions = 6;
const idleMs = 120_000;
const chooseMs = 1_000;
const ponderMs = 3_000;
const sliceMs = 125;
const sessions = new Map();
let choosing = 0;
let pondering = false;

class Worker {
  constructor(executable, onClose) {
    this.onClose = onClose;
    this.process = spawn(executable, ["--mcts-session"], {
      stdio: ["pipe", "pipe", "ignore"],
      windowsHide: true,
    });
    this.lines = createInterface({ input: this.process.stdout });
    this.lines.on("line", (line) => {
      try {
        const message = JSON.parse(line);
        if (message?.error) throw Error(message.error);
        this.finish(null, message);
      } catch (error) {
        this.close(error);
      }
    });
    this.process.once("error", (error) => this.close(error));
    this.process.once("exit", () => this.close(Error("MCTS worker exited")));
    this.process.stdin.on("error", (error) => this.close(error));
  }

  send(command) {
    return new Promise((resolve, reject) => {
      this.reply = { resolve, reject };
      this.timer = setTimeout(
        () => this.close(Error("MCTS worker timed out")),
        5000,
      );
      this.process.stdin.write(command + "\n");
    });
  }

  finish(error, value) {
    if (!this.reply) return;
    clearTimeout(this.timer);
    const { resolve, reject } = this.reply;
    this.reply = null;
    if (error) reject(error);
    else resolve(value);
  }

  close(error = Error("MCTS session closed")) {
    this.finish(error);
    this.lines.close();
    this.process.kill();
    this.onClose();
  }
}

function getSession(id, executable) {
  const current = sessions.get(id);
  if (current) return current;
  if (sessions.size >= maxSessions) {
    const idle = [...sessions.values()]
      .filter((session) => !session.request && !session.pending)
      .sort((a, b) => a.lastUsed - b.lastUsed)[0];
    if (!idle) throw Error("All MCTS sessions are busy");
    idle.worker.close();
  }
  const session = { revision: 0, lastUsed: Date.now() };
  session.worker = new Worker(executable, () => {
    if (sessions.get(id) === session) sessions.delete(id);
  });
  sessions.set(id, session);
  return session;
}

setInterval(() => {
  for (const session of sessions.values()) {
    if (!session.request && Date.now() - session.lastUsed >= idleMs)
      session.worker.close();
  }
}, idleMs / 2).unref();

export function closeMctsSessions() {
  for (const session of sessions.values()) session.worker.close();
}

async function send(session, command) {
  session.pending = session.worker.send(command);
  try {
    return await session.pending;
  } finally {
    session.pending = null;
  }
}

async function commit(session, board) {
  if (session.board === board) return;
  await send(session, `commit ${board} 0`);
  session.board = board;
}

export async function searchMcts(request, executable, signal) {
  const { sessionId, revision, command, prefix, position } = request;
  if (signal.aborted) return;
  const session = getSession(sessionId, executable);
  if (revision < session.revision) return;
  session.revision = revision;
  session.request = request;
  const current = () =>
    !signal.aborted &&
    session.request === request &&
    sessions.get(sessionId) === session;
  const { board, turn, steps, passed } = position;
  const encoded = `${board.map((cell) => cell + 2).join("")} ${turn} ${steps} ${+passed}`;

  try {
    if (session.pending) await session.pending;
    if (!current()) return;
    if (command === "choose") {
      if (choosing >= 2) throw Error("All MCTS workers are busy");
      choosing++;
      try {
        await commit(session, encoded);
        if (current())
          return await send(session, `choose ${chooseMs} ${encoded}`);
      } finally {
        choosing--;
      }
      return;
    }

    const end = performance.now() + ponderMs;
    while (current() && performance.now() < end) {
      if (choosing || pondering) {
        await delay(50);
        continue;
      }
      pondering = true;
      try {
        await commit(session, encoded);
        if (current()) {
          const ponder = prefix.length
            ? `prefix ${sliceMs} ${encoded} ${prefix.join(" ")}`
            : `ponder ${sliceMs} ${encoded}`;
          await send(session, ponder);
        }
      } finally {
        pondering = false;
      }
    }
  } finally {
    if (session.request === request) session.request = null;
    session.lastUsed = Date.now();
  }
}
