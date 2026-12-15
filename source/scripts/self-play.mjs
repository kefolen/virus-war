import { readFile } from "node:fs/promises";
import { performance } from "node:perf_hooks";
import { parseArgs } from "node:util";
import {
  isMainThread,
  parentPort,
  Worker,
  workerData,
} from "node:worker_threads";

const usage = `node source/scripts/self-play.mjs [--games 10000] [--workers 1] [--seed 42] [--policy random|capture]

random   выбирает клетку равномерно
capture  выбирает захват, если он возможен, иначе ставит знак
Обе политики пропускают ход, если доступных клеток нет.`;

function runBatch({ module, start, end, seed, policy }) {
  const engine = new WebAssembly.Instance(module).exports;
  engine.run_batch(start, end - start, seed, Number(policy === "capture"));
  const [xWins, oWins, draws, actions, passes] = Array.from(
    new BigUint64Array(engine.memory.buffer, engine.stats(), 5),
    Number,
  );
  return { xWins, oWins, draws, actions, passes };
}

function runWorker(task) {
  return new Promise((done, fail) => {
    const worker = new Worker(new URL(import.meta.url), { workerData: task });
    worker.once("message", done);
    worker.once("error", fail);
    worker.once("exit", (code) => {
      if (code !== 0)
        fail(new Error(`Рабочий поток завершился с кодом ${code}`));
    });
  });
}

function integer(value, name, min, max = Number.MAX_SAFE_INTEGER) {
  const parsed = Number(value);
  if (
    !/^\d+$/.test(value) ||
    !Number.isSafeInteger(parsed) ||
    parsed < min ||
    parsed > max
  ) {
    throw new Error(`--${name} должно быть целым числом от ${min} до ${max}`);
  }
  return parsed;
}

async function main() {
  const { values } = parseArgs({
    options: {
      games: { type: "string", default: "10000" },
      workers: { type: "string", default: "1" },
      seed: { type: "string", default: "42" },
      policy: { type: "string", default: "random" },
      help: { type: "boolean", short: "h" },
    },
  });
  if (values.help) {
    console.log(usage);
    return;
  }
  const games = integer(values.games, "games", 1, 0xffffffff);
  const workers = Math.min(games, integer(values.workers, "workers", 1));
  const seed = integer(values.seed, "seed", 0, 0xffffffff);
  const policy = values.policy;
  if (policy !== "random" && policy !== "capture")
    throw new Error("--policy принимает random или capture");

  const started = performance.now();
  const module = await WebAssembly.compile(
    await readFile(new URL("../../.local/bin/virus-war.wasm", import.meta.url)),
  );
  const summaries =
    workers === 1
      ? [runBatch({ module, start: 0, end: games, seed, policy })]
      : await Promise.all(
          Array.from({ length: workers }, (_, i) =>
            runWorker({
              module,
              start: Math.floor(i * (games / workers)),
              end:
                i === workers - 1
                  ? games
                  : Math.floor((i + 1) * (games / workers)),
              seed,
              policy,
            }),
          ),
        );
  const seconds = (performance.now() - started) / 1000;
  const counts = { xWins: 0, oWins: 0, draws: 0, actions: 0, passes: 0 };
  for (const summary of summaries) {
    for (const key of Object.keys(counts)) counts[key] += summary[key];
  }
  console.log(
    JSON.stringify(
      {
        games,
        workers,
        seed,
        policy,
        ...counts,
        seconds: Number(seconds.toFixed(3)),
        gamesPerSecond: Math.round(games / seconds),
        actionsPerSecond: Math.round(counts.actions / seconds),
      },
      null,
      2,
    ),
  );
}

if (isMainThread) {
  try {
    await main();
  } catch (error) {
    console.error(error.message);
    process.exitCode = 1;
  }
} else {
  parentPort.postMessage(runBatch(workerData));
}
