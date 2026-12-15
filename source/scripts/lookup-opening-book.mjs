import { readFile } from "node:fs/promises";
import { HeadlessGame, PASS } from "../lib/headless.mjs";

const usage =
  'node source/scripts/lookup-opening-book.mjs <opening-book.json> ["A1 B2 C3 / J10 I9 H8"]\n' +
  "Без последовательности показывает первые ходы X. Разделяйте полные ходы косой чертой. Для пропуска пишите «пас».";
const percentages = new Intl.NumberFormat("ru-RU", {
  style: "percent",
  maximumFractionDigits: 1,
});
const gameCount = new Intl.PluralRules("ru-RU");
const percent = (value) => (value == null ? "—" : percentages.format(value));
const transpose = (cell) =>
  cell === PASS ? PASS : 10 * (cell % 10) + Math.floor(cell / 10);
const coordinate = (cell) =>
  cell === PASS
    ? "пас"
    : `${"ABCDEFGHIJ"[cell % 10]}${Math.floor(cell / 10) + 1}`;
const moveText = (actions, reflected = false) =>
  actions
    .map((cell) => coordinate(reflected ? transpose(cell) : cell))
    .join(" ");

function parseHistory(input, maxTurns) {
  if (!input.trim()) return [];
  const turns = input.split("/");
  if (turns.length > maxTurns)
    throw Error(`В книге есть позиции до ${maxTurns} полных ходов.`);
  return turns.map((turn, index) => {
    if (/^(пас|pass)$/iu.test(turn.trim())) return [PASS];
    const coordinates = turn.trim().split(/[\s,–—-]+/u);
    if (!coordinates[0] || coordinates.length > 3)
      throw Error(`Проверьте действия на ходе ${index + 1}.`);
    return coordinates.map((value) => {
      const parts = /^([A-J])([1-9]|10)$/i.exec(value);
      if (!parts)
        throw Error(`Неизвестная клетка «${value}» на ходе ${index + 1}.`);
      return (
        10 * (Number(parts[2]) - 1) + parts[1].toUpperCase().charCodeAt(0) - 65
      );
    });
  });
}

async function findPosition(book, history) {
  const engine = await WebAssembly.compile(
    await readFile(new URL("../../.local/bin/virus-war.wasm", import.meta.url)),
  );
  const game = new HeadlessGame(engine);
  for (const [index, actions] of history.entries()) {
    if (game.outcome)
      throw Error(`Партия уже завершилась перед ходом ${index + 1}.`);
    const actor = game.turn;
    for (const cell of actions) {
      if (game.outcome || actor !== game.turn)
        throw Error(
          `Лишнее действие ${coordinate(cell)} на ходе ${index + 1}.`,
        );
      try {
        game.play(cell);
      } catch {
        throw Error(
          `Недоступное действие ${coordinate(cell)} на ходе ${index + 1}.`,
        );
      }
    }
    if (!game.outcome && game.turn === actor)
      throw Error(`Ход ${index + 1} ещё продолжается.`);
  }

  const suffix = `/${game.turn}/${game.steps}/${Number(game.passed)}/${game.outcome}`;
  const stateKey = (reflected = false) =>
    Array.from(
      { length: 100 },
      (_, i) => game.cellAt(reflected ? transpose(i) : i) + 2,
    ).join("") + suffix;
  const direct = stateKey();
  const mirrored = stateKey(true);
  const reflected = mirrored < direct;
  const position = (book.positionIndex[reflected ? mirrored : direct] ?? [])
    .map((id) => book.positions[id])
    .find((node) => node.ply === history.length);
  if (!position) throw Error("Этой позиции нет в книге.");
  return { position, reflected };
}

function strength(regimen) {
  return Math.min(regimen.budgetMsA, regimen.budgetMsB);
}

function regimeOrder(book) {
  const ids = [...book.regimens]
    .sort((a, b) => strength(b) - strength(a))
    .map((regimen) => regimen.id);
  if (book.fastRollouts) ids.push(book.fastRollouts.regimen);
  return ids;
}

function regimeText(book, id) {
  if (id === book.fastRollouts?.regimen)
    return "Быстрое доигрывание — выбор полного хода лучевым поиском ширины 2 с оценкой подвижности и темпа.";
  const { a, b, budgetMsA, budgetMsB } = book.regimens.find(
    (regimen) => regimen.id === id,
  );
  return `Доигрывание на арене — ${a} / ${b}, лимиты ${budgetMsA} / ${budgetMsB} мс.`;
}

