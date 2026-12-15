import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { apply, initial, legal } from "../lib/game.ts";

const [mode, out, ...replays] = process.argv.slice(2);
const phases = ["early", "contact", "late"];
const tactics = ["forced_win", "defense", "fortress"];
const neighbors = Array.from({ length: 100 }, (_, i) =>
  [-11, -10, -9, -1, 1, 9, 10, 11]
    .map((d) => i + d)
    .filter((j) => j >= 0 && j < 100 && Math.abs((i % 10) - (j % 10)) <= 1),
);
let seed = 529881317;
const random = () =>
  (seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 2 ** 32;
const pick = (a) => a[Math.floor(random() * a.length)];

function shuffle(a) {
  for (let i = a.length - 1; i > 0; --i) {
    const j = Math.floor(random() * (i + 1));
    [a[i], a[j]] = [a[j], a[i]];
  }
  return a;
}

function play(game, at) {
  return apply(
    game,
    game.turn,
    at < 0 ? { action: "pass" } : { action: "move", at },
    0,
  );
}

function key(g) {
  let a = "",
    b = "";
  for (let i = 0; i < 100; i++) {
    const mark = g.board[g.turn === 1 ? i : 99 - i];
    const transposed = (i % 10) * 10 + Math.floor(i / 10);
    const mirror = g.board[g.turn === 1 ? transposed : 99 - transposed];
    const normalize = (cell) =>
      cell
        ? String(2 + Math.sign(cell) * (Math.abs(cell) === g.turn ? 1 : 2))
        : "2";
    a += normalize(mark);
    b += normalize(mirror);
  }
  return `${a < b ? a : b}/${g.steps}/${+g.passed}`;
}

function positions(row) {
  const phase = Object.fromEntries(phases.map((name) => [name, []]));
  const curated = Object.fromEntries(tactics.map((name) => [name, []]));
  let game = initial();
  const scripted = row.family !== "natural";
  const actions = [...row.prefix, ...row.moves];
  for (let i = 0; i < actions.length; i++) {
    if (i >= (scripted ? row.prefix.length : 12) && (scripted || !game.steps)) {
      let occupied = 0;
      const alive = [0, 0, 0];
      for (const mark of game.board) {
        if (mark) occupied++;
        if (mark > 0) alive[mark]++;
      }
      const side = game.turn,
        enemy = 3 - side;
      if (alive[side] && alive[enemy] && legal(game).size >= 2) {
        if (!scripted && occupied >= 16) {
          phase[
            occupied < 30 ? "early" : occupied < 60 ? "contact" : "late"
          ].push(game);
        } else if (scripted) {
          if (
            alive[enemy] <= 3 - game.steps &&
            canWin(game, side, alive[enemy])
          )
            curated.forced_win.push(game);
          if (
            alive[side] <= 3 &&
            [...legal(game, enemy)].some((at) => game.board[at] === side)
          )
            curated.defense.push(game);
          if (
            row.outcome === 3 &&
            occupied >= 55 &&
            game.board.includes(-1) &&
            game.board.includes(-2) &&
            hasProtected(game.board, 1) &&
            hasProtected(game.board, 2)
          )
            curated.fortress.push(game);
        }
      }
    }
    game = play(game, actions[i]);
  }
  if ((game.outcome === "draw" ? 3 : game.outcome) !== row.outcome)
    throw Error(`Invalid replay ${row.id}`);
  return scripted ? curated : phase;
}

function canWin(g, side, enemyLive) {
  if (g.outcome) return g.outcome === side;
  const remaining = 3 - g.steps;
  if (g.turn !== side || enemyLive > remaining) return false;
  for (const at of legal(g)) {
    const capture = g.board[at] === 3 - side;
    if (enemyLive === remaining && !capture) continue;
    if (canWin(play(g, at), side, enemyLive - Number(capture))) return true;
  }
  return false;
}

function hasProtected(board, side) {
  const seeds = new Set();
  for (let i = 0; i < 100; i++) if (board[i] === 3 - side) seeds.add(i);
  if (!seeds.size) return false;
  for (const i of seeds)
    for (const j of neighbors[i]) if (board[j] !== -side) seeds.add(j);
  return board.some((mark, i) => mark === side && !seeds.has(i));
}

function generate() {
  const candidates = [];
  for (const [file, path] of replays.entries()) {
    const rows = readFileSync(path, "utf8")
      .trim()
      .split(/\r?\n/)
      .map(JSON.parse);
    const normal = rows.filter((row) => row.family === "natural");
    const curated = shuffle(
      rows.filter(
        (row) => row.family === "gap3" || row.family === "opening_route",
      ),
    ).slice(0, 620);
    for (const row of [...normal, ...curated]) {
      const normal = row.family === "natural";
      const pool = normal ? (random() < 0.4 ? "match" : "audit") : "curated";
      const source = `${file}/${row.family}/${row.group ?? row.id}`;
      for (const [family, options] of Object.entries(positions(row))) {
        if (!options.length) continue;
        const chosen = pick(options);
        candidates.push({
          id: `p${candidates.length}`,
          family,
          pool,
          source,
          key: key(chosen),
          turn: chosen.turn,
          steps: chosen.steps,
          passed: chosen.passed,
          board: chosen.board,
        });
      }
    }
  }
  saveRows("candidates.tsv", candidates);
  writeFileSync(join(out, "candidates.json"), JSON.stringify(candidates));
  console.log(
    JSON.stringify(
      Object.fromEntries(
        [...Map.groupBy(candidates, (p) => `${p.pool}/${p.family}`)].map(
          ([family, rows]) => [family, rows.length],
        ),
      ),
    ),
  );
}

function saveRows(name, rows) {
  writeFileSync(
    join(out, name),
    rows
      .map((p) =>
        [p.id, p.family, p.turn, p.steps, +p.passed, ...p.board].join("\t"),
      )
      .join("\n") + "\n",
  );
}

function select() {
  const candidates = JSON.parse(
    readFileSync(join(out, "candidates.json"), "utf8"),
  );
  const hits = new Set(
    readFileSync(join(out, "training-hits.txt"), "utf8").trim().split(/\s+/),
  );
  const selectedKeys = new Set();
  const selectedSources = new Set();
  const result = { match: [], audit: [] };
  const targets = {
    match: [43, 43, 42],
    audit: [100, 100, 100],
    curated: [80, 80, 40],
  };
  for (const [pool, quotas] of Object.entries(targets)) {
    const output = pool === "match" ? result.match : result.audit;
    const families = pool === "curated" ? tactics : phases;
    // Fill the rarest stratum first to avoid using its trajectories elsewhere.
    const sets = families
      .map((family, i) => ({
        family,
        quota: quotas[i],
        rows: shuffle(
          candidates.filter(
            (p) => p.pool === pool && p.family === family && !hits.has(p.id),
          ),
        ),
      }))
      .sort((a, b) => a.rows.length / a.quota - b.rows.length / b.quota);
    for (const { family, quota, rows } of sets) {
      let count = 0;
      for (const row of rows) {
        if (selectedKeys.has(row.key) || selectedSources.has(row.source))
          continue;
        output.push(row);
        selectedKeys.add(row.key);
        selectedSources.add(row.source);
        if (++count === quota) break;
      }
      console.log(`${pool}/${family}: kept ${count} of ${quota}`);
    }
  }
  if (result.match.length !== 128 || result.audit.length < 350)
    throw Error("Insufficient disjoint positions");
  saveRows("match-starts.tsv", result.match);
  saveRows("audit-starts.tsv", result.audit);
  writeFileSync(
    join(out, "input-sources.json"),
    JSON.stringify(result, null, 2),
  );
}

if (mode === "generate") generate();
else if (mode === "select") select();
else
  throw Error(
    "Usage: reply-pilot-starts.mjs generate|select output-directory [replays.jsonl ...]",
  );
