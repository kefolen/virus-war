import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFile } from "node:fs/promises";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { apply, initial, legal, other } from "../lib/game.ts";
import { HeadlessGame, PASS, toGameCommand } from "../lib/headless.mjs";

const wasm = await WebAssembly.compile(
  await readFile(new URL("../../.local/bin/virus-war.wasm", import.meta.url)),
);

function checkPosition(game, reference, context) {
  assert.deepEqual(
    [game.turn, game.steps, game.passed, game.outcome],
    [reference.turn, reference.steps, reference.passed, reference.outcome],
    context,
  );
  assert.deepEqual(
    reference.board.map((_, cell) => game.cellAt(cell)),
    reference.board,
    context,
  );
  const expected = [...legal(reference)].sort((a, b) => a - b);
  const actual = Array.from(game.legalMoves.subarray(0, game.legalCount)).sort(
    (a, b) => a - b,
  );
  assert.deepEqual(actual, expected, context);
  return expected;
}

function play(game, reference, action) {
  game.play(action);
  const next = apply(reference, reference.turn, toGameCommand(action), 0);
  checkPosition(game, next, `after action ${action}`);
  return next;
}

test("headless adjacency respects board edges and crosses word boundaries", () => {
  const game = new HeadlessGame(wasm);
  checkPosition(game, initial());
  for (const [live, neighbor] of [
    [9, 19],
    [31, 32],
    [63, 64],
    [95, 96],
  ]) {
    const reference = initial();
    reference.board[live] = 1;
    reference.board[99] = 2;
    game.reset(reference);
    const choices = checkPosition(game, reference, `live mark at ${live}`);
    assert.ok(choices.includes(neighbor));
    if (live === 9) assert.deepEqual(choices, [8, 18, 19]);
  }
});

test("headless reach follows newly connected chains and loses detached chains", () => {
  let reference = initial();
  reference.board[0] = 1;
  reference.board[11] = reference.board[99] = 2;
  reference.board[20] = -1;
  reference.board[22] = reference.board[33] = -2;
  const game = new HeadlessGame(wasm, { ...reference, turn: 2 });
  assert.ok(checkPosition(game, { ...reference, turn: 2 }).includes(34));

  game.reset(reference);
  assert.ok(!checkPosition(game, reference).includes(30));
  reference = play(game, reference, 11);
  assert.ok(checkPosition(game, reference).includes(30));
  reference = play(game, reference, 1);
  reference = play(game, reference, 2);
  const opponentMoves = checkPosition(game, reference);
  assert.equal(game.turn, 2);
  assert.ok(!opponentMoves.includes(34));
  assert.ok(opponentMoves.includes(98));
});

test("headless early handoff and blocked turns keep the game open until two passes", () => {
  let reference = initial();
  reference.board.fill(-2);
  reference.board[0] = 1;
  reference.board[1] = 0;
  reference.board[99] = 2;
  const game = new HeadlessGame(wasm, reference);
  assert.deepEqual(checkPosition(game, reference), [1]);

  reference = play(game, reference, 1);
  assert.equal(game.steps, 0);
  assert.equal(game.turn, 2);
  reference = play(game, reference, PASS);
  assert.equal(game.turn, 1);
  assert.equal(game.legalCount, 0);
  assert.equal(game.outcome, 0);
  play(game, reference, PASS);
  assert.equal(game.outcome, "draw");
  assert.equal(game.cellAt(0), 1);
  assert.equal(game.cellAt(99), 2);
});

test("headless opening uses the corner and elimination requires a real capture", () => {
  let reference = initial();
  const game = new HeadlessGame(wasm);
  for (const turn of [
    [0, 11, 22],
    [33, 44, 55],
    [66, 77, 88],
  ]) {
    for (const cell of turn) reference = play(game, reference, cell);
    assert.deepEqual(checkPosition(game, reference), [99]);
    reference = play(game, reference, PASS);
  }
  reference = play(game, reference, 99);
  reference = play(game, reference, 98);
  reference = play(game, reference, 89);
  assert.equal(game.turn, 2);
  assert.equal(game.legalCount, 0);
  assert.equal(game.outcome, 0);

  reference = initial();
  reference.board[0] = 1;
  reference.board[33] = 2;
  game.reset(reference);
  for (const cell of [11, 22, 33]) reference = play(game, reference, cell);
  assert.equal(game.turn, 1);
  assert.equal(game.steps, 3);
  assert.equal(game.outcome, 1);
  assert.throws(() => game.play(PASS));
  checkPosition(game, reference);
});

