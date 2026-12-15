import { readFileSync } from "node:fs";
import { apply, coords, initial } from "../lib/game.ts";

const neighbors = Array.from({ length: 100 }, (_, cell) =>
  [-11, -10, -9, -1, 1, 9, 10, 11]
    .map((d) => cell + d)
    .filter(
      (next) =>
        next >= 0 && next < 100 && Math.abs((next % 10) - (cell % 10)) <= 1,
    ),
);

function captureDistance(board, side) {
  const enemy = 3 - side;
  const seen = new Uint8Array(100).fill(4);
  const levels = Array.from({ length: 4 }, () => []);
  for (let cell = 0; cell < 100; cell++) {
    if (board[cell] === side) {
      seen[cell] = 0;
      levels[0].push(cell);
    }
  }
  for (let dist = 0; dist <= 3; dist++) {
    for (const from of levels[dist]) {
      if (seen[from] !== dist) continue;
      for (const cell of neighbors[from]) {
        const mark = board[cell];
        if (mark === -enemy) continue;
        const cost = dist + Number(mark !== side && mark !== -side);
        if (cost >= seen[cell]) continue;
        if (mark === enemy) return cost;
        seen[cell] = cost;
        levels[cost].push(cell);
      }
    }
  }
  return null;
}

function protectedSign(board, side) {
  const reachable = new Set();
  for (let cell = 0; cell < 100; cell++) {
    if (board[cell] === 3 - side) reachable.add(cell);
  }
  if (!reachable.size) return null;
  for (const from of reachable) {
    for (const cell of neighbors[from]) {
      if (board[cell] !== -side) reachable.add(cell);
    }
  }
  const protectedCell = board.findIndex(
    (mark, cell) => mark === side && !reachable.has(cell),
  );
  return protectedCell < 0 ? null : coords(protectedCell);
}

function score(outcome, side) {
  return outcome === 3 ? 0.5 : Number(outcome === side);
}

function replay(row) {
  let game = initial();
  const actions = [...row.prefix, ...row.moves];
  const turns = [];
  let inTurn = null;
  let corner = null,
    center = null,
    firstCapture = null,
    firstGap3 = null,
    mutualFortress = null;
  for (let i = 0; i < actions.length; i++) {
    if (
      i === row.prefix.length &&
      (game.turn !== row.turn ||
        game.steps !== row.steps ||
        game.passed !== row.passed ||
        game.board.some((cell, j) => cell !== row.board[j]))
    ) {
      throw Error(`Start does not match its prefix in ${row.id}`);
    }
    const action = actions[i];
    const side = game.turn;
    if (!inTurn) {
      inTurn = {
        side,
        turn: game.number,
        actions: [],
        capture: false,
        index: i,
      };
      if (
        !firstGap3 &&
        i >= row.prefix.length &&
        !game.steps &&
        game.board.includes(3 - side) &&
        captureDistance(game.board, side) === 3
      )
        firstGap3 = inTurn;
    }
    const captured = action >= 0 && game.board[action] === 3 - side;
    const event = {
      side,
      turn: game.number,
      action: action < 0 ? "pass" : coords(action),
    };
    if (captured) {
      inTurn.capture = true;
      firstCapture ??= event;
    }
    if (game.number <= 12 && action >= 0) {
      if (action === 9 || action === 90) corner ??= event;
      const x = action % 10,
        y = Math.floor(action / 10);
      if (x >= 3 && x <= 6 && y >= 3 && y <= 6) center ??= event;
    }
    inTurn.actions.push((captured ? "×" : "") + event.action);
    game = apply(
      game,
      side,
      action === -1 ? { action: "pass" } : { action: "move", at: action },
      0,
    );
    if (game.turn !== side || game.outcome) {
      turns.push(inTurn);
      inTurn = null;
      if (
        row.outcome === 3 &&
        !mutualFortress &&
        game.board.includes(-1) &&
        game.board.includes(-2)
      ) {
        const x = protectedSign(game.board, 1);
        const o = x ? protectedSign(game.board, 2) : null;
        if (x && o)
          mutualFortress = { actions: i + 1, turn: game.number, x, o };
      }
    }
  }
  const outcome = game.outcome === "draw" ? 3 : game.outcome;
  if (outcome !== row.outcome)
    throw Error(`Outcome does not match the replay in ${row.id}`);
  return {
    ...row,
    turns,
    actions: actions.length,
    corner,
    center,
    firstCapture,
    firstGap3,
    mutualFortress,
  };
}

function outcomes(rows, sideFor) {
  const result = {
    games: rows.length,
    wins: 0,
    draws: 0,
    losses: 0,
    points: null,
  };
  for (const row of rows) {
    const point = score(row.outcome, sideFor(row));
    if (point === 1) result.wins++;
    else if (point === 0.5) result.draws++;
    else result.losses++;
  }
  if (rows.length)
    result.points = (result.wins + result.draws / 2) / rows.length;
  return result;
}

function bootstrap(values) {
  const mean = (a) => a.reduce((sum, x) => sum + x, 0) / a.length;
  if (!values.length) return null;
  let seed = 743583127;
  const draws = Array.from({ length: 4000 }, () => {
    let total = 0;
    for (let k = 0; k < values.length; k++) {
      seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
      total += values[Math.floor((seed / 2 ** 32) * values.length)];
    }
    return total / values.length;
  }).sort((a, b) => a - b);
  return {
    groups: values.length,
    difference: mean(values),
    interval95: [draws[100], draws[3899]],
  };
}