function tallyText(estimate) {
  if (!estimate) return "Доигрываний пока нет.";
  if (estimate.winner != null) {
    const result = { 1: "Победа X", 2: "Победа O", 3: "Ничья" }[
      estimate.winner
    ];
    return `${result} по правилам · ${percent(estimate.scoreX)} очков X.`;
  }
  const unit = {
    one: "партия",
    few: "партии",
    many: "партий",
    other: "партий",
  }[gameCount.select(estimate.games)];
  return `${percent(estimate.scoreX)} очков X · В–Н–П ${estimate.xWins}–${estimate.draws}–${estimate.oWins} · ${estimate.games} ${unit}`;
}

function showFirstMoves(book) {
  console.log("Первый ход крестиков");
  const ranking = book.firstMovesByRegimen[book.preferredRanking];
  if (!ranking?.length) {
    console.log("Сводных оценок первых ходов пока нет.");
    return;
  }
  console.log(regimeText(book, book.preferredRanking));
  console.log(
    "Худший и средний результат X по ответам O с расстановкой. В–Н–П и число партий приведены для худшего ответа.",
  );
  for (const move of ranking) {
    const reply = move.bestReplyO;
    const worst =
      move.worstScoreX == null
        ? "худший результат ещё неизвестен"
        : `худший ${percent(move.worstScoreX)}, средний ${percent(move.meanScoreX)}`;
    const response = reply
      ? ` · ответ ${moveText(reply.actions)} · ${tallyText(reply.estimate)}`
      : "";
    console.log(
      `${moveText(move.actions)} · ${move.ratedReplies}/${move.nonPassReplies} ответов · ${worst}${response}`,
    );
  }
}

function showMoves(book, position, reflected) {
  const moves = position.moves.map((edge) => ({
    ...edge,
    child: book.positions[edge.position],
  }));
  const observed = regimeOrder(book).filter((id) =>
    moves.some((move) => move.child.empirical?.[id]),
  );
  const arena = observed.filter((id) => id !== book.fastRollouts?.regimen);
  const regimens = arena.length ? arena.slice(0, 2) : [observed[0]];
  const crosses = position.toMove === 1;
  console.log(
    crosses
      ? "Ход крестиков · больше очков X лучше"
      : "Ход ноликов · меньше очков X лучше",
  );
  for (const [index, regimen] of regimens.entries()) {
    if (index) console.log();
    if (regimen) console.log(regimeText(book, regimen));
    const rated = moves
      .map((move) => ({
        ...move,
        estimate: move.child.exact ?? move.child.empirical?.[regimen],
      }))
      .filter((move) => move.estimate);
    rated.sort(
      (a, b) =>
        (b.estimate.scoreX - a.estimate.scoreX) * (crosses ? 1 : -1) ||
        Number(a.actions[0] === PASS) - Number(b.actions[0] === PASS),
    );
    if (!rated.length) {
      console.log(
        `В книге есть ${moves.length} вариантов. Доигрываний пока нет.`,
      );
      continue;
    }
    const shown = position.ply === 1 ? rated.length : Math.min(rated.length, 8);
    console.log(
      `С оценкой ${rated.length} из ${moves.length} вариантов. Показано ${shown}.`,
    );
    for (const move of rated.slice(0, shown)) {
      console.log(
        `${moveText(move.actions, reflected)} · ${tallyText(move.estimate)}`,
      );
    }
  }
}

function showOutcomes(book, position) {
  if (position.exact) {
    console.log(tallyText(position.exact));
    return;
  }
  const regimens = regimeOrder(book).filter((id) => position.empirical?.[id]);
  if (!regimens.length) console.log("Доигрываний для этой позиции пока нет.");
  for (const id of regimens) {
    console.log(regimeText(book, id));
    console.log(tallyText(position.empirical[id]));
  }
}

async function main() {
  const [filename, ...tokens] = process.argv.slice(2);
  if (!filename || filename === "--help") {
    console.log(usage);
    return;
  }
  const book = JSON.parse(await readFile(filename, "utf8"));
  if (book.schemaVersion !== 1 || !book.positionIndex || !book.positions)
    throw Error("Этот формат книги не поддерживается.");
  const horizon = book.coverage.layers.at(-1).ply;
  const history = parseHistory(tokens.join(" "), horizon);
  const { position, reflected } = await findPosition(book, history);
  if (!history.length) showFirstMoves(book);
  else if (position.exact || position.ply === horizon)
    showOutcomes(book, position);
  else showMoves(book, position, reflected);
}

try {
  await main();
} catch (error) {
  console.error(error.message);
  process.exitCode = 1;
}
