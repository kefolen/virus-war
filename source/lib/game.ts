export type Side = 1 | 2;
export type Control = { minutes: number; increment: number };
export type Clock = Control & {
  remaining: [number, number];
  since: number | null;
  gifts?: [number, number];
  beforeGifts?: number;
};
export type Score = [number, number];
export type Game = {
  score?: Score;
  clock?: Clock;
  reason?: "resign" | "timeout";
  board: number[];
  turn: Side;
  number: number;
  steps: number;
  passed: boolean;
  outcome: Side | 0 | "draw";
  last: number[];
  moves: number[];
  restart: Side | 0;
  round: number;
};
export type Room = {
  code: string;
  rev: number;
  side: Side;
  ready: boolean;
  game: Game;
  serverTime?: number;
};
export type Command = { action: string; at?: number; control?: Control | null };
export const other = (s: Side): Side => (s === 1 ? 2 : 1);
export const symbols = ["", "Крестики", "Нолики"];
export const files = "ABCDEFGHIJ";
export const coords = (i: number) => files[i % 10] + (Math.floor(i / 10) + 1);

// Convert in either direction between a board index and an index in the player's view.
export function viewIndex(cell: number, side: Side) {
  const rank = Math.floor(cell / 10),
    file = cell % 10;
  return side === 1 ? (9 - rank) * 10 + file : rank * 10 + 9 - file;
}

export function validControl(value: unknown): value is Control {
  const c = value as Control;
  return (
    !!c &&
    Number.isInteger(c.minutes) &&
    c.minutes >= 1 &&
    c.minutes <= 180 &&
    Number.isInteger(c.increment) &&
    c.increment >= 0 &&
    c.increment <= 60
  );
}
export function timeLabel(c: Control) {
  return (
    c.minutes +
    " мин" +
    (c.increment ? " + " + c.increment + " с за ход" : " без добавки")
  );
}

export function makeClock(
  { minutes, increment }: Control,
  since: number | null,
): Clock {
  const ms = minutes * 60000;
  return { minutes, increment, remaining: [ms, ms], since };
}

export function ticking(g: Game) {
  return !g.outcome && g.number > 2 && g.clock?.since != null;
}

export function timeLeft(g: Game, side: Side, now: number) {
  const c = g.clock;
  if (!c) return 0;
  const running = side === g.turn && ticking(g);
  return Math.max(
    0,
    c.remaining[side - 1] - (running ? Math.max(0, now - c.since!) : 0),
  );
}

// Score is stored with the result in the same room revision. An older
// room without a score may still have the last game's result available.
function pointsFor(result: Game["outcome"]): Score {
  return result === "draw"
    ? [0.5, 0.5]
    : [result === 1 ? 1 : 0, result === 2 ? 1 : 0];
}
export function seriesScore(game: Game): Score {
  return game.score ?? pointsFor(game.outcome);
}
function settle(previous: Game, next: Game) {
  if (previous.outcome || !next.outcome) return;
  const [x, o] = seriesScore(previous);
  const [dx, dO] = pointsFor(next.outcome);
  next.score = [x + dx, o + dO];
  next.restart = 0;
}
export function scoreText(score: number) {
  return String(score).padStart(2, "0");
}

export function expired(g: Game, now: number): Game | null {
  if (!g.clock || !ticking(g) || timeLeft(g, g.turn, now) > 0) return null;
  const end = structuredClone(g);
  end.clock!.remaining[g.turn - 1] = 0;
  end.clock!.since = null;
  end.outcome = other(g.turn);
  end.reason = "timeout";
  settle(g, end);
  return end;
}

export function initial(round = 1, turn: Side = 1): Game {
  return {
    score: [0, 0],
    board: Array(100).fill(0),
    turn,
    number: 1,
    steps: 0,
    passed: false,
    outcome: 0,
    last: [],
    moves: [],
    restart: 0,
    round,
  };
}

export function rematch(game: Game): Game {
  const fresh = initial(game.round + 1);
  fresh.score = [...seriesScore(game)];
  if (game.clock) fresh.clock = makeClock(game.clock, null);
  return fresh;
}

const adjacent = Array.from({ length: 100 }, (_, i) =>
  [-11, -10, -9, -1, 1, 9, 10, 11]
    .map((d) => i + d)
    .filter((j) => j >= 0 && j < 100 && Math.abs((j % 10) - (i % 10)) <= 1),
);

