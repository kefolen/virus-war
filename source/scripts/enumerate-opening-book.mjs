import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdir, readFile, writeFile } from "node:fs/promises";
import { join, resolve } from "node:path";
import { parseArgs } from "node:util";
import { HeadlessGame, PASS } from "../lib/headless.mjs";

const { values } = parseArgs({
  options: {
    out: { type: "string", default: "runs/opening-book-20261214/enum" },
    depth: { type: "string", default: "3" },
  },
});
const depth = Number(values.depth);
if (![2, 3].includes(depth)) throw Error("Use --depth 2 or --depth 3");
const out = resolve(values.out);
await mkdir(out, { recursive: true });

const bytes = await readFile(
  new URL("../../.local/bin/virus-war.wasm", import.meta.url),
);
const engine = await WebAssembly.compile(bytes);
const game = new HeadlessGame(engine);
const transposeCell = (cell) =>
  cell === PASS ? PASS : 10 * (cell % 10) + Math.floor(cell / 10);
const transposeBoard = (board) => board.map((_, i) => board[transposeCell(i)]);
const names = ["root", "one-turn", "two-turn", "three-turn"];
const idAt = (ply, i) => `p${ply}-${String(i).padStart(5, "0")}`;

function key({ board, turn, steps, passed, outcome }) {
  return `${board.map((cell) => cell + 2).join("")}/${turn}/${steps}/${Number(passed)}/${outcome}`;
}

function canonicalize(position) {
  const direct = key(position);
  const flipped = { ...position, board: transposeBoard(position.board) };
  const mirrored = key(flipped);
  return mirrored < direct
    ? { key: mirrored, position: flipped, transpose: true, symmetric: false }
    : {
        key: direct,
        position,
        transpose: false,
        symmetric: mirrored === direct,
      };
}

function readEngine(board) {
  return {
    board,
    turn: game.turn,
    steps: game.steps,
    passed: game.passed,
    outcome: game.outcome,
  };
}

function turnChildren(position) {
  const actor = position.turn;
  const seen = new Set();
  const children = [];

  function visit(current, actions) {
    const identity = key(current);
    if (seen.has(identity)) return;
    seen.add(identity);
    if (current.outcome || current.turn !== actor) {
      children.push({ position: current, actions });
      return;
    }

    game.reset(current);
    const legal = Array.from(game.legalMoves.subarray(0, game.legalCount));
    if (current.steps === 0) legal.push(PASS);
    for (const action of legal) {
      game.reset(current);
      game.play(action);
      const board = current.board.slice();
      if (action !== PASS) board[action] = game.cellAt(action);
      visit(readEngine(board), [...actions, action]);
    }
  }

  visit(position, []);
  return children;
}

function nextLayer(parents, ply) {
  const byState = new Map();
  let edgeCount = 0;
  for (const parent of parents) {
    if (parent.outcome) continue;
    for (const { position, actions } of turnChildren(parent)) {
      const normalized = canonicalize(position);
      let entry = byState.get(normalized.key);
      if (!entry) {
        entry = {
          ply,
          ...normalized.position,
          standard: false,
          parents: [],
          symmetric: normalized.symmetric,
        };
        byState.set(normalized.key, entry);
      }
      const standard = parent.standard && !actions.includes(PASS);
      // Keep a no-pass witness whenever one exists. Every legal parent remains indexed.
      if (!entry.history || (standard && !entry.standard)) {
        const history = [...parent.history, actions];
        entry.history = normalized.transpose
          ? history.map((turn) => turn.map(transposeCell))
          : history;
        entry.standard = standard;
      }
      entry.parents.push({
        id: parent.id,
        actions,
        transpose: normalized.transpose,
      });
      edgeCount++;
    }
  }
  const entries = [...byState.keys()].sort().map((positionKey, index) => {
    const { symmetric, ...entry } = byState.get(positionKey);
    return { node: { id: idAt(ply, index), ...entry }, symmetric };
  });
  const rows = entries.map(({ node }) => node);
  const stats = {
    ply,
    canonical: rows.length,
    distinct: entries.reduce((n, e) => n + (e.symmetric ? 1 : 2), 0),
    standard: rows.filter((r) => r.standard && !r.outcome).length,
    standardDistinct: entries.reduce(
      (n, e) =>
        n + (e.node.standard && !e.node.outcome ? (e.symmetric ? 1 : 2) : 0),
      0,
    ),
    terminal: rows.filter((r) => r.outcome).length,
    edges: edgeCount,
  };
  stats.withPass = stats.canonical - stats.standard - stats.terminal;
  return { rows, stats };
}