function arms(rows, comparisons) {
  const byGroup = Map.groupBy(rows, (row) => row.group);
  return {
    arms: Object.fromEntries(
      [...Map.groupBy(rows, (row) => row.arm)].map(([arm, set]) => [
        arm,
        outcomes(set, (row) => row.subject),
      ]),
    ),
    comparisons: comparisons.map(([a, b]) => {
      const differences = [];
      for (const group of byGroup.values()) {
        const arms = Map.groupBy(group, (row) => row.arm);
        if (
          arms.has(a) &&
          arms.has(b) &&
          arms.get(a).length === arms.get(b).length
        ) {
          differences.push(
            outcomes(arms.get(a), (row) => row.subject).points -
              outcomes(arms.get(b), (row) => row.subject).points,
          );
        }
      }
      return { a, b, ...bootstrap(differences) };
    }),
  };
}

function short(row) {
  return {
    id: row.id,
    outcome: row.outcome,
    actions: row.actions,
    corner: row.corner,
    center: row.center,
    firstCapture: row.firstCapture,
    mutualFortress: row.mutualFortress,
    turns: row.turns
      .slice(0, 12)
      .map((t) => `${t.side === 1 ? "X" : "O"} ${t.actions.join(" ")}`),
  };
}

function observations(rows) {
  return {
    x: outcomes(rows, () => 1),
    firstCorner: outcomes(
      rows.filter((row) => row.corner),
      (row) => row.corner.side,
    ),
    firstCenter: outcomes(
      rows.filter((row) => row.center),
      (row) => row.center.side,
    ),
    firstCapture: outcomes(
      rows.filter((row) => row.firstCapture),
      (row) => row.firstCapture.side,
    ),
    firstGap3Capture: outcomes(
      rows.filter((row) => row.firstGap3?.capture),
      (row) => row.firstGap3.side,
    ),
    firstGap3Other: outcomes(
      rows.filter((row) => row.firstGap3 && !row.firstGap3.capture),
      (row) => row.firstGap3.side,
    ),
    fortressDraws: rows.filter((row) => row.mutualFortress).length,
  };
}

function firstReply(row) {
  return row.turns.find((t) => t.index >= row.prefix.length);
}

function responseStats(rows) {
  return Object.fromEntries(
    [...Map.groupBy(rows, (row) => row.arm)].map(([arm, set]) => {
      const counts = set.map(
        (row) =>
          firstReply(row).actions.filter((action) => action.startsWith("×"))
            .length,
      );
      return [
        arm,
        {
          games: counts.length,
          capturedAtLeastOne: counts.filter((x) => x > 0).length,
          capturedAtLeastTwo: counts.filter((x) => x > 1).length,
          averageCaptures: counts.reduce((a, b) => a + b, 0) / counts.length,
        },
      ];
    }),
  );
}

function gapExample(rows) {
  for (const [group, items] of Map.groupBy(rows, (row) => row.group)) {
    const take = items.find((row) => row.arm === "capture");
    const grow = items.find((row) => row.arm === "grow");
    if (
      !take ||
      !grow ||
      take.outcome !== take.subject ||
      grow.outcome === grow.subject ||
      grow.outcome === 3
    )
      continue;
    const relevant = items.map((row) => ({
      id: row.id,
      arm: row.arm,
      outcome: row.outcome,
      forced: row.turns.findLast((turn) => turn.index < row.prefix.length)
        .actions,
      reply: firstReply(row).actions,
    }));
    return { group, subject: take.subject, alternatives: relevant };
  }
  return null;
}

const rows = readFileSync(process.argv[2], "utf8")
  .replace(/^\uFEFF/, "")
  .trim()
  .split(/\r?\n/)
  .filter(Boolean)
  .map((line) => replay(JSON.parse(line)));
const empty = rows.filter((row) => row.family === "empty");
const variedEmpty = empty.filter((row) => row.explore_decisions > 0);
const natural = rows.filter((row) => row.family === "natural");
const cornerCenter = rows.filter((row) => row.family === "opening_route");
const gap = rows.filter((row) => row.family === "gap3");
const interestingDraw =
  variedEmpty.find((row) => row.mutualFortress) ??
  natural.find((row) => row.mutualFortress);
console.log(
  JSON.stringify(
    {
      games: rows.length,
      families: Object.fromEntries(
        [...Map.groupBy(rows, (row) => row.family)].map(([key, set]) => [
          key,
          outcomes(set, () => 1),
        ]),
      ),
      deterministicEmpty: empty
        .filter((row) => !row.explore_decisions)
        .map(short),
      variedEmpty: {
        ...observations(variedEmpty),
        uniqueGames: new Set(variedEmpty.map((row) => row.moves.join(",")))
          .size,
        uniqueStartsSixActions: new Set(
          variedEmpty.map((row) => row.moves.slice(0, 6).join(",")),
        ).size,
      },
      natural: observations(natural),
      cornerCenter: arms(cornerCenter, [["corner", "center"]]),
      gap: {
        ...arms(gap, [
          ["capture", "grow"],
          ["capture", "hold"],
          ["grow", "hold"],
        ]),
        replies: responseStats(gap),
        example: gapExample(gap),
      },
      exampleFortressDraw: interestingDraw ? short(interestingDraw) : null,
    },
    null,
    2,
  ),
);
