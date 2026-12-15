import { test } from "node:test";
import assert from "node:assert/strict";
import { DatabaseSync } from "node:sqlite";
import { readFileSync } from "node:fs";
import { initial, other } from "../lib/game.ts";
import { createLobbies } from "../lib/lobbies.ts";

function localApi(seatByte = () => 0, db = new DatabaseSync(":memory:")) {
  db.exec(
    readFileSync(
      new URL("../drizzle/0000_lobbies.sql", import.meta.url),
      "utf8",
    ),
  );
  const lobbies = createLobbies(db, (bytes) => {
    if (bytes.length !== 1) return crypto.getRandomValues(bytes);
    bytes[0] = seatByte();
    return bytes;
  });
  const send = async (key, action, code, rev, at, params = {}) => {
    const req = new Request("https://localhost/api/game", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ action, code, key, rev, at, ...params }),
    });
    const res = await lobbies.post(req);
    return { status: res.status, ...(await res.json()) };
  };
  return Object.assign(send, {
    subscribe: lobbies.subscribe,
    close: lobbies.close,
  });
}
test("concurrent join, moves, resume, restart and passes", async () => {
  let draws = 0;
  const send = localApi(() => draws++ % 2),
    a = crypto.randomUUID(),
    b = crypto.randomUUID(),
    c = crypto.randomUUID();
  const lobby = await send(a, "create");
  const { code } = lobby;
  assert.equal(code.length, 6);
  assert.equal(lobby.ready, false);
  assert.equal((await send(a, "move", code, 1, 0)).status, 400);
  const responses = await Promise.all([
    send(b, "join", code),
    send(c, "join", code),
  ]);
  assert.deepEqual(responses.map((r) => r.status).sort(), [200, 403]);
  const joined = responses.find((r) => r.status === 200);
  const guest = responses[0].status === 200 ? b : c;
  const [x, o] = joined.side === 1 ? [guest, a] : [a, guest];
  const initialDraws = draws;
  assert.equal((await send(a, "sync", code)).side, other(joined.side));
  assert.equal((await send(o, "move", code, 2, 99)).status, 400);
  const dup = await Promise.all([
    send(x, "move", code, 2, 0),
    send(x, "move", code, 2, 0),
  ]);
  assert.deepEqual(dup.map((r) => r.status).sort(), [200, 409]);
  assert.equal((await send(x, "move", code, 3, 77)).status, 400);
  await send(x, "move", code, 3, 11);
  await send(x, "move", code, 4, 22);
  const resumed = await send(guest, "join", code);
  assert.equal(resumed.game.turn, 2);
  assert.equal(resumed.side, joined.side);
  assert.equal(resumed.game.board[22], 1);
  assert.equal(
    (await send(o, "move", code, resumed.rev, 99)).game.board[99],
    2,
  );
  const proposed = await send(x, "restart", code, 6);
  assert.equal(proposed.game.restart, 1);
  assert.equal((await send(o, "cancel", code, 7)).game.board[99], 2);
  await send(o, "restart", code, 8);
  const reset = await send(x, "restart", code, 9);
  assert.deepEqual(reset.game, initial(2));
  assert.equal(reset.side, 1);
  await send(x, "pass", code, 10);
  await send(o, "pass", code, 11);
  assert.equal((await send(a, "sync", code)).game.outcome, "draw");
  assert.equal((await send(guest, "sync", code)).side, joined.side);
  assert.equal(draws, initialDraws);
});

