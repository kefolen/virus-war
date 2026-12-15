import { mkdirSync, readFileSync, readdirSync } from "node:fs";
import { createServer } from "node:http";
import { dirname, extname, relative, resolve, sep } from "node:path";
import { DatabaseSync } from "node:sqlite";
import { fileURLToPath } from "node:url";
import * as releaseBot from "./source/lib/release-bot.mjs";
import {
  listBotRecordings,
  readBotRecording,
  saveBotRecording,
} from "./source/lib/bot-recordings.mjs";
import { createLobbies } from "./source/lib/lobbies.ts";
import { recordingsPage } from "./source/lib/recordings-page.mjs";

const legacyBots =
  process.env.VIRUS_WAR_LEGACY_BOTS === "1"
    ? await import("./source/lib/local-bots.mjs")
    : null;
const recordingsPath = "/api/bot/recordings";
const recordingsDirectory = process.env.VIRUS_WAR_RECORDINGS_DIR || undefined;

const contentTypes = {
  ".css": "text/css; charset=utf-8",
  ".html": "text/html; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".png": "image/png",
  ".svg": "image/svg+xml",
  ".txt": "text/plain; charset=utf-8",
  ".woff2": "font/woff2",
};

const dist = fileURLToPath(new URL("./dist/", import.meta.url));
const assets = new Map();
for (const entry of readdirSync(dist, {
  recursive: true,
  withFileTypes: true,
})) {
  const type = contentTypes[extname(entry.name)];
  if (!entry.isFile() || !type) continue;
  const path = resolve(entry.parentPath, entry.name);
  const url = "/" + relative(dist, path).split(sep).join("/");
  assets.set(url, { type, body: readFileSync(path) });
}

const database =
  process.env.VIRUS_WAR_DB ??
  fileURLToPath(new URL("./.local/rooms.sqlite", import.meta.url));
if (database !== ":memory:") mkdirSync(dirname(database), { recursive: true });
const db = new DatabaseSync(database);
db.exec(
  readFileSync(
    new URL("./source/drizzle/0000_lobbies.sql", import.meta.url),
    "utf8",
  ),
);
const lobbies = createLobbies(db);
const liveResponses = new Set();

function sendJson(res, status, value) {
  res.writeHead(status, {
    "Content-Type": "application/json; charset=utf-8",
    "Cache-Control": "no-store",
  });
  res.end(JSON.stringify(value));
}

function allow(res, methods) {
  res.writeHead(405, { Allow: methods }).end();
}

async function readBody(req, limit = 4096) {
  const chunks = [];
  let size = 0;
  for await (const chunk of req.iterator({ destroyOnReturn: false })) {
    size += chunk.length;
    if (size > limit)
      throw Object.assign(new Error("Слишком большой запрос."), {
        status: 413,
      });
    chunks.push(chunk);
  }
  return Buffer.concat(chunks);
}

async function readJson(req, limit) {
  const mediaType = req.headers["content-type"]
    ?.split(";", 1)[0]
    .trim()
    .toLowerCase();
  if (mediaType !== "application/json") {
    throw Object.assign(new Error("Ожидается JSON."), { status: 415 });
  }
  const body = await readBody(req, limit);
  try {
    return JSON.parse(body.toString("utf8"));
  } catch {
    throw Object.assign(new Error("Некорректный запрос."), { status: 400 });
  }
}

async function handleRecordings(req, res, pathname) {
  if (pathname === recordingsPath) {
    if (req.method === "GET") {
      return sendJson(res, 200, {
        recordings: listBotRecordings(recordingsDirectory),
      });
    }
    if (req.method !== "POST") return allow(res, "GET, POST");
    const input = await readJson(req, 64 * 1024);
    return sendJson(res, 200, {
      recording: saveBotRecording(input, recordingsDirectory),
    });
  }

  if (req.method !== "GET") return allow(res, "GET");
  const id = pathname.slice(recordingsPath.length + 1);
  const recording = readBotRecording(id, recordingsDirectory);
  if (!recording) return sendJson(res, 404, { error: "Запись не найдена." });
  return sendJson(res, 200, recording);
}

function sendEvent(res, chunk) {
  if (!res.writableEnded && !res.destroyed && !res.write(chunk)) res.destroy();
}

