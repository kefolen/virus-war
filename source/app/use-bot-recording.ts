import { useCallback, useEffect, useRef, useState } from "react";
import type { Side } from "../lib/game";

export type BotKind =
  | "cached-reach"
  | "opening-exact-captures"
  | "opening-wide-combined"
  | "alpha-beta"
  | "hybrid"
  | "cnn";
export type BotEvent = { side: Side } & (
  { action: "move"; at: number } | { action: "pass" | "undo" | "resign" }
);
export type BotRecording = {
  id: string;
  bot: BotKind;
  humanSide: Side;
  startedAt: string;
  status: "playing" | "restarted" | "abandoned";
  events: BotEvent[];
};

const pendingPrefix = "vwar:bot-recording:";

export function startBotRecording(bot: BotKind, humanSide: Side): BotRecording {
  return {
    id: crypto.randomUUID(),
    bot,
    humanSide,
    startedAt: new Date().toISOString(),
    status: "playing",
    events: [],
  };
}

export function useBotRecording(
  enabled: boolean,
  recording: BotRecording | undefined,
  finished: boolean,
) {
  const last = useRef<
    { recording: BotRecording; finished: boolean } | undefined
  >(undefined);
  const pending = useRef(new Map<string, string>());
  const failures = useRef(new Set<string>());
  const [failed, setFailed] = useState(false);

  const post = useCallback(async (key: string, body: string) => {
    try {
      const result = await fetch("/api/bot/recordings", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body,
        keepalive: true,
      });
      if (!result.ok) throw Error("Recording request failed");
      if (pending.current.get(key) !== body) return;
      pending.current.delete(key);
      try {
        if (localStorage.getItem(key) === body) localStorage.removeItem(key);
      } catch {}
      failures.current.delete(key);
      setFailed(failures.current.size > 0);
    } catch {
      if (pending.current.get(key) !== body) return;
      failures.current.add(key);
      setFailed(true);
    }
  }, []);

  const retry = useCallback(() => {
    for (const [key, body] of pending.current) void post(key, body);
  }, [post]);

  useEffect(() => {
    if (!enabled) return;
    try {
      for (const key of Object.keys(localStorage)) {
        if (!key.startsWith(pendingPrefix) || pending.current.has(key))
          continue;
        const body = localStorage.getItem(key);
        if (body) pending.current.set(key, body);
      }
    } catch {}
    retry();
    window.addEventListener("online", retry);
    return () => window.removeEventListener("online", retry);
  }, [enabled, retry]);

  useEffect(() => {
    if (!enabled) return;
    const previous = last.current;
    last.current = recording ? { recording, finished } : undefined;
    function enqueue(snapshot: BotRecording) {
      const key = pendingPrefix + snapshot.id;
      const body = JSON.stringify(snapshot);
      pending.current.set(key, body);
      try {
        localStorage.setItem(key, body);
      } catch {}
      void post(key, body);
    }
    if (
      previous &&
      !previous.finished &&
      previous.recording.id !== recording?.id
    ) {
      enqueue({
        ...previous.recording,
        status: recording ? "restarted" : "abandoned",
      });
    }
    if (recording && previous?.recording !== recording) enqueue(recording);
  }, [enabled, recording, finished, post]);

  return { failed, retry };
}
