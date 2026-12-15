import { parseArgs } from "node:util";

import { apply, initial, legal, other } from "../lib/game.ts";

const PASS = -1;
const neighbors = Array.from({ length: 100 }, (_, cell) => {
  const x = cell % 10,
    y = Math.floor(cell / 10);
  const result = [];
  for (let dy = -1; dy <= 1; dy++)
    for (let dx = -1; dx <= 1; dx++) {
      if (
        (dx || dy) &&
        x + dx >= 0 &&
        x + dx < 10 &&
        y + dy >= 0 &&
        y + dy < 10
      ) {
        result.push(cell + dx + 10 * dy);
      }
    }
  return result;
});

function random(seed) {
  let state = seed >>> 0;
  return () =>
    (state = (Math.imul(state, 1664525) + 1013904223) >>> 0) / 0x100000000;
}

function pick(candidates, rng) {
  return candidates[Math.floor(rng() * candidates.length)];
}

function play(position, action) {
  const command =
    action === PASS ? { action: "pass" } : { action: "move", at: action };
  return apply(position, position.turn, command, 0);
}

function emit(position, prefix, metadata) {
  if (position.outcome) throw new Error(`Terminal position in ${metadata.id}`);
  const { board, turn, steps, passed } = position;
  process.stdout.write(
    JSON.stringify({ board, turn, steps, passed, prefix, ...metadata }) + "\n",
  );
}

function naturalStart(turns, rng, favorCapture) {
  const prefix = [];
  let position = initial();
  for (let turn = 0; turn < turns; turn++) {
    const side = position.turn;
    do {
      const actions = [...legal(position)];
      const captures = actions.filter(
        (action) => position.board[action] === other(side),
      );
      const pool = favorCapture && captures.length ? captures : actions;
      const action = pool.length ? pick(pool, rng) : PASS;
      const after = play(position, action);
      if (after.outcome) return null;
      position = after;
      prefix.push(action);
    } while (position.turn === side);
  }
  return { position, prefix };
}

function finishLocalPlan(prefix, include, rng) {
  const cells = new Set(prefix);
  while (cells.size < 12) {
    const candidates = new Set();
    for (const cell of cells)
      for (const next of neighbors[cell]) {
        if (!cells.has(next) && include(next % 10, Math.floor(next / 10)))
          candidates.add(next);
      }
    if (!candidates.size) throw new Error("No room for an opening plan");
    cells.add(pick([...candidates], rng));
  }
  return [...cells];
}

function transformed(cell, side, transpose) {
  const local = transpose ? (cell % 10) * 10 + Math.floor(cell / 10) : cell;
  return side === 1 ? local : 99 - local;
}

function interleave(subject, subjectPlan, enemyPlan, transpose) {
  let position = initial();
  const prefix = [];
  for (let block = 0; block < 12; block += 3)
    for (const side of [1, 2]) {
      const plan = side === subject ? subjectPlan : enemyPlan;
      for (let index = block; index < block + 3; index++) {
        if (position.turn !== side)
          throw new Error("Opening changed turn unexpectedly");
        const action = transformed(plan[index], side, transpose);
        position = play(position, action);
        prefix.push(action);
      }
    }
  return { position, prefix };
}

function pathToCapture(position) {
  const { board, turn } = position;
  const enemy = other(turn),
    distance = new Uint8Array(100).fill(255);
  const previous = new Int8Array(100).fill(-1);
  // Own stones and captured chains cost no action. Empty cells and enemy stones cost one.
  const levels = [[], [], [], []];
  for (let cell = 0; cell < 100; cell++)
    if (board[cell] === turn) {
      distance[cell] = 0;
      levels[0].push(cell);
    }
  for (let cost = 0; cost <= 3; cost++)
    for (const cell of levels[cost]) {
      if (distance[cell] !== cost) continue;
      if (board[cell] === enemy) {
        const actions = [];
        for (let next = cell; previous[next] !== -1; next = previous[next]) {
          if (board[next] === 0 || board[next] === enemy) actions.push(next);
        }
        return actions.reverse();
      }
      for (const next of neighbors[cell]) {
        const value = board[next];
        if (value === -enemy) continue;
        const added = cost + (value === 0 || value === enemy ? 1 : 0);
        if (added > 3 || added >= distance[next]) continue;
        distance[next] = added;
        previous[next] = cell;
        levels[added].push(next);
      }
    }
  return [];
}

function mobility(position, side) {
  let score = 0;
  for (const cell of legal(position, side))
    score += position.board[cell] ? 1.2 : 1;
  return score;
}

function bestGrowth(position, rng, eligible = () => true) {
  const side = position.turn;
  const candidates = [];
  let best = -Infinity;
  for (const action of legal(position)) {
    if (position.board[action] !== 0) continue;
    const after = play(position, action);
    if (!eligible(after)) continue;
    const score = mobility(after, side) - mobility(after, other(side));
    if (score > best) {
      candidates.length = 0;
      best = score;
    }
    if (score === best) candidates.push({ after, action });
  }
  return candidates.length ? pick(candidates, rng) : null;
}