function verify(row, parents) {
  game.reset();
  assert.equal(row.history.length, row.ply);
  for (const actions of row.history) {
    assert.ok(!game.outcome && game.steps === 0);
    const actor = game.turn;
    for (const action of actions) {
      assert.ok(!game.outcome && game.turn === actor);
      game.play(action);
    }
    assert.ok(game.outcome || game.turn !== actor);
  }
  const state = readEngine(
    Array.from({ length: 100 }, (_, cell) => game.cellAt(cell)),
  );
  assert.equal(key(state), key(row), row.id);
  if (row.standard) assert.ok(!row.history.flat().includes(PASS));

  const edges = new Set();
  for (const { id, actions, transpose } of row.parents) {
    const parent = parents.get(id);
    assert.ok(parent && !parent.outcome);
    game.reset(parent);
    for (const action of actions) {
      assert.ok(!game.outcome && game.turn === parent.turn);
      game.play(action);
    }
    assert.ok(game.outcome || game.turn !== parent.turn);
    const child = readEngine(
      Array.from({ length: 100 }, (_, cell) => game.cellAt(cell)),
    );
    const normalized = canonicalize(child);
    assert.equal(normalized.key, key(row));
    assert.equal(normalized.transpose, transpose);
    const edge = `${id}/${transpose}`;
    assert.ok(!edges.has(edge));
    edges.add(edge);
  }
}

function tsv(rows) {
  return rows
    .map(
      (row) =>
        [
          row.id,
          `opening-${row.ply}/${row.standard ? "standard" : "pass"}`,
          row.turn,
          row.steps,
          Number(row.passed),
          ...row.board,
        ].join("\t") + "\n",
    )
    .join("");
}

game.reset();
const root = {
  id: idAt(0, 0),
  ply: 0,
  ...readEngine(Array(100).fill(0)),
  standard: true,
  history: [],
  parents: [],
};
await writeFile(join(out, "root.json"), JSON.stringify(root) + "\n");
const totals = [];
const terminal = [];
let previous = [root];
for (let ply = 1; ply <= depth; ply++) {
  const { rows, stats } = nextLayer(previous, ply);
  const parents = new Map(previous.map((parent) => [parent.id, parent]));
  for (const row of rows) verify(row, parents);
  const playable = rows.filter((row) => !row.outcome);
  terminal.push(...rows.filter((row) => row.outcome));
  await writeFile(
    join(out, `${names[ply]}.jsonl`),
    rows.map((row) => JSON.stringify(row) + "\n").join(""),
  );
  if (ply === 2) {
    await Promise.all([
      writeFile(join(out, "two-turn.tsv"), tsv(playable)),
      writeFile(
        join(out, "standard.tsv"),
        tsv(playable.filter((row) => row.standard)),
      ),
      writeFile(
        join(out, "pass-two-turn.tsv"),
        tsv(playable.filter((row) => !row.standard)),
      ),
    ]);
  }
  totals.push(stats);
  console.log(JSON.stringify(stats));
  previous = rows;
}
await writeFile(
  join(out, "terminal.jsonl"),
  terminal.map((row) => JSON.stringify(row) + "\n").join(""),
);
await writeFile(
  join(out, "counts.json"),
  JSON.stringify(
    {
      engineSha256: createHash("sha256").update(bytes).digest("hex"),
      symmetry:
        "diagonal transpose from A1 to J10 preserving actors and corners",
      witness:
        "A history starts on the empty board. Each edge uses the canonical parent coordinates and optionally transposes the action result.",
      layers: totals,
    },
    null,
    2,
  ) + "\n",
);
