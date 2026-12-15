import { randomUUID } from "node:crypto";
import {
  mkdirSync,
  readFileSync,
  readdirSync,
  renameSync,
  rmSync,
  writeFileSync,
} from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { botProfile } from "./bot-profiles.mjs";
import { apply, initial } from "./game.ts";

const defaultDirectory = fileURLToPath(
  new URL("../../runs/web-games/", import.meta.url),
);
const recordingId =
  /^[\da-f]{8}-[\da-f]{4}-4[\da-f]{3}-[89ab][\da-f]{3}-[\da-f]{12}$/;
const utcDate = /^(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2})(?:\.(\d{1,3}))?Z$/;

function invalid(message) {
  throw Object.assign(new Error(message), { status: 400 });
}

function filename(id, directory) {
  if (typeof id !== "string" || !recordingId.test(id))
    invalid("Неверный идентификатор партии.");
  return join(directory, `${id}.json`);
}

function startDate(date) {
  const parts = typeof date === "string" && utcDate.exec(date);
  if (!parts) invalid("Неверная дата начала партии.");
  const normalized = `${parts[1]}.${(parts[2] ?? "").padEnd(3, "0")}Z`;
  const timestamp = Date.parse(normalized);
  if (
    !Number.isFinite(timestamp) ||
    new Date(timestamp).toISOString() !== normalized
  ) {
    invalid("Неверная дата начала партии.");
  }
  return normalized;
}

function replay(events, humanSide) {
  let game = initial();
  const normalized = events.map((event, index) => {
    const { side, action, at } = event ?? {};
    if (
      ![1, 2].includes(side) ||
      !["move", "pass", "undo", "resign"].includes(action) ||
      (action === "move" && (!Number.isInteger(at) || at < 0 || at >= 100)) ||
      ((action === "undo" || action === "resign") && side !== humanSide) ||
      game.outcome
    ) {
      invalid(`Неверное действие №${index + 1}.`);
    }
    const next = action === "move" ? { side, action, at } : { side, action };
    try {
      game = apply(game, side, next, 0);
    } catch (error) {
      invalid(`Действие №${index + 1}: ${error.message}`);
    }
    return next;
  });
  return { game, normalized };
}

function summary(record) {
  const {
    id,
    bot,
    policy,
    humanSide,
    startedAt,
    updatedAt,
    status,
    outcome,
    reason,
    events,
  } = record;
  return {
    id,
    bot,
    policy,
    humanSide,
    startedAt,
    updatedAt,
    status,
    outcome,
    reason,
    eventCount: events.length,
  };
}

function verifyPrefix(previous, input, events) {
  if (
    previous.bot !== input.bot ||
    previous.humanSide !== input.humanSide ||
    previous.startedAt !== input.startedAt
  ) {
    invalid("Параметры сохранённой партии отличаются.");
  }
  for (
    let index = 0;
    index < Math.min(previous.events.length, events.length);
    index++
  ) {
    const a = previous.events[index];
    const b = events[index];
    if (a.side !== b.side || a.action !== b.action || a.at !== b.at) {
      invalid("Ходы расходятся с сохранённой партией.");
    }
  }
}

function readRecord(path) {
  try {
    return JSON.parse(readFileSync(path, "utf8"));
  } catch (error) {
    if (error.code === "ENOENT") return null;
    throw error;
  }
}

export function saveBotRecording(input, directory = defaultDirectory) {
  const { id, bot, humanSide, status, events } = input ?? {};
  const profile = botProfile(bot);
  if (
    !profile ||
    ![1, 2].includes(humanSide) ||
    !["playing", "restarted", "abandoned"].includes(status) ||
    !Array.isArray(events)
  ) {
    invalid("Неверные данные записи партии.");
  }
  const path = filename(id, directory);
  const startedAt = startDate(input.startedAt);
  const { game, normalized } = replay(events, humanSide);
  const previous = readRecord(path);
  if (previous) {
    verifyPrefix(previous, { bot, humanSide, startedAt }, normalized);
    if (
      normalized.length < previous.events.length ||
      (normalized.length === previous.events.length &&
        (previous.status !== "playing" || status === "playing"))
    ) {
      return summary(previous);
    }
  }

  const { outcome, board, turn, number, steps, passed } = game;
  const reason =
    game.reason ??
    (outcome === "draw" ? "double-pass" : outcome ? "capture" : null);
  const finishedStatus = game.outcome
    ? "completed"
    : previous?.status && previous.status !== "playing"
      ? previous.status
      : status;
  const record = {
    schemaVersion: 1,
    id,
    bot,
    policy: previous?.policy ?? profile.policy,
    humanSide,
    startedAt,
    updatedAt: new Date().toISOString(),
    status: finishedStatus,
    outcome,
    reason,
    events: normalized,
    position: { board, turn, number, steps, passed },
  };
  mkdirSync(directory, { recursive: true });
  const temporary = join(directory, `.${id}-${randomUUID()}.tmp`);
  try {
    writeFileSync(temporary, `${JSON.stringify(record, null, 2)}\n`, {
      encoding: "utf8",
      flag: "wx",
    });
    renameSync(temporary, path);
  } finally {
    rmSync(temporary, { force: true });
  }
  return summary(record);
}

export function readBotRecording(id, directory = defaultDirectory) {
  const record = readRecord(filename(id, directory));
  return record ? { ...record, eventCount: record.events.length } : null;
}

export function listBotRecordings(directory = defaultDirectory) {
  let files;
  try {
    files = readdirSync(directory, { withFileTypes: true });
  } catch (error) {
    if (error.code === "ENOENT") return [];
    throw error;
  }
  return files
    .filter(
      (file) =>
        file.isFile() &&
        file.name.endsWith(".json") &&
        recordingId.test(file.name.slice(0, -5)),
    )
    .map((file) => readRecord(join(directory, file.name)))
    .filter(Boolean)
    .map(summary)
    .sort(
      (a, b) =>
        b.startedAt.localeCompare(a.startedAt) || b.id.localeCompare(a.id),
    );
}