async function openLobbyStream(req, res) {
  const input = await readJson(req, 1024);
  const subscription = await lobbies.subscribe(
    input,
    (room) => {
      if (res.destroyed) return;
      if (!res.headersSent) {
        res.writeHead(200, {
          "Content-Type": "text/event-stream; charset=utf-8",
          "Cache-Control": "private, no-store, no-transform",
          "X-Accel-Buffering": "no",
        });
      }
      sendEvent(res, `data: ${JSON.stringify(room)}\n\n`);
    },
    () => res.end(),
  );
  if (subscription instanceof Response) {
    return res
      .writeHead(subscription.status, Object.fromEntries(subscription.headers))
      .end(await subscription.text());
  }
  if (res.destroyed || res.writableEnded) return subscription();
  liveResponses.add(res);
  res.once("close", () => {
    liveResponses.delete(res);
    subscription();
  });
}

const heartbeat = setInterval(() => {
  for (const res of liveResponses) sendEvent(res, ": keep-alive\n\n");
}, 25_000).unref();

const server = createServer(async (req, res) => {
  res.setHeader("X-Content-Type-Options", "nosniff");
  try {
    const { pathname } = new URL(req.url, "http://localhost");
    const { method } = req;
    if (pathname === "/healthz") {
      if (method !== "GET" && method !== "HEAD") return allow(res, "GET, HEAD");
      return res
        .writeHead(200, { "Content-Type": "text/plain; charset=utf-8" })
        .end("ok\n");
    }

    if (pathname === "/api/game") {
      if (method !== "POST") return allow(res, "POST");
      const result = await lobbies.post(
        new Request("http://localhost/api/game", {
          method,
          headers: { "Content-Type": req.headers["content-type"] ?? "" },
          body: await readBody(req),
        }),
      );
      return res
        .writeHead(result.status, Object.fromEntries(result.headers))
        .end(await result.text());
    }

    if (pathname === "/api/game/stream") {
      if (method !== "POST") return allow(res, "POST");
      return await openLobbyStream(req, res);
    }

    if (
      pathname === recordingsPath ||
      pathname.startsWith(recordingsPath + "/")
    ) {
      return await handleRecordings(req, res, pathname);
    }

    if (pathname === "/recordings") {
      if (method !== "GET" && method !== "HEAD") return allow(res, "GET, HEAD");
      const body =
        method === "GET"
          ? recordingsPage(
              listBotRecordings(recordingsDirectory),
              recordingsPath,
            )
          : undefined;
      return res
        .writeHead(200, {
          "Content-Type": contentTypes[".html"],
          "Cache-Control": "no-store",
        })
        .end(body);
    }

    if (pathname === "/api/bot") {
      if (method === "GET") {
        const profiles = releaseBot.availableBotProfiles();
        if (legacyBots)
          profiles.push(...(await legacyBots.availableBotProfiles()));
        return sendJson(res, 200, { available: profiles.length > 0, profiles });
      }
      if (method !== "POST") return allow(res, "GET, POST");
      const input = await readJson(req);
      const bot =
        input?.bot === releaseBot.BOT_PROFILE ? releaseBot : legacyBots;
      const position = bot?.botPosition(input);
      if (!position)
        return sendJson(res, 400, { error: "Некорректная позиция." });
      try {
        if (!bot.botsAvailable()) {
          return sendJson(res, 503, { error: "Файлы бота не найдены." });
        }
        return sendJson(res, 200, { actions: await bot.playBot(position) });
      } catch (error) {
        console.error("Ошибка бота:", error.message);
        return sendJson(res, 503, {
          error: "Бот не смог сделать ход. Попробуйте ещё раз.",
        });
      }
    }

    const asset = assets.get(pathname === "/" ? "/index.html" : pathname);
    if (!asset) return res.writeHead(404).end();
    if (method !== "GET" && method !== "HEAD") return allow(res, "GET, HEAD");
    return res
      .writeHead(200, {
        "Content-Type": asset.type,
        "Content-Length": asset.body.length,
        "Cache-Control": pathname.startsWith("/assets/")
          ? "public, max-age=31536000, immutable"
          : "no-cache",
      })
      .end(method === "HEAD" ? undefined : asset.body);
  } catch (error) {
    if (error.status) {
      res.setHeader("Connection", "close");
      return sendJson(res, error.status, { error: error.message });
    }
    console.error("Ошибка сервера:", error);
    sendJson(res, 500, { error: "Ошибка сервера." });
  }
});

const port = Number(process.env.PORT ?? 3000);
const host = process.env.HOST ?? "127.0.0.1";
server.listen(port, host, () =>
  console.log(`Война вирусов запущена на ${host}:${server.address().port}`),
);
for (const signal of ["SIGINT", "SIGTERM"]) {
  process.once(signal, () => {
    legacyBots?.closeBots();
    clearInterval(heartbeat);
    lobbies.close();
    server.close(() => db.close());
  });
}
