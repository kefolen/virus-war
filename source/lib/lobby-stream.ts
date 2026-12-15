import type { Room } from "./game";

type LobbyCallbacks = {
  onRoom: (room: Room) => void;
  onOffline: () => void;
  onUnavailable: (message: string) => void;
};

const connectTimeout = 12_000;
const streamTimeout = 75_000;
const minRetryDelay = 1000;
const maxRetryDelay = 15_000;

async function readRooms(
  body: NonNullable<Response["body"]>,
  onActivity: () => void,
  onRoom: (room: Room) => void,
) {
  const reader = body.getReader();
  const decoder = new TextDecoder();
  let buffer = "";
  let fields: string[] = [];
  try {
    while (true) {
      const { done, value } = await reader.read();
      if (done) return;
      onActivity();
      buffer += decoder.decode(value, { stream: true });
      let newline = buffer.indexOf("\n");
      while (newline !== -1) {
        const line = buffer.slice(0, newline).replace(/\r$/, "");
        buffer = buffer.slice(newline + 1);
        if (line === "" && fields.length) {
          onRoom(JSON.parse(fields.join("\n")) as Room);
          fields = [];
        } else if (line.startsWith("data:")) {
          fields.push(line.slice(line.startsWith("data: ") ? 6 : 5));
        }
        newline = buffer.indexOf("\n");
      }
    }
  } finally {
    reader.releaseLock();
  }
}

export function subscribeToLobby(
  code: string,
  key: string,
  { onRoom, onOffline, onUnavailable }: LobbyCallbacks,
) {
  let active = true;
  let controller: AbortController | undefined;
  let retry: ReturnType<typeof setTimeout> | undefined;
  let retryDelay = minRetryDelay;

  async function connect() {
    const attempt = new AbortController();
    controller = attempt;
    let connectedAt: number | undefined;
    let timeout = setTimeout(() => attempt.abort(), connectTimeout);
    function refreshTimeout() {
      clearTimeout(timeout);
      timeout = setTimeout(() => attempt.abort(), streamTimeout);
    }
    try {
      const response = await fetch("/api/game/stream", {
        method: "POST",
        headers: {
          Accept: "text/event-stream",
          "Content-Type": "application/json",
        },
        body: JSON.stringify({ code, key }),
        signal: attempt.signal,
      });
      if (response.status === 403 || response.status === 404) {
        const body = (await response.json().catch(() => null)) as {
          error?: string;
        } | null;
        if (active && !attempt.signal.aborted) {
          close();
          onUnavailable(body?.error || "Лобби недоступно");
        }
        return;
      }
      if (
        !response.ok ||
        !response.headers
          .get("Content-Type")
          ?.startsWith("text/event-stream") ||
        !response.body
      )
        return;
      await readRooms(
        response.body,
        () => {
          if (connectedAt !== undefined) refreshTimeout();
        },
        (room) => {
          if (!active || attempt.signal.aborted) return;
          if (room?.code !== code || !Number.isInteger(room.rev) || !room.game)
            throw Error("Invalid lobby event");
          if (connectedAt === undefined) {
            connectedAt = performance.now();
            refreshTimeout();
          }
          onRoom(room);
        },
      );
    } catch {
      // A disconnected or invalid stream is retried below.
    } finally {
      clearTimeout(timeout);
      attempt.abort();
      controller = undefined;
      if (active) {
        onOffline();
        if (
          connectedAt !== undefined &&
          performance.now() - connectedAt >= 25_000
        )
          retryDelay = minRetryDelay;
        if (navigator.onLine) {
          retry = setTimeout(() => {
            retry = undefined;
            wake();
          }, retryDelay);
          retryDelay = Math.min(retryDelay * 2, maxRetryDelay);
        }
      }
    }
  }

  function wake() {
    if (active && navigator.onLine && !controller && retry === undefined)
      void connect();
  }

  function onVisibilityChange() {
    if (!document.hidden) wake();
  }

  function onNetworkOffline() {
    clearTimeout(retry);
    retry = undefined;
    controller?.abort();
    onOffline();
  }

  function close() {
    active = false;
    clearTimeout(retry);
    controller?.abort();
    document.removeEventListener("visibilitychange", onVisibilityChange);
    window.removeEventListener("online", wake);
    window.removeEventListener("offline", onNetworkOffline);
  }

  document.addEventListener("visibilitychange", onVisibilityChange);
  window.addEventListener("online", wake);
  window.addEventListener("offline", onNetworkOffline);
  if (navigator.onLine) wake();
  else onOffline();

  return {
    close,
    reconnect() {
      if (controller) controller.abort();
      else wake();
    },
  };
}