test("subscriptions push seat changes and settle an idle clock once", async (t) => {
  t.mock.timers.enable({ apis: ["Date", "setTimeout"], now: 100_000 });
  const send = localApi(() => 1);
  t.after(send.close);
  const host = crypto.randomUUID();
  const guest = crypto.randomUUID();
  const { code } = await send(host, "create");
  const hostEvents = [];
  const guestEvents = [];
  const ended = [];
  await send.subscribe(
    { code, key: host },
    (room) => hostEvents.push(room),
    () => ended.push("host"),
  );
  assert.equal(hostEvents[0].side, 1);
  assert.equal(hostEvents[0].ready, false);
  const forbidden = await send.subscribe(
    { code, key: guest },
    () => assert.fail("Unexpected snapshot"),
    () => {},
  );
  assert.equal(forbidden.status, 403);
  await send(host, "control", code, 1, null, {
    control: { minutes: 1, increment: 0 },
  });
  const offer = await send(guest, "join", code);
  assert.equal(offer.status, 409);
  assert.equal(hostEvents.length, 2);
  await send(guest, "join", code, null, null, { acceptRev: 2 });
  assert.equal(hostEvents.at(-1).side, 2);
  assert.equal(hostEvents.at(-1).ready, true);
  const disconnect = await send.subscribe(
    { code, key: guest },
    (room) => guestEvents.push(room),
    () => ended.push("guest"),
  );
  assert.equal(guestEvents[0].side, 1);
  assert.equal(guestEvents[0].rev, 3);
  for (const [index, at] of [0, 11, 22, 99, 88, 77].entries()) {
    const key = index < 3 ? guest : host;
    const move = await send(key, "move", code, index + 3, at);
    assert.equal(move.status, 200);
  }
  assert.equal(hostEvents.at(-1).rev, 9);
  assert.equal(guestEvents.at(-1).game.turn, 1);
  t.mock.timers.tick(59_999);
  assert.equal(hostEvents.at(-1).rev, 9);
  t.mock.timers.tick(1);
  for (const events of [hostEvents, guestEvents]) {
    assert.equal(events.at(-1).rev, 10);
    assert.equal(events.at(-1).game.reason, "timeout");
    assert.equal(events.at(-1).game.outcome, 2);
    assert.deepEqual(events.at(-1).game.score, [0, 1]);
  }
  disconnect();
  assert.equal((await send(host, "restart", code, 10)).status, 200);
  assert.equal((await send(guest, "restart", code, 11)).status, 200);
  await send.subscribe(
    { code, key: guest },
    (room) => guestEvents.push(room),
    () => ended.push("second guest"),
  );
  assert.equal(guestEvents.at(-1).rev, 12);
  assert.equal(guestEvents.at(-1).game.outcome, 0);
  t.mock.timers.tick(60_000);
  assert.equal(hostEvents.at(-1).rev, 12);
  send.close();
  assert.deepEqual(ended, ["host", "second guest"]);
});