// A negative cell belongs to the player who captured it. A disconnected
// cluster cannot extend that player's reach until a live mark touches it.
export function reach(board: number[], side: Side) {
  const sources = new Set<number>();
  const targets = new Set<number>();
  board.forEach((value, i) => {
    if (value === side) sources.add(i);
  });
  for (const i of sources) {
    for (const j of adjacent[i]) {
      if (board[j] === -side) sources.add(j);
      if (board[j] === 0 || board[j] === other(side)) targets.add(j);
    }
  }
  return { sources, targets };
}

export function legal(g: Game, side: Side = g.turn) {
  if (g.outcome) return new Set<number>();
  if (!g.board.includes(side) && !g.board.includes(-other(side))) {
    const corner = side === 1 ? 0 : 99;
    return new Set(g.board[corner] === 0 ? [corner] : []);
  }
  return reach(g.board, side).targets;
}

function endTurn(g: Game) {
  g.turn = other(g.turn);
  g.number++;
  g.last = g.moves;
  g.moves = [];
  g.steps = 0;
}

// The active clock is settled once per accepted command. A restart request
// cannot pause a timed game. Untimed opening turns earn no increment.
export function apply(
  game: Game,
  side: Side,
  cmd: Command,
  now = Date.now(),
): Game {
  const timeout = expired(game, now);
  if (timeout) return timeout;
  const next = transition(game, side, cmd);
  settle(game, next);
  if (!game.clock || next.round !== game.round) return next;
  if (!game.outcome) {
    const clock = next.clock!;
    const completed =
      ticking(game) && cmd.action === "move" && game.steps === 2;
    clock.remaining[game.turn - 1] =
      timeLeft(game, game.turn, now) + (completed ? clock.increment * 1000 : 0);
    clock.since =
      next.outcome || next.number <= 2
        ? null
        : Math.max(now, game.clock.since ?? now);
    if (cmd.action === "gift") {
      const recipient = other(side) - 1;
      clock.remaining[recipient] += 15000;
      clock.gifts ??= [0, 0];
      clock.gifts[recipient]++;
    } else delete clock.beforeGifts;
  }
  return next;
}

function transition(game: Game, side: Side, { action, at }: Command): Game {
  const g = structuredClone(game);
  if (action === "restart") {
    if (g.restart === side) throw Error("Запрос уже отправлен");
    if (g.restart) return rematch(g);
    g.restart = side;
    return g;
  }
  if (action === "cancel" && g.restart) {
    g.restart = 0;
    return g;
  }
  if (action === "gift") {
    if (!g.clock || g.outcome)
      throw Error("Добавить время можно только в партии с таймером");
    return g;
  }
  if (action === "resign" && !g.outcome) {
    g.reason = "resign";
    g.outcome = other(side);
    return g;
  }
  if (g.restart && !g.clock) throw Error("Сначала решите, начать ли заново");
  if (g.outcome || side !== g.turn) throw Error("Сейчас нельзя ходить");
  if (action === "undo") {
    if (g.steps < 1 || g.steps >= 3 || g.moves.length !== g.steps)
      throw Error("Нет действий для отмены");
    const cell = g.moves.pop()!;
    // This turn can only add our mark or capture a live opponent.
    g.board[cell] = g.board[cell] === -side ? other(side) : 0;
    g.steps--;
    // Only a pass leaves an empty move list after a completed turn.
    g.passed = g.steps === 0 && g.number > 1 && !g.last.length;
    return g;
  }
  if (action === "pass") {
    if (g.steps) throw Error("Пропустить можно только целый ход");
    if (g.passed) g.outcome = "draw";
    else {
      g.passed = true;
      endTurn(g);
    }
    return g;
  }
  if (action !== "move" || typeof at !== "number" || !legal(g).has(at))
    throw Error("Недоступная клетка");
  const opponent = other(side);
  const captured = g.board[at] === opponent;
  g.board[at] = captured ? -side : side;
  g.moves.push(at);
  g.steps++;
  g.passed = false;
  if (captured && !g.board.includes(opponent)) g.outcome = side;
  else if (g.steps === 3 || !legal(g).size) endTurn(g);
  return g;
}
