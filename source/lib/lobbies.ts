import type { DatabaseSync } from "node:sqlite";
import {
  initial,
  apply,
  expired,
  makeClock,
  other,
  validControl,
  type Game,
  type Side,
  type Room,
} from "./game.ts";

type Entry = {
  code: string;
  host: string;
  guest: string | null;
  rev: number;
  state: string;
};
type StoredGame = Game & { hostSide?: Side };
const alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
const reply = (body: object, status = 200) =>
  Response.json(
    { ...body, serverTime: Date.now() },
    { status, headers: { "Cache-Control": "private, no-store" } },
  );
const fail = (error: string, status = 400) => reply({ error }, status);
const lifetime = 7 * 24 * 3600 * 1000;

async function digest(key: string) {
  const hash = await crypto.subtle.digest(
    "SHA-256",
    new TextEncoder().encode(key),
  );
  return Array.from(new Uint8Array(hash), (n) =>
    n.toString(16).padStart(2, "0"),
  ).join("");
}
export function createLobbyHandler(
  db: DatabaseSync,
  randomBytes = (bytes: Uint8Array) => crypto.getRandomValues(bytes),
) {
  return async function post(req: Request) {
    if (
      req.headers.get("Content-Type")?.split(";", 1)[0].trim().toLowerCase() !==
      "application/json"
    )
      return fail("Ожидается JSON");
    const raw = await req.text();
    if (raw.length > 1024) return fail("Слишком длинный запрос");
    let body;
    try {
      body = JSON.parse(raw);
    } catch {
      return fail("Не удалось прочитать запрос");
    }
    const { action, code, key, rev, at, control, acceptRev } = body ?? {};
    if (typeof key !== "string" || !/^[a-f0-9-]{36}$/.test(key))
      return fail("Вернитесь в меню и откройте лобби заново");
    const who = await digest(key);
    const now = Date.now();
    if (action === "create") {
      db.prepare(
        "DELETE FROM rooms WHERE code IN (SELECT code FROM rooms WHERE changed < ? LIMIT 100)",
      ).run(now - lifetime);
      const game = initial();
      for (let i = 0; i < 5; i++) {
        const code = Array.from(
          randomBytes(new Uint8Array(6)),
          (b) => alphabet[b % 32],
        ).join("");
        const result = db
          .prepare(
            "INSERT OR IGNORE INTO rooms (code, host, rev, state, changed) VALUES (?,?,1,?,?)",
          )
          .run(code, who, JSON.stringify(game), now);
        if (result.changes)
          return reply({
            code,
            game,
            side: 1,
            ready: false,
            rev: 1,
          } satisfies Room);
      }
      return fail("Не удалось создать лобби. Попробуйте ещё раз", 503);
    }
    if (typeof code !== "string" || !/^[A-Z2-9]{6}$/.test(code))
      return fail("Проверьте код лобби");
    // Compare-and-swap also serializes guest admission, settings and timeout
    // against concurrent commands. A failed write always re-reads the winner.
    for (let attempt = 0; attempt < 3; attempt++) {
      const row = db
        .prepare(
          "SELECT code,host,guest,rev,state FROM rooms WHERE code=? AND changed>=?",
        )
        .get(code, now - lifetime) as Entry | undefined;
      if (!row) return fail("Лобби не найдено. Проверьте код", 404);
      const { hostSide = 1, ...game }: StoredGame = JSON.parse(row.state);
      const isHost = row.host === who;
      const side: Side | 0 = isHost
        ? hostSide
        : row.guest === who
          ? other(hostSide)
          : 0;
      if (action === "join" && !side && !row.guest) {
        if (game.clock && acceptRev !== row.rev) {
          const { minutes, increment } = game.clock;
          return reply(
            {
              offer: { minutes, increment, rev: row.rev },
              error: "Подтвердите контроль времени",
            },
            409,
          );
        }
        const start = Date.now();
        if (game.clock) game.clock.since = null;
        const assignedHostSide: Side =
          randomBytes(new Uint8Array(1))[0] % 2 === 0 ? 1 : 2;
        const joined = db
          .prepare(
            "UPDATE rooms SET guest=?, state=?, rev=rev+1, changed=? WHERE code=? AND guest IS NULL AND rev=?",
          )
          .run(
            who,
            JSON.stringify({ ...game, hostSide: assignedHostSide }),
            start,
            code,
            row.rev,
          );
        if (!joined.changes) continue;
        return reply({
          code,
          game,
          side: other(assignedHostSide),
          ready: true,
          rev: row.rev + 1,
        } satisfies Room);
      }
      if (!side) return fail("В этом лобби уже два игрока", 403);
      const state: Room = {
        code,
        rev: row.rev,
        side,
        ready: !!row.guest,
        game,
      };
      let next = expired(game, now);
      if (!next) {
        if (action === "sync" || action === "join") return reply(state);
        // A time gift can cross a move in flight. Allow both when it is still
        // the same round, but never credit a repeated gift request twice.
        const clock = game.clock;
        const gift = action === "gift";
        const unchangedPosition =
          clock?.beforeGifts !== undefined &&
          Number.isInteger(rev) &&
          rev >= clock.beforeGifts &&
          rev < row.rev;
        const sameGiftCount =
          gift &&
          clock &&
          body.round === game.round &&
          body.gifts === (clock.gifts?.[2 - side] ?? 0);
        if (rev !== row.rev && !(gift ? sameGiftCount : unchangedPosition)) {
          return reply({ error: "Позиция изменилась", current: state }, 409);
        }
        if (action === "control") {
          if (!isHost || row.guest)
            return fail("Таймер можно настроить только до начала партии");
          if (control === null) delete game.clock;
          else if (validControl(control)) game.clock = makeClock(control, null);
          else return fail("Задайте от 1 до 180 минут и от 0 до 60 секунд");
          next = game;
        } else {
          if (!row.guest) return fail("Дождитесь второго игрока");
          try {
            next = apply(game, side, { action, at }, now);
          } catch (e) {
            return fail((e as Error).message);
          }
          if (gift && next.clock) next.clock.beforeGifts ??= row.rev;
        }
      }
      const result = db
        .prepare(
          "UPDATE rooms SET state=?, rev=rev+1, changed=? WHERE code=? AND rev=?",
        )
        .run(JSON.stringify({ ...next, hostSide }), now, code, row.rev);
      if (result.changes)
        return reply({ ...state, game: next, rev: row.rev + 1 });
    }
    return fail("Позиция изменилась, повторите действие", 409);
  };
}
