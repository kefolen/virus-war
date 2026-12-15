import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { mkdtempSync, rmdirSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import {
  listBotRecordings,
  readBotRecording,
  saveBotRecording,
} from "../lib/bot-recordings.mjs";
import { botPosition as legacyBotPosition } from "../lib/local-bots.mjs";
import { recordingsPage } from "../lib/recordings-page.mjs";
import { botPosition as releaseBotPosition } from "../lib/release-bot.mjs";

test("legacy bots have their own defaults and budget limits", () => {
  const position = {
    bot: "alpha-beta",
    board: Array(100).fill(0),
    turn: 1,
    steps: 0,
    passed: false,
  };
  assert.deepEqual(legacyBotPosition(position), {
    ...position,
    budgetMs: 1000,
  });
  assert.equal(legacyBotPosition({ ...position, budgetMs: 1001 }), null);
  const wideOpening = { ...position, bot: "opening-wide-combined" };
  assert.deepEqual(legacyBotPosition(wideOpening), {
    ...wideOpening,
    budgetMs: 2500,
  });
  assert.equal(
    legacyBotPosition({ ...wideOpening, budgetMs: 500 }).budgetMs,
    500,
  );
  assert.equal(
    legacyBotPosition({ ...wideOpening, budgetMs: 1000 }).budgetMs,
    1000,
  );
  assert.equal(
    legacyBotPosition({ ...wideOpening, budgetMs: 2500 }).budgetMs,
    2500,
  );
  assert.equal(legacyBotPosition({ ...wideOpening, budgetMs: 2501 }), null);
  const exactOpening = { ...position, bot: "opening-exact-captures" };
  assert.deepEqual(legacyBotPosition(exactOpening), {
    ...exactOpening,
    budgetMs: 10000,
  });
  assert.equal(legacyBotPosition({ ...exactOpening, budgetMs: 10001 }), null);
  assert.equal(legacyBotPosition({ ...position, bot: "hybrid" }).budgetMs, 25);
  assert.equal(
    legacyBotPosition({ ...position, bot: "hybrid", budgetMs: 1000 }),
    null,
  );
  assert.equal(legacyBotPosition({ ...position, bot: "cnn" }).budgetMs, 25);
  assert.equal(legacyBotPosition({ ...position, bot: "toString" }), null);
  const release = { ...position, bot: "cached-reach" };
  assert.deepEqual(
    releaseBotPosition({ ...release, budgetMs: 10_000 }),
    release,
  );
  assert.equal(legacyBotPosition(release), null);
});

test("each search bot has a recording label, a policy and a replayable turn", (t) => {
  const directory = mkdtempSync(join(tmpdir(), "virus-war-bots-"));
  const ids = [];
  t.after(() => {
    for (const id of ids)
      rmSync(join(directory, `${id}.json`), { force: true });
    rmdirSync(directory);
  });
  const events = [0, 11, 22].map((at) => ({ side: 1, action: "move", at }));
  for (const [bot, expectedPolicy] of [
    ["cached-reach", { budgetMs: 500 }],
    ["alpha-beta", { budgetMs: 1000, depth: 6, opening: "wide-area" }],
    [
      "opening-wide-combined",
      {
        budgetMs: 2500,
        ordinaryBudgetMs: 500,
        depth: 6,
        opening: "wide-combined",
      },
    ],
    [
      "opening-exact-captures",
      { budgetMs: 10000, depth: 6, opening: "exact-captures" },
    ],
  ]) {
    const id = randomUUID();
    ids.push(id);
    const payload = {
      id,
      bot,
      humanSide: 2,
      startedAt: new Date().toISOString(),
      status: "playing",
      events,
    };
    const summary = saveBotRecording(payload, directory);
    assert.deepEqual(summary.policy, expectedPolicy);
    const recorded = readBotRecording(id, directory);
    assert.equal(recorded.position.turn, 2);
    assert.deepEqual(recorded.events, events);
  }
  const records = listBotRecordings(directory);
  const page = recordingsPage(records, "/api/bot/recordings");
  assert.match(page, /Альфа-бета с кэшированием, до 0,5 с/);
  assert.match(page, /Альфа-бета, до 1 с/);
  assert.match(page, /Широкий дебют, до 2,5 с на сложном ходу/);
  assert.match(page, /Точный первый контакт, до 10 с/);
  const legacy = records.find(
    (record) => record.bot === "opening-wide-combined",
  );
  const legacyPage = recordingsPage(
    [
      {
        ...legacy,
        policy: { budgetMs: 500, depth: 6, opening: "wide-combined" },
      },
    ],
    "/api/bot/recordings",
  );
  assert.match(legacyPage, /Широкий дебют, до 0,5 с/);
});
