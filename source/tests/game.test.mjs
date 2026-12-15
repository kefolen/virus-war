import { test } from "node:test";
import assert from "node:assert/strict";
import {
  initial,
  legal,
  reach,
  apply,
  other,
  makeClock,
  expired,
  timeLeft,
  coords,
  viewIndex,
  seriesScore,
  scoreText,
  rematch,
} from "../lib/game.ts";

import { isSnowSeason } from "../lib/season.ts";

const move = (g, i) => apply(g, g.turn, { action: "move", at: i });
const pass = (g) => apply(g, g.turn, { action: "pass" });
test("opposite corners, 3 steps, diagonals, mandatory sequence", () => {
  let g = initial();
  assert.deepEqual([...legal(g)], [0]);
  assert.throws(() => move(g, 1));
  assert.throws(() => apply(g, 2, { action: "move", at: 0 }));
  g = move(g, 0);
  assert.throws(() => move(g, 9));
  assert.throws(() => pass(g));
  g = move(move(g, 11), 22);
  assert.equal(g.turn, 2);
  assert.deepEqual([...legal(g)], [99]);
  g = move(move(move(g, 99), 88), 77);
  assert.equal(g.turn, 1);
  assert.equal(g.outcome, 0);
  assert.equal(g.steps, 0);
});
test("connected and isolated chains, no recapture", () => {
  let g = initial();
  g.board[0] = 1;
  g.board[11] = 2;
  g.board[22] = -1;
  g.board[33] = -1;
  g.board[44] = -2;
  g.board[99] = 2;
  assert.ok(!legal(g).has(34));
  g = move(g, 11);
  assert.equal(g.board[11], -1);
  assert.ok(legal(g).has(34));
  assert.ok(!legal(g).has(44));
  assert.ok(!legal(g).has(55));
  assert.ok(!legal(g, 2).has(11));
  assert.throws(() => move(g, 11));
  assert.deepEqual([...reach(g.board, 1).sources], [0, 11, 22, 33]);
});
test("capturing the last living opponent mark wins immediately", () => {
  const g = initial();
  g.board[0] = 1;
  g.board[11] = 2;
  const win = move(g, 11);
  assert.equal(win.outcome, 1);
  assert.equal(win.steps, 1);
  assert.equal(win.board[11], -1);
  assert.deepEqual(win.score, [1, 0]);
});
test("blockade leaves the game open and the blocked player can pass", () => {
  let g = initial();
  g.board[0] = 1;
  g.board[11] = 2;
  g.board[99] = 2;
  for (const cell of [88, 89, 98]) g.board[cell] = -1;

  g = move(g, 11);
  assert.equal(legal(g, 2).size, 0);
  assert.equal(g.outcome, 0);
  assert.equal(g.turn, 1);
  g = move(move(g, 22), 33);
  assert.equal(g.outcome, 0);
  assert.equal(g.turn, 2);
  assert.equal(legal(g).size, 0);

  const passed = pass(g);
  assert.equal(passed.outcome, 0);
  assert.equal(passed.turn, 1);
  const draw = pass(passed);
  assert.equal(draw.outcome, "draw");
  assert.equal(draw.board[99], 2);
  assert.deepEqual(draw.score, [0.5, 0.5]);

  g = move(move(move(passed, 44), 55), 66);
  assert.equal(g.outcome, 0);
  assert.equal(g.passed, false);
  g = move(pass(g), 77);
  const win = move(g, 99);
  assert.equal(win.outcome, 1);
  assert.deepEqual(win.score, [1, 0]);
});
test("taking the starting corner does not eliminate an opponent who has not placed a mark", () => {
  let g = initial();
  for (const cells of [
    [0, 11, 22],
    [33, 44, 55],
    [66, 77, 88],
  ]) {
    for (const cell of cells) g = move(g, cell);
    g = pass(g);
  }
  g = move(g, 99);
  assert.equal(legal(g, 2).size, 0);
  assert.equal(g.outcome, 0);
  g = move(move(g, 98), 89);
  assert.equal(g.turn, 2);
  assert.equal(g.outcome, 0);
  assert.equal(pass(pass(g)).outcome, "draw");
});
test("two full passes yield draw, move cancels prior pass", () => {
  assert.equal(pass(pass(initial())).outcome, "draw");
  let g = move(move(move(pass(initial()), 99), 88), 77);
  assert.equal(pass(g).outcome, 0);
  assert.ok(legal(pass(passBoard())).has(33));
  function passBoard() {
    return move(move(move(initial(), 0), 11), 22);
  }
});
test("restart needs two players and resets all play", () => {
  const g = apply(move(initial(), 0), 1, { action: "restart" });
  assert.throws(() => move(g, 1));
  assert.throws(() => apply(g, 1, { action: "restart" }));
  const reset = apply(g, 2, { action: "restart" });
  assert.deepEqual(reset, initial(2));
  assert.equal(apply(g, 2, { action: "cancel" }).board[0], 1);
});
test("complete random games are bounded and only end by elimination or two passes", () => {
  for (let n = 0; n < 150; n++) {
    let g = initial();
    let count = 0;
    while (!g.outcome) {
      const options = [...legal(g)];
      const previous = g;
      g = options.length
        ? move(g, options[Math.floor(Math.random() * options.length)])
        : pass(g);
      if (g.outcome === "draw") assert.equal(previous.passed, true);
      else if (g.outcome) assert.ok(previous.board.includes(other(g.outcome)));
      assert.ok(++count <= 402);
    }
    if (g.outcome !== "draw") assert.ok(!g.board.includes(other(g.outcome)));
  }
});