test("timed lobby validates settings and admission, expires on sync after reconnect", async (t) => {
  t.mock.timers.enable({ apis: ["Date"], now: 100000 });
  let draws = 0;
  const send = localApi(() => {
      draws++;
      return 1;
    }),
    a = crypto.randomUUID(),
    b = crypto.randomUUID();
  const { code } = await send(a, "create");
  const edit = (key, rev, control) =>
    send(key, "control", code, rev, null, { control });
  const accept = (rev) => send(b, "join", code, null, null, { acceptRev: rev });
  const control = { minutes: 1, increment: 3 };
  for (const v of [
    { minutes: 0, increment: 2 },
    { minutes: 1, increment: 61 },
    { minutes: 1.2, increment: 2 },
    { minutes: 200, increment: 0 },
    {},
  ]) {
    assert.equal((await edit(a, 1, v)).status, 400);
  }
  assert.equal((await edit(b, 1, control)).status, 403);
  const waiting = await edit(a, 1, control);
  assert.equal(waiting.game.clock.since, null);
  t.mock.timers.tick(1000000);
  const offered = await send(b, "join", code);
  assert.deepEqual(offered.offer, { ...control, rev: 2 });
  assert.equal((await send(a, "sync", code)).ready, false);
  await edit(a, 2, { minutes: 2, increment: 0 });
  assert.equal((await accept(2)).offer.rev, 3);
  await edit(a, 3, control);
  assert.equal(draws, 0);
  const joined = await accept(4);
  assert.equal(draws, 1);
  assert.equal(joined.game.clock.since, null);
  assert.equal(joined.rev, 5);
  assert.equal(joined.side, 1);
  assert.equal(joined.game.turn, 1);
  assert.equal((await edit(a, 5, null)).status, 400);
  assert.equal((await edit(b, 5, null)).status, 400);
  t.mock.timers.tick(90000);
  await send(b, "move", code, 5, 0, { now: 0 });
  await send(b, "move", code, 6, 11);
  await send(b, "move", code, 7, 22);
  t.mock.timers.tick(120000);
  await send(a, "move", code, 8, 99);
  await send(a, "move", code, 9, 88);
  const next = await send(a, "move", code, 10, 77);
  assert.deepEqual(next.game.clock.remaining, [60000, 60000]);
  assert.equal(next.game.clock.since, Date.now());
  t.mock.timers.tick(59999);
  const resume = await send(a, "join", code);
  assert.equal(resume.side, 2);
  assert.equal(resume.game.outcome, 0);
  assert.equal(resume.game.clock.since, next.game.clock.since);
  t.mock.timers.tick(1);
  const states = await Promise.all([
    send(a, "sync", code),
    send(b, "sync", code),
  ]);
  assert.deepEqual(
    states.map((r) => r.side),
    [2, 1],
  );
  for (const r of states) {
    assert.equal(r.game.reason, "timeout");
    assert.equal(r.game.outcome, 2);
    assert.equal(r.rev, 12);
    assert.deepEqual(r.game.score, [0, 1]);
    assert.equal(r.game.clock.since, null);
  }
  assert.equal((await send(a, "move", code, 12, 33)).status, 400);
  assert.equal(draws, 1);
});
test("timer can be removed before start, resignation works out of turn", async () => {
  const send = localApi(),
    a = crypto.randomUUID(),
    b = crypto.randomUUID();
  const { code } = await send(a, "create");
  await send(a, "control", code, 1, null, {
    control: { minutes: 3, increment: 2 },
  });
  const off = await send(a, "control", code, 2, null, { control: null });
  assert.equal(off.game.clock, undefined);
  assert.equal((await send(a, "resign", code, 3)).status, 400);
  const joined = await send(b, "join", code);
  assert.equal(joined.ready, true);
  const over = await send(b, "resign", code, joined.rev);
  assert.equal(over.game.reason, "resign");
  assert.equal((await send(a, "sync", code)).game.outcome, 1);
});
for (const hostSide of [1, 2]) {
  test(`X opens when host is side ${hostSide}, and reconnect and rematch preserve seats`, async (t) => {
    t.mock.timers.enable({ apis: ["Date"], now: 50000 });
    let draws = 0;
    const send = localApi(() => {
        draws++;
        return hostSide - 1;
      }),
      a = crypto.randomUUID(),
      b = crypto.randomUUID();
    const [x, o] = hostSide === 1 ? [a, b] : [b, a];
    const { code } = await send(a, "create");
    const settings = await send(a, "control", code, 1, null, {
      control: { minutes: 3, increment: 2 },
    });
    assert.equal(settings.status, 200);
    const offer = await send(b, "join", code);
    assert.equal(draws, 0);
    const started = await send(b, "join", code, null, null, {
      acceptRev: offer.offer.rev,
    });
    assert.equal(started.side, other(hostSide));
    assert.equal(started.game.turn, 1);
    assert.equal(Object.hasOwn(started.game, "hostSide"), false);
    const host = await send(a, "sync", code);
    assert.equal(host.side, hostSide);
    assert.equal(host.game.turn, 1);
    assert.equal((await send(o, "move", code, 3, 99)).status, 400);
    assert.equal((await send(x, "move", code, 3, 99)).status, 400);
    t.mock.timers.tick(1000);
    const first = await send(x, "move", code, 3, 0);
    assert.equal(first.game.board[0], 1);
    assert.deepEqual(first.game.clock.remaining, [180000, 180000]);
    const rejoined = await send(b, "join", code);
    assert.equal(rejoined.side, started.side);
    assert.deepEqual(rejoined.game, first.game);
    await send(x, "move", code, 4, 11);
    const third = await send(x, "move", code, 5, 22);
    assert.deepEqual(third.game.clock.remaining, [180000, 180000]);
    assert.equal(third.game.turn, 2);
    assert.equal((await send(o, "move", code, 6, 99)).game.board[99], 2);
    await send(x, "restart", code, 7);
    const rematch = await send(o, "restart", code, 8);
    assert.equal(rematch.side, 2);
    assert.equal(rematch.game.turn, 1);
    assert.deepEqual(rematch.game.clock.remaining, [180000, 180000]);
    assert.equal((await send(a, "sync", code)).side, hostSide);
    assert.equal((await send(b, "sync", code)).side, started.side);
    assert.equal(draws, 1);
  });
}