function gapAlternatives(position, rng) {
  if (!position.board.includes(1) || !position.board.includes(2)) return null;
  const subject = position.turn;
  const capture = pathToCapture(position);
  if (capture.length !== 3) return null;
  const approached = play(play(position, capture[0]), capture[1]);
  const taken = play(approached, capture[2]);
  if (taken.outcome || taken.turn === subject) return null;
  const grown = bestGrowth(approached, rng);
  if (!grown || grown.after.turn === subject) return null;
  const hold = [];
  let held = position;
  for (let step = 0; step < 3; step++) {
    if (held.turn !== subject) return null;
    const chosen = bestGrowth(held, rng, (after) => {
      const path = pathToCapture({ ...after, turn: subject });
      return !path.length || path.length >= 3;
    });
    if (!chosen) return null;
    held = chosen.after;
    hold.push(chosen.action);
  }
  return {
    capture: { position: taken, actions: capture },
    grow: {
      position: grown.after,
      actions: [...capture.slice(0, 2), grown.action],
    },
    hold: { position: held, actions: hold },
  };
}

const { values } = parseArgs({
  options: {
    seed: { type: "string", default: "38129" },
    empty: { type: "string", default: "96" },
    natural: { type: "string", default: "384" },
    "opening-groups": { type: "string", default: "64" },
    "gap-groups": { type: "string", default: "96" },
  },
});
for (const [key, value] of Object.entries(values)) {
  if (!/^\d+$/.test(value) || !Number.isSafeInteger(Number(value)))
    throw new Error(`Invalid --${key}`);
}
if (Number(values.seed) > 0xffffffff) throw new Error("--seed must fit uint32");
const rng = random(Number(values.seed));
const seed = () => Math.floor(rng() * 0x100000000);

emit(initial(), [], {
  id: "empty-exact",
  family: "empty",
  arm: "deterministic",
  seed: seed(),
  explore_decisions: 0,
});
for (let index = 0; index < Number(values.empty); index++) {
  emit(initial(), [], {
    id: `empty-${index}`,
    family: "empty",
    arm: "near-tie",
    seed: seed(),
    explore_decisions: 12,
  });
}

for (let index = 0; index < Number(values.natural); index++) {
  const turns = 4 + (index % 7),
    capturePriority = index % 2 === 0;
  let start;
  for (let attempt = 0; !start && attempt < 100; attempt++)
    start = naturalStart(turns, rng, capturePriority);
  if (!start) throw new Error(`Could not construct natural opening ${index}`);
  const group = `natural-${index}`;
  emit(start.position, start.prefix, {
    id: group,
    family: "natural",
    group,
    arm: capturePriority ? "capture-priority" : "uniform",
    opening_turns: turns,
    seed: seed(),
    explore_decisions: 0,
  });
}

const cornerPath = Array.from({ length: 10 }, (_, i) => i);
const middlePath = [0, 11, 22, 33, 44, 54];
for (let index = 0; index < Number(values["opening-groups"]); index++) {
  const corner = finishLocalPlan(cornerPath, (x, y) => x <= 7 && y <= 1, rng);
  const center = finishLocalPlan(
    middlePath,
    (x, y) => x >= 2 && x <= 5 && y >= 2 && y <= 5,
    rng,
  );
  const enemyPlan = finishLocalPlan([0], (x, y) => x <= 3 && y <= 3, rng);
  const transpose = index % 2 === 1;
  const group = `opening-${index}`;
  const pairedSeed = seed();
  for (const subject of [1, 2])
    for (const [arm, plan] of Object.entries({ corner, center })) {
      const { position, prefix } = interleave(
        subject,
        plan,
        enemyPlan,
        transpose,
      );
      emit(position, prefix, {
        id: `${group}-${subject}-${arm}`,
        family: "opening_route",
        group,
        arm,
        subject,
        target_corner: transformed(9, subject, transpose),
        opening_turns: 8,
        reflected: transpose,
        seed: pairedSeed,
        explore_decisions: 0,
      });
    }
}

const seen = new Set();
let gapGroups = 0;
for (
  let attempt = 0;
  gapGroups < Number(values["gap-groups"]) && attempt < 5000;
  attempt++
) {
  const turns = 5 + (attempt % 9);
  const start = naturalStart(turns, rng, attempt % 2 === 0);
  if (!start || start.position.passed) continue;
  const { position, prefix } = start;
  const key = `${position.turn}:${position.board.join(",")}`;
  if (seen.has(key)) continue;
  const alternatives = gapAlternatives(position, rng);
  if (!alternatives) continue;
  seen.add(key);
  const group = `gap3-${gapGroups++}`;
  const pairedSeed = seed();
  for (const [arm, variant] of Object.entries(alternatives))
    emit(variant.position, [...prefix, ...variant.actions], {
      id: `${group}-${arm}`,
      family: "gap3",
      group,
      arm,
      subject: position.turn,
      gap: 3,
      opening_turns: turns,
      intervention: variant.actions,
      seed: pairedSeed,
      explore_decisions: 0,
    });
}