test("headless rejects invalid actions without modifying state and resets from a copy", () => {
  const reference = initial();
  const game = new HeadlessGame(wasm, reference);
  for (const action of [-2, 100, 4, 0.5, "0", NaN, 2 ** 32]) {
    assert.throws(() => game.play(action), `accepted invalid action ${action}`);
    checkPosition(game, reference);
  }
  const first = play(game, reference, 0);
  assert.equal(reference.board[0], 0);
  assert.throws(() => game.play(PASS));
  checkPosition(game, first);

  const next = new HeadlessGame(wasm, first);
  play(next, first, 11);
  assert.equal(first.board[11], 0);
  checkPosition(game, first);
  const pendingDraw = apply(reference, reference.turn, { action: "pass" }, 0);
  next.reset(pendingDraw);
  checkPosition(next, pendingDraw);
  const draw = play(next, pendingDraw, PASS);
  next.reset(draw);
  checkPosition(next, draw);
  next.reset();
  checkPosition(next, initial());
});

test("headless and reference agree action for action in seeded full games", () => {
  let seed = 0x37f450b7;
  const random = () => {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
    return seed / 2 ** 32;
  };
  const game = new HeadlessGame(wasm);
  for (let match = 0; match < 48; match++) {
    let reference = initial(1, match % 8 === 0 ? 2 : 1);
    game.reset(reference);
    let actions = 0;
    while (!reference.outcome) {
      const context = `match ${match + 1}, action ${actions + 1}`;
      let options = checkPosition(game, reference, context);
      if (match % 3 === 1) {
        const captures = options.filter(
          (cell) => reference.board[cell] === other(reference.turn),
        );
        if (captures.length) options = captures;
      }
      const shouldPass =
        !options.length ||
        (match % 3 === 2 && reference.steps === 0 && random() < 0.06);
      const action = shouldPass
        ? PASS
        : options[Math.floor(random() * options.length)];
      game.play(action);
      reference = apply(reference, reference.turn, toGameCommand(action), 0);
      assert.ok(++actions <= 402, context);
    }
    checkPosition(game, reference, `result of match ${match + 1}`);
  }
});

test("bulk self-play reproduces reference results with different worker counts", () => {
  const script = fileURLToPath(
    new URL("../scripts/self-play.mjs", import.meta.url),
  );
  const games = 24;
  const seed = 42;
  for (const policy of ["random", "capture"]) {
    const expected = { xWins: 0, oWins: 0, draws: 0, actions: 0, passes: 0 };
    for (let match = 0; match < games; match++) {
      let reference = initial();
      let random = (seed ^ Math.imul(match + 1, 0x9e3779b9)) >>> 0;
      while (!reference.outcome) {
        let choices = [...legal(reference)].sort((a, b) => a - b);
        if (policy === "capture") {
          const captures = choices.filter(
            (cell) => reference.board[cell] === other(reference.turn),
          );
          if (captures.length) choices = captures;
        }
        let action = PASS;
        if (choices.length) {
          random = (Math.imul(random, 1664525) + 1013904223) >>> 0;
          action = choices[Math.floor((random / 2 ** 32) * choices.length)];
        } else {
          expected.passes++;
        }
        expected.actions++;
        reference = apply(reference, reference.turn, toGameCommand(action), 0);
      }
      if (reference.outcome === 1) expected.xWins++;
      else if (reference.outcome === 2) expected.oWins++;
      else expected.draws++;
    }
    for (const workers of [1, 5]) {
      const result = spawnSync(
        process.execPath,
        [
          script,
          "--games",
          String(games),
          "--workers",
          String(workers),
          "--seed",
          String(seed),
          "--policy",
          policy,
        ],
        { encoding: "utf8" },
      );
      assert.equal(result.status, 0, result.stderr);
      const actual = JSON.parse(result.stdout);
      assert.equal(actual.workers, workers);
      assert.equal(actual.games, games);
      for (const [key, value] of Object.entries(expected))
        assert.equal(
          actual[key],
          value,
          `${policy}, ${workers} workers, ${key}`,
        );
    }
  }
});