test("previously saved lobbies keep the host as X when seat metadata is absent", async () => {
  const db = new DatabaseSync(":memory:");
  let draws = 0;
  const send = localApi(() => {
      draws++;
      return 0;
    }, db),
    a = crypto.randomUUID(),
    b = crypto.randomUUID();
  const { code } = await send(a, "create");
  await send(b, "join", code);
  db.prepare(
    "UPDATE rooms SET state=json_remove(state,'$.hostSide') WHERE code=?",
  ).run(code);
  assert.equal((await send(a, "sync", code)).side, 1);
  assert.equal((await send(b, "join", code)).side, 2);
  assert.equal((await send(a, "move", code, 2, 0)).game.board[0], 1);
  assert.equal(draws, 1);
});
test("gift crosses a move in either order and is never applied twice", async () => {
  for (const giftFirst of [true, false]) {
    const send = localApi(),
      a = crypto.randomUUID(),
      b = crypto.randomUUID();
    const { code } = await send(a, "create");
    await send(a, "control", code, 1, null, {
      control: { minutes: 5, increment: 3 },
    });
    await send(b, "join", code, null, null, { acceptRev: 2 });
    const gift = () => send(b, "gift", code, 3, null, { round: 1, gifts: 0 });
    const move = () => send(a, "move", code, 3, 0);
    for (const request of giftFirst ? [gift, move] : [move, gift])
      assert.equal((await request()).status, 200);
    assert.equal((await gift()).status, 409);
    assert.equal((await move()).status, 409);
    const { game } = await send(a, "sync", code);
    assert.deepEqual(game.clock.remaining, [315000, 300000]);
    assert.equal(game.clock.since, null);
    assert.equal(game.steps, 1);
    const second = await send(b, "gift", code, 5, null, { round: 1, gifts: 1 });
    assert.deepEqual(second.game.clock.remaining, [330000, 300000]);
    assert.equal(second.game.steps, 1);
    await send(a, "restart", code, 6);
    const rematch = await send(b, "restart", code, 7);
    assert.equal((await gift()).status, 409);
    assert.deepEqual(rematch.game.clock.remaining, [300000, 300000]);
  }
});
test("series scores survive rematches and reconnects, and only count completed games once", async () => {
  const send = localApi(),
    a = crypto.randomUUID(),
    b = crypto.randomUUID();
  const { code } = await send(a, "create");
  const join = await send(b, "join", code);
  assert.deepEqual(join.game.score, [0, 0]);
  const both = await Promise.all([
    send(b, "resign", code, 2),
    send(b, "resign", code, 2),
  ]);
  assert.deepEqual(both.map((r) => r.status).sort(), [200, 409]);
  assert.deepEqual((await send(a, "sync", code)).game.score, [1, 0]);
  assert.deepEqual((await send(b, "join", code)).game.score, [1, 0]);
  await send(a, "restart", code, 3);
  const reset = await send(b, "restart", code, 4);
  assert.deepEqual(reset.game.score, [1, 0]);
  assert.equal(reset.game.turn, 1);
  await send(a, "pass", code, 5);
  const draw = await send(b, "pass", code, 6);
  assert.equal(draw.game.outcome, "draw");
  assert.deepEqual(draw.game.score, [1.5, 0.5]);
  await send(b, "restart", code, 7);
  await send(a, "cancel", code, 8);
  assert.deepEqual((await send(a, "join", code)).game.score, [1.5, 0.5]);
  for (const rev of [9, 11]) {
    await send(b, "restart", code, rev);
    const fresh = await send(a, "restart", code, rev + 1);
    assert.deepEqual(fresh.game.score, [1.5, 0.5]);
    assert.equal(fresh.game.outcome, 0);
  }
  assert.deepEqual((await send(a, "resign", code, 13)).game.score, [1.5, 1.5]);
  assert.deepEqual((await send(a, "create")).game.score, [0, 0]);
});
test("undo is synchronized, survives reconnect, rejects duplicate requests and other player", async () => {
  const send = localApi(),
    a = crypto.randomUUID(),
    b = crypto.randomUUID();
  const { code } = await send(a, "create");
  await send(b, "join", code);
  await send(a, "move", code, 2, 0);
  await send(a, "move", code, 3, 11);
  assert.equal((await send(b, "undo", code, 4)).status, 400);
  const replies = await Promise.all([
    send(a, "undo", code, 4),
    send(a, "undo", code, 4),
  ]);
  assert.deepEqual(replies.map((r) => r.status).sort(), [200, 409]);
  const synced = await send(b, "sync", code);
  assert.deepEqual(synced.game.moves, [0]);
  assert.equal(synced.game.board[11], 0);
  const rejoin = await send(a, "join", code);
  assert.deepEqual(rejoin.game, synced.game);
  const back = await send(a, "undo", code, rejoin.rev);
  assert.deepEqual(back.game, initial());
  assert.equal((await send(a, "undo", code, back.rev)).status, 400);
  for (const [rev, at] of [
    [6, 0],
    [7, 11],
    [8, 22],
  ])
    await send(a, "move", code, rev, at);
  for (const key of [a, b])
    assert.equal((await send(key, "undo", code, 9)).status, 400);
});
