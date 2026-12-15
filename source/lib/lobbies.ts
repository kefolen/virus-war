import type { DatabaseSync } from "node:sqlite";
import {
  initial,
  apply,
  expired,
  makeClock,
  other,
  ticking,
  timeLeft,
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
  changed: number;
};
type StoredGame = Game & { hostSide?: Side };
type Lobby = Omit<Entry, "state"> & { game: Game; hostSide: Side };
type Subscriber = {
  who: string;
  send: (room: Room) => void;
  end: () => void;
};
type LiveLobby = {
  subscribers: Set<Subscriber>;
  timer?: ReturnType<typeof setTimeout>;
};
const alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
const reply = (body: object, status = 200) =>
  Response.json(
    { ...body, serverTime: Date.now() },
    { status, headers: { "Cache-Control": "private, no-store" } },
  );
const fail = (error: string, status = 400) => reply({ error }, status);
const lifetime = 7 * 24 * 3600 * 1000;

function validKey(key: unknown): key is string {
  return typeof key === "string" && /^[a-f0-9-]{36}$/.test(key);
}

function validCode(code: unknown): code is string {
  return typeof code === "string" && /^[A-Z2-9]{6}$/.test(code);
}

function sideOf(lobby: Lobby, who: string): Side | 0 {
  if (lobby.host === who) return lobby.hostSide;
  return lobby.guest === who ? other(lobby.hostSide) : 0;
}

function snapshot(lobby: Lobby, side: Side): Room {
  const { code, rev, game, guest } = lobby;
  return { code, rev, game, side, ready: !!guest, serverTime: Date.now() };
}

async function digest(key: string) {
  const hash = await crypto.subtle.digest(
    "SHA-256",
    new TextEncoder().encode(key),
  );
  return Array.from(new Uint8Array(hash), (n) =>
    n.toString(16).padStart(2, "0"),
  ).join("");
}
export function createLobbies(
  db: DatabaseSync,
  randomBytes = (bytes: Uint8Array) => crypto.getRandomValues(bytes),
) {
  const liveLobbies = new Map<string, LiveLobby>();
  const selectLobby = db.prepare(
    "SELECT code,host,guest,rev,state,changed FROM rooms WHERE code=? AND changed>=?",
  );
  const updateLobby = db.prepare(
    "UPDATE rooms SET state=?, rev=rev+1, changed=? WHERE code=? AND rev=?",
  );
  let closed = false;

  function load(code: string, now: number): Lobby | undefined {
    const row = selectLobby.get(code, now - lifetime) as Entry | undefined;
    if (row) {
      const { state, ...lobby } = row;
      const { hostSide = 1, ...game }: StoredGame = JSON.parse(state);
      return { ...lobby, hostSide, game };
    }
  }

  function remove(live: LiveLobby, code: string, client: Subscriber) {
    live.subscribers.delete(client);
    if (!live.subscribers.size) {
      clearTimeout(live.timer);
      if (liveLobbies.get(code) === live) liveLobbies.delete(code);
    }
  }

  function endLiveLobby(live: LiveLobby, code: string) {
    clearTimeout(live.timer);
    liveLobbies.delete(code);
    for (const client of live.subscribers) client.end();
    live.subscribers.clear();
  }

  function schedule(live: LiveLobby, lobby: Lobby) {
    clearTimeout(live.timer);
    const now = Date.now();
    const untilExpiry = lobby.changed + lifetime - now + 1;
    const delay = ticking(lobby.game)
      ? Math.min(untilExpiry, timeLeft(lobby.game, lobby.game.turn, now))
      : untilExpiry;
    live.timer = setTimeout(
      () => {
        const now = Date.now();
        const current = load(lobby.code, now);
        if (!current) return endLiveLobby(live, lobby.code);
        const end = expired(current.game, now);
        if (end && save(current, end, now)) return;
        schedule(live, current);
      },
      Math.max(delay, 1),
    );
    live.timer.unref?.();
  }

  function publish(lobby: Lobby) {
    const live = liveLobbies.get(lobby.code);
    if (!live) return;
    schedule(live, lobby);
    for (const client of live.subscribers) {
      const side = sideOf(lobby, client.who);
      if (side) client.send(snapshot(lobby, side));
      else {
        remove(live, lobby.code, client);
        client.end();
      }
    }
  }

  function save(lobby: Lobby, game: Game, now: number) {
    const result = updateLobby.run(
      JSON.stringify({ ...game, hostSide: lobby.hostSide }),
      now,
      lobby.code,
      lobby.rev,
    );
    if (!result.changes) return;
    const next = { ...lobby, game, rev: lobby.rev + 1, changed: now };
    publish(next);
    return next;
  }

  async function subscribe(
    input: { code?: unknown; key?: unknown } | null,
    send: Subscriber["send"],
    end: Subscriber["end"],
  ) {
    const { code, key } = input ?? {};
    if (!validKey(key)) return fail("Вернитесь в меню и откройте лобби заново");
    if (!validCode(code)) return fail("Проверьте код лобби");
    const who = await digest(key);
    if (closed) return fail("Сервер перезапускается. Попробуйте ещё раз.", 503);
    const now = Date.now();
    let lobby = load(code, now);
    if (!lobby) return fail("Лобби не найдено. Проверьте код", 404);
    let side = sideOf(lobby, who);
    if (!side) return fail("У вас нет доступа к этому лобби", 403);

    const expiredGame = expired(lobby.game, now);
    if (expiredGame) {
      const settled = save(lobby, expiredGame, now) ?? load(code, now);
      if (!settled) return fail("Лобби не найдено. Проверьте код", 404);
      lobby = settled;
      side = sideOf(lobby, who);
      if (!side) return fail("У вас нет доступа к этому лобби", 403);
    }
    // Registration and the initial snapshot are synchronous after authentication.
    let live = liveLobbies.get(code);
    if (!live) {
      live = { subscribers: new Set() };
      liveLobbies.set(code, live);
    }
    const client = { who, send, end };
    live.subscribers.add(client);
    schedule(live, lobby);
    send(snapshot(lobby, side));
    return () => remove(live, code, client);
  }

  function close() {
    closed = true;
    for (const [code, live] of liveLobbies) endLiveLobby(live, code);
  }

  async function post(req: Request) {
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
    if (!validKey(key)) return fail("Вернитесь в меню и откройте лобби заново");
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
    if (!validCode(code)) return fail("Проверьте код лобби");
    // Compare-and-swap also serializes guest admission, settings and timeout
    // against concurrent commands. A failed write always re-reads the winner.
    for (let attempt = 0; attempt < 3; attempt++) {
      const row = load(code, now);
      if (!row) return fail("Лобби не найдено. Проверьте код", 404);
      const { game } = row;
      const isHost = row.host === who;
      const side = sideOf(row, who);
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
        const admitted = {
          ...row,
          guest: who,
          hostSide: assignedHostSide,
          rev: row.rev + 1,
          changed: start,
        };
        publish(admitted);
        return reply(snapshot(admitted, other(assignedHostSide)));
      }
      if (!side) return fail("В этом лобби уже два игрока", 403);
      const state = snapshot(row, side);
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
      const saved = save(row, next, now);
      if (saved) return reply(snapshot(saved, side));
    }
    return fail("Позиция изменилась, повторите действие", 409);
  }

  return { post, subscribe, close };
}