test("chess coordinates start at bottom left and cover every cell", () => {
  assert.deepEqual([0, 9, 90, 99].map(coords), ["A1", "J1", "A10", "J10"]);
  const names = Array.from({ length: 100 }, (_, i) => coords(i));
  assert.equal(new Set(names).size, 100);
  assert.ok(names.every((s) => /^[A-J](10|[1-9])$/.test(s)));
  assert.equal(viewIndex(0, 1), 90);
  assert.equal(viewIndex(99, 2), 90);
  for (let cell = 0; cell < 100; cell++) {
    const xView = viewIndex(cell, 1),
      oView = viewIndex(cell, 2);
    assert.equal(viewIndex(xView, 1), cell);
    assert.equal(viewIndex(oView, 2), cell);
    assert.equal(xView + oView, 99);
  }
});
function timed() {
  return {
    ...initial(),
    number: 3,
    clock: makeClock({ minutes: 1, increment: 3 }, 1000),
  };
}
test("only the third move earns time, spent time carries over, passes earn none", () => {
  let g = timed();
  for (const [i, t, remaining] of [
    [0, 2000, 59000],
    [11, 3500, 57500],
    [22, 7000, 57000],
  ]) {
    g = apply(g, 1, { action: "move", at: i }, t);
    assert.deepEqual(g.clock.remaining, [remaining, 60000]);
  }
  assert.equal(timeLeft(g, 2, 9000), 58000);
  assert.equal(timeLeft(g, 1, 9000), 57000);
  g = apply(g, 2, { action: "pass" }, 10000);
  assert.equal(g.turn, 1);
  assert.deepEqual(g.clock.remaining, [57000, 57000]);
  g = apply(g, 1, { action: "move", at: 33 }, 12000);
  assert.deepEqual(g.clock.remaining, [55000, 57000]);
});
test("partial turn with no legal continuation does not earn time", () => {
  const g = timed();
  g.board.fill(-2);
  g.board[0] = 1;
  g.board[1] = 0;
  g.board[99] = 2;
  const next = apply(g, 1, { action: "move", at: 1 }, 4000);
  assert.equal(next.turn, 2);
  assert.deepEqual(next.clock.remaining, [57000, 60000]);
});
test("restart offer never pauses clocks and cannot block a legal move", () => {
  let g = apply(timed(), 2, { action: "restart" }, 5000);
  assert.equal(timeLeft(g, 1, 10000), 51000);
  g = apply(g, 1, { action: "move", at: 0 }, 12000);
  assert.equal(g.clock.remaining[0], 49000);
  g = apply(g, 1, { action: "cancel" }, 18000);
  assert.equal(g.clock.remaining[0], 43000);
  assert.equal(g.restart, 0);
  g = apply(g, 1, { action: "restart" }, 20000);
  g = apply(g, 2, { action: "restart" }, 21000);
  assert.deepEqual(g.clock, makeClock({ minutes: 1, increment: 3 }, null));
  assert.equal(g.round, 2);
});
test("deadline includes exact zero, timeout beats even the third action", () => {
  let g = apply(timed(), 1, { action: "move", at: 0 }, 5000);
  g = apply(g, 1, { action: "move", at: 11 }, 6000);
  assert.equal(expired(g, 60999), null);
  const win = apply(g, 1, { action: "move", at: 22 }, 61000);
  assert.equal(win.reason, "timeout");
  assert.equal(win.outcome, 2);
  assert.equal(win.board[22], 0);
  assert.deepEqual(win.clock.remaining, [0, 60000]);
  assert.equal(timeLeft(win, 2, 90000), 60000);
  assert.equal(expired(win, 90000), null);
  assert.throws(() => apply(win, 2, { action: "resign" }, 90000));
});
test("either side may resign and rematch resets timers and reason", () => {
  for (const side of [1, 2]) {
    let g = apply(timed(), side, { action: "resign" }, 2300);
    assert.equal(g.reason, "resign");
    assert.equal(g.outcome, other(side));
    assert.deepEqual(g.clock.remaining, [58700, 60000]);
    assert.throws(() => apply(g, 1, { action: "move", at: 0 }, 4000));
    g = apply(g, 1, { action: "restart" }, 140000);
    g = apply(g, 2, { action: "restart" }, 150000);
    assert.deepEqual(g, {
      ...initial(2),
      score: side === 1 ? [0, 1] : [1, 0],
      clock: makeClock({ minutes: 1, increment: 3 }, null),
    });
  }
  const old = apply(initial(), 2, { action: "resign" });
  assert.equal(old.outcome, 1);
  assert.equal(old.clock, undefined);
});
test("crosses open every accepted rematch, even when noughts were to move", () => {
  let game = initial();
  for (let round = 2; round <= 4; round++) {
    game = pass(game);
    const pending = apply(game, 1, { action: "restart" });
    assert.equal(pending.turn, 2);
    game = apply(pending, 2, { action: "restart" });
    assert.deepEqual(game, initial(round));
    assert.deepEqual([...legal(game)], [0]);
  }
});
test("both opening turns are untimed in either order, then countdown begins", () => {
  for (const first of [1, 2]) {
    let g = {
      ...initial(1, first),
      clock: makeClock({ minutes: 1, increment: 2 }, null),
    };
    let now = 1000;
    for (const s of [first, other(first)]) {
      for (const at of s === 1 ? [0, 11, 22] : [99, 88, 77]) {
        now += 120000;
        assert.equal(expired(g, now), null);
        assert.equal(g.clock.since, null);
        assert.equal(timeLeft(g, s, now), 60000);
        g = apply(g, s, { action: "move", at }, now);
      }
    }
    assert.equal(g.clock.since, now);
    assert.deepEqual(g.clock.remaining, [60000, 60000]);
    assert.equal(timeLeft(g, first, now + 2000), 58000);
    assert.equal(timeLeft(g, other(first), now + 2000), 60000);
    assert.equal(expired(g, now + 59999), null);
    assert.equal(expired(g, now + 60000).outcome, other(first));
    for (const at of first === 1 ? [33, 44, 55] : [66, 55, 44]) {
      now += 1000;
      g = apply(g, first, { action: "move", at }, now);
    }
    assert.equal(g.clock.remaining[first - 1], 59000);
    assert.equal(g.clock.remaining[other(first) - 1], 60000);
  }
});
test("opening pass completes a turn without increment, rematch has a fresh pause", () => {
  let g = {
    ...initial(),
    clock: makeClock({ minutes: 1, increment: 3 }, null),
  };
  g = apply(g, 1, { action: "pass" }, 5000);
  for (const at of [99, 88, 77])
    g = apply(g, 2, { action: "move", at }, 100000);
  assert.equal(g.clock.since, 100000);
  assert.deepEqual(g.clock.remaining, [60000, 60000]);
  g = apply(g, 2, { action: "restart" }, 100004);
  g = apply(g, 1, { action: "restart" }, 100010);
  assert.equal(g.clock.since, null);
  assert.equal(expired(g, 400000), null);
});
test("gift always credits opponent, preserves turn and charges only elapsed time", () => {
  let g = timed();
  g = apply(g, 1, { action: "gift" }, 5000);
  assert.deepEqual(g.clock.remaining, [56000, 75000]);
  g = apply(g, 2, { action: "gift" }, 6000);
  assert.deepEqual(g.clock.remaining, [70000, 75000]);
  assert.equal(g.turn, 1);
  assert.equal(g.steps, 0);
  assert.equal(g.number, 3);
  assert.equal(timeLeft(g, 1, 7000), 69000);
  assert.equal(apply(g, 2, { action: "gift" }, 76000).reason, "timeout");
  assert.throws(() => apply(initial(), 1, { action: "gift" }));
  assert.throws(() => apply({ ...g, outcome: 1 }, 2, { action: "gift" }));
});
test("snow appears in December and January using local date boundaries", () => {
  for (const year of [2026, 2027, 2028]) {
    assert.equal(isSnowSeason(new Date(year, 10, 30, 23, 59, 59, 999)), false);
    assert.equal(isSnowSeason(new Date(year, 11, 1)), true);
    assert.equal(
      isSnowSeason(new Date(year + 1, 0, 31, 23, 59, 59, 999)),
      true,
    );
    assert.equal(isSnowSeason(new Date(year + 1, 1, 1)), false);
    for (let i = 1; i <= 10; i++)
      assert.equal(isSnowSeason(new Date(year, i, 15)), false);
  }
});
test("older rooms count their last result once and show fractional points", () => {
  const legacy = initial();
  delete legacy.score;
  assert.deepEqual(seriesScore(legacy), [0, 0]);
  legacy.outcome = 2;
  const fresh = rematch(legacy);
  assert.deepEqual(fresh.score, [0, 1]);
  const draw = pass(pass(fresh));
  assert.deepEqual(draw.score, [0.5, 1.5]);
  assert.deepEqual(rematch(draw).score, draw.score);
  assert.deepEqual([0, 5, 11, 1.5, 0.5, 100].map(scoreText), [
    "00",
    "05",
    "11",
    "1.5",
    "0.5",
    "100",
  ]);
});
const undo = (g) => apply(g, g.turn, { action: "undo" });
test("undo only removes one or two steps of the current unfinished turn", () => {
  for (const first of [1, 2]) {
    const start = initial(1, first);
    const [a, b, c] = first === 1 ? [0, 11, 22] : [99, 88, 77];
    assert.throws(() => undo(start));
    const one = move(start, a),
      two = move(one, b);
    assert.deepEqual(undo(two), one);
    assert.deepEqual(undo(undo(two)), start);
    assert.throws(() => apply(two, other(first), { action: "undo" }));
    const full = move(two, c);
    assert.throws(() => undo(full));
    assert.throws(() => apply(full, first, { action: "undo" }));
    const reply = move(full, first === 1 ? 99 : 0);
    assert.deepEqual(undo(reply), full);
    assert.throws(() => undo(apply(one, first, { action: "resign" })));
  }
});
test("undo restores captured cells, legal chains and the previous pass", () => {
  let g = initial();
  g.board[0] = 1;
  g.board[11] = 2;
  g.board[22] = -1;
  g.board[99] = 2;
  const capture = move(g, 11);
  assert.equal(capture.board[11], -1);
  assert.ok(legal(capture).has(33));
  const restored = undo(undo(move(capture, 33)));
  assert.deepEqual(restored, g);
  assert.ok(!legal(restored).has(33));
  g.board[99] = 0;
  assert.throws(() => undo(move(g, 11)));
  const passed = pass(initial());
  const back = undo(undo(move(move(passed, 99), 88)));
  assert.deepEqual(back, passed);
  assert.equal(pass(back).outcome, "draw");
});
test("undo preserves gifts and elapsed time, never pays a bonus or beats timeout", () => {
  let g = {
    ...initial(),
    clock: makeClock({ minutes: 1, increment: 3 }, null),
  };
  for (const at of [0, 11, 22, 99, 88, 77])
    g = apply(g, g.turn, { action: "move", at }, 1000);
  const original = g;
  g = apply(g, 1, { action: "move", at: 33 }, 2000);
  g = apply(g, 1, { action: "move", at: 44 }, 3000);
  g = apply(g, 2, { action: "gift" }, 4000);
  g = apply(g, 1, { action: "undo" }, 5000);
  assert.deepEqual(g.clock.remaining, [71000, 60000]);
  assert.deepEqual(g.moves, [33]);
  assert.equal(apply(g, 1, { action: "undo" }, 76000).reason, "timeout");
  g = apply(g, 1, { action: "undo" }, 6000);
  assert.deepEqual(g.clock.remaining, [70000, 60000]);
  assert.deepEqual(g.board, original.board);
  assert.equal(g.passed, false);
  for (const at of [33, 44, 55]) g = apply(g, 1, { action: "move", at }, 7000);
  assert.deepEqual(g.clock.remaining, [72000, 60000]);
  assert.equal(g.turn, 2);
});
