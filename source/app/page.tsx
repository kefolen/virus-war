import { isSnowSeason } from "../lib/season";
import { subscribeToLobby } from "../lib/lobby-stream";
import {
  startBotRecording,
  useBotRecording,
  type BotEvent,
  type BotKind,
  type BotRecording,
} from "./use-bot-recording";
import { useNotes } from "./use-notes";
import { useEffect, useRef, useState, type ReactNode } from "react";
import {
  Volume2,
  VolumeX,
  BookOpen,
  Plus,
  UsersRound,
  LogIn,
  X,
  Copy,
  Link2,
  Share2,
  House,
  RotateCcw,
  Undo2,
  SkipForward,
  Check,
  Circle,
  LoaderCircle,
  Play,
  WifiOff,
  Lightbulb,
  Flag,
  Clock3,
  Settings2,
  Bot,
} from "lucide-react";
import {
  apply,
  initial,
  rematch,
  seriesScore,
  scoreText,
  legal,
  reach,
  coords,
  viewIndex,
  symbols,
  other,
  files,
  ticking,
  timeLeft,
  timeLabel,
  validControl,
  type Game,
  type Control,
  type Side,
  type Room,
  type Command,
} from "../lib/game";

type Popup =
  | "join"
  | "rules"
  | "exit"
  | "restart"
  | "pass"
  | "clock"
  | "resign"
  | "bot"
  | null;
type ClientRoom = Room & { recording?: BotRecording };
const defaultBot = "cached-reach";
const botOptions: Record<
  BotKind,
  { name: string; detail: string; budgetMs?: number }
> = {
  [defaultBot]: {
    name: "Альфа-бета с кэшированием",
    detail: "Основная версия",
  },
  "opening-exact-captures": {
    name: "Точный первый контакт",
    detail: "До 10 с на ход",
  },
  "opening-wide-combined": {
    name: "Широкий дебют",
    detail: "Обычно до 0,5 с · на сложном ходу до 2,5 с",
  },
  "alpha-beta": { name: "Альфа-бета", detail: "До 1 с на ход", budgetMs: 1000 },
  hybrid: { name: "Гибрид", detail: "25 мс", budgetMs: 25 },
  cnn: { name: "CNN", detail: "top-8", budgetMs: 25 },
};
const botKinds = Object.keys(botOptions) as BotKind[];
type Sound = "tap" | "capture" | "start" | "result";
let ctx: AudioContext | undefined;
function play(kind: Sound = "tap") {
  try {
    ctx ??= new AudioContext();
    if (ctx.state === "suspended") void ctx.resume();
    const ac = ctx;
    const notes = {
      tap: [520],
      capture: [300, 185],
      start: [440, 660],
      result: [392, 494, 587, 784],
    };
    notes[kind].forEach((hz, i) => {
      const osc = ac.createOscillator(),
        gain = ac.createGain(),
        t = ac.currentTime + i * 0.095;
      osc.type = "sine";
      osc.frequency.setValueAtTime(hz, t);
      osc.frequency.exponentialRampToValueAtTime(hz * 1.14, t + 0.07);
      gain.gain.setValueAtTime(0.001, t);
      gain.gain.exponentialRampToValueAtTime(0.082, t + 0.008);
      gain.gain.exponentialRampToValueAtTime(0.001, t + 0.18);
      osc.connect(gain);
      gain.connect(ac.destination);
      osc.start(t);
      osc.stop(t + 0.2);
    });
  } catch {}
}
const temp = new Map<string, string>();
function save(name: string, value: string) {
  temp.set(name, value);
  try {
    localStorage.setItem("vwar:" + name, value);
  } catch {}
}
function read(name: string) {
  try {
    return temp.get(name) ?? localStorage.getItem("vwar:" + name) ?? "";
  } catch {
    return temp.get(name) ?? "";
  }
}
function secondSeat(code: string) {
  try {
    return sessionStorage.getItem("vwar:second:" + code) === "yes";
  } catch {
    return false;
  }
}
function normalize(v: string) {
  const ru = "ЙЦУКЕНГШЩЗХЪФЫВАПРОЛДЖЭЯЧСМИТЬБЮ",
    en = "QWERTYUIOP[]ASDFGHJKL;'ZXCVBNM,.";
  return Array.from(v.toUpperCase())
    .map((c) => en[ru.indexOf(c)] || c)
    .join("")
    .replace(/[^A-Z0-9]/g, "")
    .slice(0, 6);
}
let serverOffset = 0;

function PlayerClock({ game, side }: { game: Game; side: Side }) {
  const [stamp, setStamp] = useState(() => Date.now() + serverOffset);
  const active = ticking(game) && game.turn === side;
  useEffect(() => {
    setStamp(Date.now() + serverOffset);
    if (!active) return;
    const id = setInterval(() => setStamp(Date.now() + serverOffset), 150);
    return () => clearInterval(id);
  }, [active, game.clock?.since]);
  const secs = Math.ceil(timeLeft(game, side, stamp) / 1000);
  const label =
    String(Math.floor(secs / 60)).padStart(2, "0") +
    ":" +
    String(secs % 60).padStart(2, "0");
  return (
    <time
      role="timer"
      className={
        "timer" +
        (active ? " running" : "") +
        (active && secs <= 15 ? " urgent" : "")
      }
      aria-label={symbols[side] + ", осталось " + label}
    >
      {label}
    </time>
  );
}

function ClockSettings({
  value,
  onApply,
  close,
}: {
  value?: Control;
  onApply: (v: Control | null) => void;
  close: () => void;
}) {
  const [minutes, setMinutes] = useState(String(value?.minutes ?? 5));
  const [bonus, setBonus] = useState(String(value?.increment ?? 3));
  const next = { minutes: Number(minutes), increment: Number(bonus) };
  const valid = validControl(next) && minutes !== "" && bonus !== "";
  return (
    <Modal title="Контроль времени" close={close}>
      <p>
        Первый ход каждого игрока проходит без отсчёта и прибавки. Дальше за ход
        из трёх действий начисляется добавка.
      </p>
      <div className="presets">
        {[
          [3, 2],
          [5, 3],
          [10, 5],
          [15, 10],
        ].map(([m, b]) => (
          <button
            key={m}
            className="icon"
            aria-pressed={valid && m === next.minutes && b === next.increment}
            onClick={() => {
              setMinutes(String(m));
              setBonus(String(b));
            }}
          >
            {m} + {b}
          </button>
        ))}
      </div>
      <form
        onSubmit={(e) => {
          e.preventDefault();
          if (valid) onApply(next);
        }}
      >
        <div className="duration">
          <label>
            Минут на игрока
            <input
              type="number"
              inputMode="numeric"
              min="1"
              max="180"
              required
              value={minutes}
              onChange={(e) => setMinutes(e.target.value)}
            />
          </label>
          <label>
            Секунд за ход
            <input
              type="number"
              inputMode="numeric"
              min="0"
              max="60"
              required
              value={bonus}
              onChange={(e) => setBonus(e.target.value)}
            />
          </label>
        </div>
        {!valid && (
          <p className="error">От 1 до 180 минут и от 0 до 60 секунд.</p>
        )}
        <button className="btn primary" disabled={!valid}>
          <Check />
          Сохранить
        </button>
      </form>
      <button
        className="plain"
        onClick={() => (value ? onApply(null) : close())}
      >
        Без таймера
      </button>
    </Modal>
  );
}

type Offer = Control & { rev: number; second: boolean; code: string };
type LobbySeat = { code: string; key: string; serverTime?: number };

function syncClock(seat: LobbySeat, serverTime?: number) {
  if (serverTime === undefined || serverTime <= (seat.serverTime ?? 0)) return;
  seat.serverTime = serverTime;
  serverOffset = serverTime - Date.now();
}

async function request(data: object): Promise<Room> {
  const abort = new AbortController();
  const id = setTimeout(() => abort.abort(), 9000);
  try {
    const response = await fetch("/api/game", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(data),
      signal: abort.signal,
    });
    const result = (await response.json()) as Room & {
      error?: string;
      current?: Room;
      offer?: Offer;
    };
    if (!response.ok)
      throw Object.assign(new Error(result.error || "Ошибка сервера"), {
        status: response.status,
        current: result.current,
        offer: result.offer,
        serverTime: result.serverTime,
      });
    return result;
  } finally {
    clearTimeout(id);
  }
}

async function requestBotTurn(
  game: Game,
  bot: BotKind,
  signal: AbortSignal,
): Promise<{ game: Game; events: BotEvent[] }> {
  const { board, turn, steps, passed } = game;
  const response = await fetch("/api/bot", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({
      bot,
      board,
      turn,
      steps,
      passed,
      budgetMs: botOptions[bot].budgetMs,
    }),
    signal,
  });
  if (!response.ok) throw Error("Bot request failed");
  const result = (await response.json()) as { actions?: unknown };
  if (
    !Array.isArray(result.actions) ||
    !result.actions.length ||
    result.actions.length > 3 - steps
  )
    throw Error("Invalid bot turn");
  let next = game;
  const events: BotEvent[] = [];
  for (const at of result.actions) {
    if (!Number.isInteger(at) || at < -1 || at >= 100)
      throw Error("Invalid bot action");
    const event: BotEvent =
      at === -1
        ? { side: turn, action: "pass" }
        : { side: turn, action: "move", at };
    next = apply(next, turn, event);
    events.push(event);
  }
  if (!next.outcome && next.turn === turn) throw Error("Incomplete bot turn");
  return { game: next, events };
}

function Mascot({ side }: { side: Side }) {
  return <span aria-hidden className={"mascot m" + side} />;
}
function Mark({ side }: { side: Side }) {
  return side === 1 ? (
    <X className="cross" strokeWidth={4.6} />
  ) : (
    <Circle className="ring" strokeWidth={4.4} />
  );
}
function Modal({
  title,
  children,
  close,
}: {
  title: string;
  children: ReactNode;
  close?: () => void;
}) {
  const ref = useRef<HTMLDialogElement>(null);
  useEffect(() => {
    const el = ref.current!;
    el.showModal();
    el.querySelector<HTMLInputElement>(
      "input[type=text],input:not([type])",
    )?.focus();
    return () => el.close();
  }, []);
  return (
    <dialog
      ref={ref}
      aria-label={title}
      onCancel={(e) => {
        e.preventDefault();
        close?.();
      }}
      onClick={(e) => {
        if (e.target === ref.current) close?.();
      }}
    >
      <div className="pane">
        {close && (
          <button className="icon close" onClick={close} aria-label="Закрыть">
            <X />
          </button>
        )}
        <h2>{title}</h2>
        {children}
      </div>
    </dialog>
  );
}
function BotSettings({
  profiles,
  close,
  onStart,
}: {
  profiles: BotKind[];
  close: () => void;
  onStart: (bot: BotKind, side: Side) => void;
}) {
  const preferredBot = profiles[0];
  const [bot, setBot] = useState<BotKind>(preferredBot);
  const [side, setSide] = useState("1");
  return (
    <Modal title="Сыграть с ботом" close={close}>
      <form
        onSubmit={(e) => {
          e.preventDefault();
          onStart(
            bot,
            side === "random"
              ? Math.random() < 0.5
                ? 1
                : 2
              : side === "1"
                ? 1
                : 2,
          );
        }}
      >
        <fieldset className="botChoices">
          <legend>Соперник</legend>
          {profiles.map((kind) => (
            <label
              key={kind}
              className={kind === preferredBot ? "featuredBot" : undefined}
            >
              <input
                type="radio"
                name="bot"
                value={kind}
                checked={bot === kind}
                onChange={() => setBot(kind)}
              />
              <span>
                {botOptions[kind].name}
                <small>{botOptions[kind].detail}</small>
              </span>
            </label>
          ))}
        </fieldset>
        <fieldset className="botChoices botColors">
          <legend>Ваш цвет</legend>
          {[
            ["1", "Крестики"],
            ["2", "Нолики"],
            ["random", "Случайно"],
          ].map(([value, label]) => (
            <label key={value}>
              <input
                type="radio"
                name="bot-color"
                value={value}
                checked={side === value}
                onChange={() => setSide(value)}
              />
              <span>{label}</span>
            </label>
          ))}
        </fieldset>
        <button className="btn primary">
          <Play />
          Начать игру
        </button>
      </form>
    </Modal>
  );
}
function Rules() {
  return (
    <div className="rules">
      <p>
        <b>Цель</b> — уничтожить все живые знаки соперника.
      </p>
      <p>
        <b>Начало.</b> Первыми ходят крестики. Первый знак крестиков{" "}
        <Mark side={1} /> ставят в A1, ноликов <Mark side={2} /> — в J10. Первый
        знак в углу считается первым действием. В сетевом лобби цвета
        определяются жребием, и каждый видит свой стартовый угол слева внизу.
      </p>
      <p>
        <b>Три действия за ход.</b> Коснитесь подсвеченной пустой клетки, чтобы
        поставить знак. Нажмите на доступный знак соперника, чтобы уничтожить
        его. Действия можно сочетать в любом порядке.
      </p>
      <div
        className="example"
        aria-label="Цепочка от живого крестика через две захваченные клетки к доступной клетке"
      >
        <span>
          <Mark side={1} />
        </span>
        <span className="dead s1">
          <Mark side={2} />
        </span>
        <span className="dead s1">
          <Mark side={2} />
        </span>
        <span className="dot s1" />
      </div>
      <p>
        <b>Вернуть ход.</b> После первого или второго действия нажмите «Вернуть
        ход», чтобы отменить последнее действие. Можно отменить оба по очереди.
        Потраченное время не возвращается. После передачи хода сопернику или
        завершения партии отмена недоступна.
      </p>
      <p>
        <b>Цепочки.</b> Рост идёт в восьми направлениях, в том числе по
        диагонали. Захваченные клетки окрашены в цвет захватившего их игрока. От
        них тоже можно ходить, пока по цепочке есть связь с живым знаком этого
        игрока. Повторно занять или захватить их нельзя.
      </p>
      <p>
        <b>Пропуск и ничья.</b> Пропустить можно только весь ход, до первого
        действия. Если доступных действий нет, пропустите ход. Два пропуска
        подряд дают ничью. Если продолжить начатый ход невозможно, игра передаст
        ход автоматически.
      </p>
      <p>
        <b>Счёт серии.</b> Слева очки крестиков, справа очки ноликов. Победа
        приносит 1 очко, ничья — по 0,5 каждому. За поражение и перезапуск
        незавершённой партии очков нет. Реванш сохраняет счёт. В новом лобби он
        начинается с нуля.
      </p>
      <p>
        <b>Шахматные часы.</b> В лобби можно включить таймер. Первый ход каждого
        игрока проходит без отсчёта и прибавки. Пропуск тоже завершает ход. В
        режиме 5 + 3 у каждого есть 5 минут на партию. Начиная со второго хода
        каждого игрока, три действия приносят ещё 3 секунды. Пропуск и неполный
        ход не дают добавки. Если время вышло, побеждает соперник. После запуска
        часы идут даже при выходе из игры и во время обсуждения рестарта. Кнопка
        «+15 с» у часов соперника добавляет ему 15 секунд и не тратит ваше
        время.
      </p>
      <p>
        <b>Пометки.</b> Нажмите карандаш. Касание выделяет границы клетки,
        движение от одной клетки до другой рисует стрелку. Выберите цвет внизу.
        Повторите жест, чтобы убрать пометку. Кнопка «Готово» возвращает к игре.
        Время продолжает идти.
      </p>
      <p>
        На компьютере можно сразу рисовать правой кнопкой мыши. По умолчанию
        цвет зелёный, с Shift — красный, с Alt — синий, с Shift и Alt — жёлтый.
        В сети пометки видны только вам. Рамки сохраняются в этом браузере для
        этого лобби до ручного удаления. Стрелки исчезают после вашего хода.
      </p>
      <p>
        <b>Сдача.</b> Нажмите «Сдаться» и подтвердите решение. В сети это можно
        сделать даже во время хода соперника. На одном экране сдаётся тот, кто
        сейчас ходит.
      </p>
    </div>
  );
}

function Series({ game }: { game: Game }) {
  const [x, o] = seriesScore(game);
  return (
    <span
      className="series"
      role="status"
      aria-label={"Счёт серии. Крестики " + x + ", нолики " + o}
      title="Счёт серии"
    >
      <Mark side={1} />
      <span className="points">
        <b>{scoreText(x)}</b>:<b>{scoreText(o)}</b>
      </span>
      <Mark side={2} />
    </span>
  );
}

function Snow() {
  const [snow, setSnow] = useState(false);
  useEffect(() => {
    let timer: ReturnType<typeof setTimeout>;
    const refresh = () => {
      clearTimeout(timer);
      const now = new Date();
      setSnow(isSnowSeason(now));
      const midnight = new Date(now);
      midnight.setHours(24, 0, 0, 0);
      timer = setTimeout(refresh, midnight.getTime() - now.getTime() + 50);
    };
    refresh();
    document.addEventListener("visibilitychange", refresh);
    return () => {
      clearTimeout(timer);
      document.removeEventListener("visibilitychange", refresh);
    };
  }, []);
  if (!snow) return null;
  return (
    <div className="snowfall" aria-hidden="true">
      {Array.from({ length: 80 }, (_, i) => {
        const seconds = 13 + ((i * 31) % 97) / 7;
        const size = 2 + ((i * 13) % 11) * 0.29;
        return (
          <span
            key={i}
            style={{
              left: ((i * 61.8034 + 1.6) % 100) + "%",
              width: size + "px",
              opacity: 0.25 + ((i * 23) % 39) / 100,
              animationDuration: seconds + "s",
              animationDelay: (-seconds * ((i * 41 + 23) % 97)) / 97 + "s",
            }}
          />
        );
      })}
    </div>
  );
}

function Background() {
  return (
    <div className="sky" aria-hidden>
      <div className="dust" />
      {Array.from({ length: 26 }, (_, i) => (
        <i
          key={i}
          className={i % 4 === 0 ? "star" : i % 4 === 1 ? "spore" : "bubble"}
          style={{
            left: ((i * 37 + 3) % 101) + "%",
            top: ((i * 53 + 7) % 103) + "%",
            width:
              (i % 4 === 1 ? 52 + (i % 6) * 12 : 8 + ((i * 7) % 25)) + "px",
            animationDelay: -i * 0.71 + "s",
          }}
        />
      ))}
      <div className="mist" />
      <Snow />
    </div>
  );
}

export default function GamePage() {
  const [room, setRoom] = useState<ClientRoom | null>(null);
  const [popup, open] = useState<Popup>(null);
  const [code, setCode] = useState("");
  const [offer, setOffer] = useState<Offer | null>(null);
  const [resume, setResume] = useState("");
  const [sound, setSound] = useState(true);
  const [hints, setHints] = useState(true);
  const [busy, setBusy] = useState(false);
  const [offline, setOffline] = useState(false);
  const [message, setMessage] = useState("");
  const [copied, setCopied] = useState("");
  const [error, setError] = useState("");
  const [canShare, setCanShare] = useState(false);
  const [manual, setManual] = useState("");
  const [review, setReview] = useState(false);
  const [botProfiles, setBotProfiles] = useState<BotKind[]>([]);
  const botsAvailable = botProfiles.length > 0;
  const [failedBotGame, setFailedBotGame] = useState<Game | null>(null);
  const [botRetry, setBotRetry] = useState(0);
  const lock = useRef(false);
  const seat = useRef<LobbySeat | null>(null);
  const lobbyUpdates = useRef<ReturnType<typeof subscribeToLobby> | null>(null);
  const notice = useRef<ReturnType<typeof setTimeout> | undefined>(undefined);
  const copyTimer = useRef<ReturnType<typeof setTimeout> | undefined>(
    undefined,
  );
  const last = useRef<Room | null>(null);
  const local = room?.code === "local";
  const botMatch = room?.code === "bot";
  const bot = room?.recording?.bot ?? defaultBot;
  const lobby = seat.current?.code === room?.code ? seat.current : null;
  const g = room?.game;
  const viewSide = local ? 1 : (room?.side ?? 1);
  const notes = useNotes(room?.code, g?.round, g?.turn, room?.side);
  const mine = !!room && (local || room.side === room.game.turn);
  const botTurn = botMatch && !mine && !g?.outcome;
  const botFailed = botTurn && failedBotGame === g;
  const { failed: recordingFailed, retry: retryRecording } = useBotRecording(
    botsAvailable,
    room?.recording,
    !!g?.outcome,
  );
  const notify = (s: string) => {
    clearTimeout(notice.current);
    setMessage(s);
    notice.current = setTimeout(() => setMessage(""), 3000);
  };
  function show(p: Popup) {
    setOffer(null);
    setError("");
    setMessage("");
    open(p);
  }
  function setPath(value: string) {
    history.replaceState(
      null,
      "",
      value ? "?room=" + value : location.pathname,
    );
  }
  function home() {
    seat.current = null;
    setPath("");
    setRoom(null);
    show(null);
    setCode("");
    setOffline(false);
    setReview(false);
    setManual("");
    setFailedBotGame(null);
  }
  function update(r: Room, lobby: LobbySeat) {
    if (seat.current !== lobby || r.code !== lobby.code) return;
    syncClock(lobby, r.serverTime);
    setRoom((prev) =>
      seat.current === lobby && prev?.code === r.code && prev.rev < r.rev
        ? r
        : prev,
    );
  }
  function leaveUnavailableLobby(lobby: LobbySeat, message: string) {
    if (seat.current !== lobby) return;
    home();
    save("last", "");
    setResume("");
    notify(message);
  }
  async function enter(
    action: "create" | "join",
    value = "",
    second = action === "join" && secondSeat(value),
    acceptRev?: number,
  ) {
    if (lock.current) return;
    lock.current = true;
    setBusy(true);
    setError("");
    setMessage("");
    try {
      const prefix = second ? "guest:" : "key:";
      const key = (value && read(prefix + value)) || crypto.randomUUID();
      if (value) save(prefix + value, key);
      const r = await request({ action, code: value, key, acceptRev });
      const lobby = { code: r.code, key };
      syncClock(lobby, r.serverTime);
      seat.current = lobby;
      save(prefix + r.code, key);
      if (action === "create") save("host:" + r.code, "yes");
      try {
        sessionStorage.setItem("vwar:second:" + r.code, second ? "yes" : "no");
      } catch {}
      save("last", r.code);
      setResume(r.code);
      setRoom(r);
      setPath(r.code);
      show(null);
      setOffline(false);
      setReview(false);
    } catch (e: any) {
      if (value && e.offer) {
        setCode(value);
        setOffer({ ...e.offer, second, code: value });
        open("join");
        return;
      }
      if (
        value &&
        !second &&
        [403, 404].includes(e.status) &&
        read("last") === value
      ) {
        save("last", "");
        setResume("");
      }
      const why = e.status
        ? e.message
        : "Нет связи с сервером. Попробуйте ещё раз";
      if (value) {
        setCode(value);
        open("join");
        setError(why);
      } else notify(why);
    } finally {
      setBusy(false);
      lock.current = false;
    }
  }
  function startLocal(saved = false) {
    seat.current = null;
    let r: Room | undefined;
    if (saved) {
      try {
        r = JSON.parse(read("local"));
      } catch {}
    }
    r ??= {
      game: local && g ? rematch(g) : initial(),
      side: 1,
      ready: true,
      rev: 1,
      code: "local",
    };
    setRoom(r);
    save("local", JSON.stringify(r));
    setPath("local");
    setReview(false);
    show(null);
  }
  function startBot(kind: BotKind, side: Side) {
    seat.current = null;
    setRoom({
      game: initial(),
      side,
      ready: true,
      rev: 1,
      code: "bot",
      recording: startBotRecording(kind, side),
    });
    setPath("");
    setOffline(false);
    setReview(false);
    setFailedBotGame(null);
    show(null);
  }
  useEffect(() => {
    setSound(read("sound") !== "off");
    setHints(read("hints") !== "off");
    setResume(read("last"));
    setCanShare(!!navigator.share);
    const value = new URLSearchParams(location.search).get("room");
    if (value === "local") startLocal(true);
    else if (value) {
      const id = normalize(value);
      const second = secondSeat(id);
      if (id.length === 6 && read((second ? "guest:" : "key:") + id))
        void enter("join", id, second);
      else {
        setCode(id);
        open("join");
      }
    }
  }, []);
  useEffect(() => {
    const controller = new AbortController();
    void fetch("/api/bot", {
      headers: { Accept: "application/json" },
      signal: controller.signal,
    })
      .then(async (response) => {
        if (
          !response.ok ||
          !response.headers.get("Content-Type")?.includes("application/json")
        )
          return;
        const status = (await response.json()) as {
          available?: boolean;
          profiles?: unknown[];
        };
        if (status?.available !== true || controller.signal.aborted) return;
        const profiles = status.profiles;
        setBotProfiles(
          Array.isArray(profiles)
            ? botKinds.filter((kind) => profiles.includes(kind))
            : [defaultBot],
        );
      })
      .catch(() => {});
    return () => controller.abort();
  }, []);
  useEffect(() => {
    if (!botTurn || !room?.recording) return;
    const recording = room.recording;
    const controller = new AbortController();
    let active = true;
    const timeout = setTimeout(() => controller.abort(), 30_000);
    void requestBotTurn(room.game, recording.bot, controller.signal)
      .then(({ game, events }) => {
        if (active)
          setRoom((current) =>
            current === room
              ? {
                  ...room,
                  game,
                  rev: room.rev + 1,
                  recording: {
                    ...recording,
                    events: [...recording.events, ...events],
                  },
                }
              : current,
          );
      })
      .catch(() => {
        if (active) setFailedBotGame(room.game);
      })
      .finally(() => clearTimeout(timeout));
    return () => {
      active = false;
      clearTimeout(timeout);
      controller.abort();
    };
  }, [botTurn, room, botRetry]);
  useEffect(() => {
    if (!lobby) return;
    const subscription = subscribeToLobby(lobby.code, lobby.key, {
      onRoom(r) {
        if (seat.current !== lobby) return;
        update(r, lobby);
        setOffline(false);
      },
      onOffline() {
        if (seat.current === lobby) setOffline(true);
      },
      onUnavailable(message) {
        leaveUnavailableLobby(lobby, message);
      },
    });
    lobbyUpdates.current = subscription;
    return () => {
      subscription.close();
      lobbyUpdates.current = null;
    };
  }, [lobby]);
  useEffect(() => {
    const prev = last.current;
    last.current = room;
    if (!room) return;
    const current = room.game;
    if (
      prev?.game.round === current.round &&
      current.clock?.gifts &&
      !current.outcome
    ) {
      const changes = current.clock.gifts.map(
        (n, i) => n - (prev.game.clock?.gifts?.[i] ?? 0),
      );
      const received = changes[room.side - 1],
        sent = changes[other(room.side) - 1];
      if (received > 0) notify("Соперник добавил вам " + 15 * received + " с");
      else if (sent > 0) notify("Сопернику добавлено " + 15 * sent + " с");
    }
    if (
      !prev ||
      (!prev.ready && room.ready) ||
      prev.game.round !== current.round
    ) {
      setReview(false);
      open(null);
      if (sound && room.ready) play("start");
    } else if (current.outcome && !prev.game.outcome) {
      open(null);
      if (sound) play("result");
    } else if (current.restart !== prev.game.restart) {
      open(null);
      if (!current.restart && prev.game.restart === room.side)
        notify("Продолжаем партию");
    } else if (
      sound &&
      current.board.some((v, i) => v !== prev.game.board[i])
    ) {
      play(
        current.board.some((v, i) => v < 0 && prev.game.board[i] !== v)
          ? "capture"
          : "tap",
      );
    }
  }, [room]);
  async function act(cmd: Command) {
    if (!room || lock.current) return;
    show(null);
    if (botMatch && room.recording) {
      const id = room.recording.id;
      const recording =
        cmd.action === "restart" ? startBotRecording(bot, room.side) : null;
      setRoom((current) => {
        if (current?.recording?.id !== id) return current;
        if (recording)
          return {
            ...current,
            rev: current.rev + 1,
            game: rematch(current.game),
            recording,
          };
        if (
          current.game.outcome ||
          (cmd.action !== "resign" && (current !== room || !mine))
        )
          return current;
        let event: BotEvent;
        if (cmd.action === "move" && typeof cmd.at === "number")
          event = { side: current.side, action: "move", at: cmd.at };
        else if (
          cmd.action === "pass" ||
          cmd.action === "undo" ||
          cmd.action === "resign"
        )
          event = { side: current.side, action: cmd.action };
        else return current;
        return {
          ...current,
          rev: current.rev + 1,
          game: apply(current.game, current.side, event),
          recording: {
            ...current.recording,
            events: [...current.recording.events, event],
          },
        };
      });
      return;
    }
    if (local) {
      if (cmd.action === "restart") {
        startLocal();
        return;
      }
      const next = {
        ...room,
        rev: room.rev + 1,
        game: apply(room.game, room.game.turn, cmd),
      };
      save("local", JSON.stringify(next));
      setRoom(next);
      return;
    }
    if (!lobby) return;
    lock.current = true;
    setBusy(true);
    try {
      const gift =
        cmd.action === "gift"
          ? {
              round: room.game.round,
              gifts: room.game.clock?.gifts?.[other(room.side) - 1] ?? 0,
            }
          : {};
      const r = await request({
        ...cmd,
        ...gift,
        code: room.code,
        key: lobby.key,
        rev: room.rev,
      });
      update(r, lobby);
    } catch (e: any) {
      if (seat.current !== lobby) return;
      if (e.status === 403 || e.status === 404) {
        leaveUnavailableLobby(lobby, e.message);
        return;
      }
      syncClock(lobby, e.serverTime);
      if (e.current) update(e.current, lobby);
      notify(e.status ? e.message : "Связь прервалась. Обновляем поле…");
      if (!e.status) {
        setOffline(true);
        lobbyUpdates.current?.reconnect();
      }
    } finally {
      lock.current = false;
      setBusy(false);
    }
  }
  async function invite(kind: string) {
    if (!room) return;
    const url = new URL("/", location.origin);
    url.searchParams.set("room", room.code);
    const inviteUrl = url.href;
    const value = kind === "code" ? room.code : inviteUrl;
    try {
      if (kind === "share" && navigator.share) {
        await navigator.share({
          title: "Война вирусов",
          text: "Давай сыграем! Лобби " + room.code,
          url: inviteUrl,
        });
        return;
      }
      await navigator.clipboard.writeText(value);
      setCopied(kind);
      clearTimeout(copyTimer.current);
      copyTimer.current = setTimeout(() => setCopied(""), 2000);
    } catch (e: any) {
      if (e.name !== "AbortError") setManual(value);
    }
  }
  const options = g ? legal(g) : new Set<number>();
  const openingCell = coords(g?.turn === 2 ? 99 : 0);
  const live = g ? [reach(g.board, 1).sources, reach(g.board, 2).sources] : [];
  const result = g?.outcome;
  const blocked = !!g && !result && options.size === 0;
  const liveOffer = !!(g?.restart && g.clock && !result);
  const playable =
    room?.ready &&
    mine &&
    !busy &&
    !offline &&
    !result &&
    (!g?.restart || liveOffer);
  const explanation =
    result === "draw"
      ? "Оба игрока пропустили ход."
      : result
        ? g?.reason === "timeout"
          ? "У " +
            (result === 1 ? "ноликов" : "крестиков") +
            " закончилось время."
          : g?.reason === "resign"
            ? symbols[other(result)] + " сдались."
            : g?.board.includes(other(result))
              ? symbols[other(result)] + " остались без доступных действий."
              : "У " +
                (result === 1 ? "ноликов" : "крестиков") +
                " не осталось живых знаков."
        : "";

  const title =
    result === "draw"
      ? "Ничья!"
      : result
        ? local
          ? "Победили " + symbols[result].toLowerCase() + "!"
          : result === room?.side
            ? "Вы победили!"
            : botMatch
              ? "Бот победил"
              : "Победил соперник"
        : "";
  const close = () => {
    if (!busy) {
      if (popup === "join") setPath("");
      show(null);
    }
  };
  const soundButton = (
    <button
      className="icon"
      aria-label={sound ? "Выключить звук" : "Включить звук"}
      aria-pressed={sound}
      onClick={() => {
        if (!sound) play();
        save("sound", sound ? "off" : "on");
        setSound(!sound);
      }}
    >
      {sound ? <Volume2 /> : <VolumeX />}
    </button>
  );
  const ruleButton = (
    <button
      className="icon textIcon"
      onClick={() => show("rules")}
      aria-label="Правила"
    >
      <BookOpen />
      <span>Правила</span>
    </button>
  );
  const retrySave = recordingFailed && (
    <button className="plain retryBot" onClick={retryRecording}>
      Повторить сохранение записи
    </button>
  );

  return (
    <main className={room?.ready ? "playing" : room ? "waiting" : "menu"}>
      <Background />
      <header>
        {room ? (
          <button
            className="icon"
            onClick={() => show("exit")}
            aria-label="В меню"
          >
            <House />
          </button>
        ) : (
          soundButton
        )}
        {room && (
          <div className="roomName">
            <span className="roomCaption">
              {botMatch
                ? "Игра с ботом"
                : local
                  ? "На одном экране"
                  : "Лобби " + room.code}
            </span>
            {room.ready && <Series game={room.game} />}
          </div>
        )}
        <nav>
          {room && soundButton}
          {ruleButton}
        </nav>
      </header>
      {!room ? (
        <section className="stage">
          <div className="rivals">
            <Mascot side={1} />
            <Mascot side={2} />
          </div>
          <h1>
            <span>Война</span> <span>вирусов</span>
          </h1>
          <div className="actions">
            <button
              className="btn primary"
              disabled={busy}
              onClick={() => enter("create")}
            >
              {busy ? <LoaderCircle className="spin" /> : <Plus />}Создать лобби
            </button>
            <button
              className="btn secondary"
              disabled={busy}
              onClick={() => {
                setCode("");
                show("join");
              }}
            >
              <LogIn />
              Войти по коду
            </button>
            {botsAvailable && (
              <button
                className="plain"
                disabled={busy}
                onClick={() => show("bot")}
              >
                <Bot />
                Сыграть с ботом
              </button>
            )}
            {botsAvailable && (
              <a className="plain recordingLink" href="/recordings">
                Записи партий
              </a>
            )}
            <button
              className="plain"
              disabled={busy}
              onClick={() => startLocal()}
            >
              <UsersRound />
              На одном экране
            </button>
            {resume && (
              <button
                className="resume"
                disabled={busy}
                onClick={() => enter("join", resume)}
              >
                Вернуться в лобби {resume}
              </button>
            )}
          </div>
        </section>
      ) : !room.ready ? (
        <section className="lobby">
          <div className="duo">
            <Mascot side={1} />
            <Mascot side={2} />
          </div>
          <h2>
            Ждём соперника<span className="ellipsis">...</span>
          </h2>
          <p>Передайте другу код или ссылку</p>
          <button
            className="clockChoice"
            disabled={busy || offline}
            onClick={() => show("clock")}
            aria-label="Настроить контроль времени"
          >
            <Clock3 />
            <span>
              {room.game.clock ? timeLabel(room.game.clock) : "Без таймера"}
            </span>
            <Settings2 />
          </button>
          <button
            className="code"
            onClick={() => invite("code")}
            aria-label={"Скопировать код " + room.code}
          >
            {room.code}
            {copied === "code" ? <Check /> : <Copy />}
          </button>
          <button className="btn primary" onClick={() => invite("link")}>
            {copied === "link" ? <Check /> : <Link2 />}
            {copied === "link" ? "Ссылка скопирована" : "Скопировать ссылку"}
          </button>
          {canShare && (
            <button className="plain" onClick={() => invite("share")}>
              <Share2 />
              Поделиться
            </button>
          )}
          {manual && (
            <input
              aria-label="Ссылка или код"
              readOnly
              value={manual}
              onFocus={(e) => e.target.select()}
            />
          )}
          <p className="small">
            {room.game.clock
              ? "Первый ход каждого игрока без отсчёта и прибавки"
              : "Игра начнётся, когда друг войдёт в лобби"}
          </p>
        </section>
      ) : g ? (
        <section className={"match s" + g.turn}>
          <div className={g.clock ? "score timed" : "score"}>
            {([1, 2] as const).map((s) => (
              <div
                key={s}
                className={
                  "player s" + s + (g.turn === s && !result ? " current" : "")
                }
              >
                <Mascot side={s} />
                <div className="playerInfo">
                  <b>
                    {local
                      ? symbols[s]
                      : s === room.side
                        ? "Вы"
                        : botMatch
                          ? botOptions[bot].name
                          : "Соперник"}
                  </b>
                  <span>
                    <span className="playerCount">
                      <Mark side={s} />
                      {g.board.filter((v) => v === s).length}
                    </span>
                    {g.clock && <PlayerClock game={g} side={s} />}
                  </span>
                </div>
                {g.clock && !result && !local && s !== room.side && (
                  <button
                    className="giveTime"
                    aria-label="Добавить сопернику 15 секунд"
                    title="Добавить сопернику 15 секунд"
                    disabled={busy || offline}
                    onClick={() => act({ action: "gift" })}
                  >
                    +15 с
                  </button>
                )}
              </div>
            ))}
          </div>
          <div className="turn" aria-live="polite">
            {notes.toggle}
            <b className="turnLabel">
              {botTurn && !botFailed && (
                <LoaderCircle className="botSpinner spin" aria-hidden />
              )}
              {result
                ? title
                : local
                  ? "Ходят " + symbols[g.turn].toLowerCase()
                  : mine
                    ? "Ваш ход"
                    : botTurn
                      ? botFailed
                        ? "Бот не ответил"
                        : "Бот думает…"
                      : "Ход соперника"}
            </b>
            {!result && !blocked && (
              <div
                className="steps"
                aria-label={"Осталось действий: " + (3 - g.steps)}
              >
                {[0, 1, 2].map((n) => (
                  <i key={n} className={n < g.steps ? "used" : ""} />
                ))}
              </div>
            )}
          </div>
          <div
            className={"board" + (notes.drawing ? " drawing" : "")}
            aria-label="Игровое поле 10 на 10"
            {...notes.events}
          >
            {notes.overlay}
            {Array.from(files, (_, i) => (
              <span
                className="coord file"
                aria-hidden
                key={i}
                style={{ gridColumn: i + 2, gridRow: 11 }}
              >
                {files[viewIndex(i, viewSide) % 10]}
              </span>
            ))}
            {Array.from(files, (_, i) => (
              <span
                className="coord rank"
                aria-hidden
                key={i}
                style={{ gridColumn: 1, gridRow: i + 1 }}
              >
                {1 + Math.floor(viewIndex(i * 10, viewSide) / 10)}
              </span>
            ))}
            <span aria-hidden style={{ gridColumn: 1, gridRow: 11 }} />
            {g.board.map((_, display) => {
              const i = viewIndex(display, viewSide),
                v = g.board[i];
              const allowed = options.has(i) && mine && !result;
              const recent =
                g.moves.includes(i) || (!g.moves.length && g.last.includes(i));
              return (
                <button
                  key={i}
                  className={[
                    "cell",
                    v ? "s" + Math.abs(v) : "",
                    v < 0 ? "dead" : "",
                    v < 0 && !live[-v - 1].has(i) ? "dim" : "",
                    allowed && (hints || !g.board.includes(g.turn))
                      ? v
                        ? "target"
                        : "dot"
                      : "",
                    recent ? "recent" : "",
                  ].join(" ")}
                  disabled={notes.drawing || !playable || !allowed}
                  aria-label={
                    coords(i) +
                    ", " +
                    (!v
                      ? "пусто"
                      : v > 0
                        ? symbols[v]
                        : "захват, " + symbols[-v]) +
                    (allowed ? ", доступно" : "")
                  }
                  onClick={() => act({ action: "move", at: i })}
                >
                  {notes.frame(i)}
                  {v !== 0 && (
                    <Mark side={v > 0 ? (v as Side) : other(-v as Side)} />
                  )}
                </button>
              );
            })}
          </div>
          {notes.drawing ? (
            <div className="tip drawingTip">
              Касание — рамка, движение — стрелка
            </div>
          ) : liveOffer ? (
            <div className="pending">
              {g.restart === room.side ? (
                <>
                  <span>Ждём ответа</span>
                  <button
                    disabled={busy}
                    onClick={() => act({ action: "cancel" })}
                  >
                    Отменить
                  </button>
                </>
              ) : (
                <>
                  <span>Начать заново?</span>
                  <button
                    disabled={busy}
                    onClick={() => act({ action: "restart" })}
                  >
                    Да
                  </button>
                  <button
                    disabled={busy}
                    onClick={() => act({ action: "cancel" })}
                  >
                    Нет
                  </button>
                </>
              )}
            </div>
          ) : (
            <div className="tip">
              {botFailed ? (
                <button
                  className="plain retryBot"
                  onClick={() => {
                    setFailedBotGame(null);
                    setBotRetry((old) => old + 1);
                  }}
                >
                  <RotateCcw />
                  Повторить ход бота
                </button>
              ) : result ? (
                "Партия завершена"
              ) : blocked ? (
                mine ? (
                  "Нет доступных действий. Пропустите ход."
                ) : (
                  "У соперника нет доступных действий."
                )
              ) : g.passed ? (
                "Предыдущий ход пропущен"
              ) : g.clock && g.number <= 2 && !g.steps ? (
                "Без отсчёта · " + symbols[g.turn] + " · " + openingCell
              ) : g.number === 1 && !g.steps ? (
                "Первыми ходят " +
                symbols[g.turn].toLowerCase() +
                " · " +
                openingCell
              ) : !mine ? (
                "Дождитесь своего хода"
              ) : !g.board.includes(g.turn) ? (
                "Начните с клетки " + openingCell
              ) : g.steps ? (
                "Осталось " +
                (3 - g.steps) +
                (g.steps === 2 ? " действие" : " действия")
              ) : (
                "Выберите клетку для хода"
              )}
            </div>
          )}
          {notes.drawing ? (
            notes.controls
          ) : (
            <div className="toolbar">
              <button
                className={"icon " + (hints ? "lit" : "")}
                aria-label="Подсветка ходов"
                aria-pressed={hints}
                onClick={() => {
                  setHints(!hints);
                  save("hints", hints ? "off" : "on");
                  notify(hints ? "Подсветка выключена" : "Подсветка включена");
                }}
              >
                <Lightbulb />
              </button>
              {mine && !result && g.steps > 0 && g.steps < 3 ? (
                <button
                  key="undo"
                  className="icon textIcon undo"
                  title="Отменить последнее действие"
                  disabled={!playable}
                  onClick={() => act({ action: "undo" })}
                >
                  <Undo2 />
                  Вернуть ход
                </button>
              ) : (
                <button
                  key="pass"
                  className="icon textIcon"
                  disabled={!playable}
                  onClick={() => show("pass")}
                >
                  <SkipForward />
                  Пропустить
                </button>
              )}
              <button
                className="icon textIcon"
                disabled={busy || liveOffer}
                onClick={() => show("restart")}
              >
                <RotateCcw />
                Заново
              </button>
              {!result && (
                <button
                  className="icon textIcon resign"
                  disabled={busy || offline}
                  onClick={() => show("resign")}
                >
                  <Flag />
                  Сдаться
                </button>
              )}
            </div>
          )}
        </section>
      ) : null}
      {offline && (
        <div className="offline">
          <WifiOff />
          Восстанавливаем связь…
        </div>
      )}
      {popup === "bot" && botsAvailable && (
        <BotSettings profiles={botProfiles} close={close} onStart={startBot} />
      )}
      {popup === "clock" && (
        <ClockSettings
          value={g?.clock}
          close={close}
          onApply={(control) => act({ action: "control", control })}
        />
      )}
      {popup === "resign" && g && !result && (
        <Modal title="Сдаться?" close={close}>
          <p>
            {local
              ? symbols[g.turn] +
                " сдадутся. Победят " +
                symbols[other(g.turn)].toLowerCase() +
                "."
              : "Партия завершится победой соперника."}
          </p>
          <button
            className="btn primary"
            onClick={() => act({ action: "resign" })}
          >
            <Flag />
            Да, сдаться
          </button>
          <button className="plain" onClick={close}>
            Продолжить игру
          </button>
        </Modal>
      )}
      {popup === "join" && offer && (
        <Modal title={"Лобби " + offer.code} close={close}>
          <div className="condition">
            <Clock3 />
            {timeLabel(offer)}
          </div>
          <p>
            Время указано для каждого игрока. Цвета определяются жребием.
            Первыми ходят крестики. Первый ход каждого игрока проходит без
            отсчёта и прибавки.
          </p>
          {error && <p className="error">{error}</p>}
          <button
            className="btn primary"
            disabled={busy}
            onClick={() => enter("join", offer.code, offer.second, offer.rev)}
          >
            Принять и войти
          </button>
          <button
            className="plain"
            disabled={busy}
            onClick={() => setOffer(null)}
          >
            Назад
          </button>
        </Modal>
      )}
      {popup === "join" && !offer && (
        <Modal title="Войти в лобби" close={close}>
          <form
            onSubmit={(e) => {
              e.preventDefault();
              if (!busy && code.length === 6) void enter("join", code);
            }}
          >
            <label htmlFor="code">Введите код из шести символов</label>
            <input
              id="code"
              autoComplete="off"
              autoCapitalize="characters"
              spellCheck={false}
              value={code}
              placeholder="ABC123"
              onChange={(e) => {
                setCode(normalize(e.target.value));
                setError("");
              }}
            />
            {error && (
              <p role="alert" className="error">
                {error}
              </p>
            )}
            <button
              disabled={busy || code.length !== 6}
              className="btn primary"
            >
              {busy ? <LoaderCircle className="spin" /> : <LogIn />}
              {code.length === 6 && read("host:" + code)
                ? "Вернуться в лобби"
                : "Войти"}
            </button>
            {code.length === 6 && read("host:" + code) && !secondSeat(code) && (
              <button
                type="button"
                className="plain"
                disabled={busy}
                onClick={() => enter("join", code, true)}
              >
                Войти вторым игроком
              </button>
            )}
          </form>
        </Modal>
      )}
      {popup === "rules" && (
        <Modal title="Как играть" close={close}>
          <Rules />
          <button className="btn secondary" onClick={close}>
            Понятно
          </button>
        </Modal>
      )}
      {popup === "exit" && (
        <Modal title="Выйти в меню?" close={close}>
          <p>
            {botMatch
              ? "Текущая партия с ботом завершится."
              : local
                ? "При следующем запуске на одном экране счёт серии обнулится."
                : "Возвращайтесь по коду " +
                  room?.code +
                  " в этом браузере. Счёт серии сохранится."}
            {g && ticking(g) ? " Часы продолжат идти." : ""}
          </p>
          <button className="btn primary" disabled={busy} onClick={home}>
            <House />В меню
          </button>
          <button className="plain" onClick={close}>
            Остаться
          </button>
        </Modal>
      )}
      {popup === "pass" && (
        <Modal
          title={g?.passed ? "Завершить вничью?" : "Пропустить ход?"}
          close={close}
        >
          <p>
            {g?.passed
              ? "Соперник уже пропустил ход. Второй пропуск подряд завершит партию вничью."
              : "Ход перейдёт сопернику."}
          </p>
          <button
            className="btn primary"
            onClick={() => act({ action: "pass" })}
          >
            Пропустить
          </button>
          <button className="plain" onClick={close}>
            Отмена
          </button>
        </Modal>
      )}
      {popup === "restart" && (
        <Modal title="Начать заново?" close={close}>
          <p>
            {local || botMatch
              ? "Текущее поле будет очищено."
              : "Отправим сопернику предложение начать новую партию в этом лобби."}
            {g && ticking(g) ? " Часы продолжат идти." : ""}
          </p>
          <button
            className="btn primary"
            onClick={() => act({ action: "restart" })}
          >
            {local || botMatch ? "Начать заново" : "Предложить рестарт"}
          </button>
          <button className="plain" onClick={close}>
            Отмена
          </button>
        </Modal>
      )}
      {!!g?.restart && !liveOffer && (
        <Modal
          title={g.restart === room?.side ? "Ждём ответа" : "Сыграем заново?"}
        >
          <p>
            {g.restart === room?.side
              ? "Предложение о новой партии отправлено."
              : "Соперник предлагает начать новую партию в этом лобби."}
          </p>
          {g.restart !== room?.side && (
            <button
              className="btn primary"
              disabled={busy}
              onClick={() => act({ action: "restart" })}
            >
              Начать заново
            </button>
          )}
          {(offline || message) && (
            <p className="error">{message || "Восстанавливаем связь…"}</p>
          )}
          <button
            className="plain"
            disabled={busy}
            onClick={() => act({ action: "cancel" })}
          >
            {g.restart === room?.side ? "Отменить запрос" : "Отклонить"}
          </button>
        </Modal>
      )}
      {!!result && !g?.restart && !review && !popup && (
        <Modal title={title} close={() => setReview(true)}>
          {result !== "draw" && <Mascot side={result} />}
          <p>{explanation}</p>
          <div className="finalScore">
            <span>Счёт серии</span>
            <Series game={g!} />
          </div>
          <button
            className="btn primary"
            disabled={busy}
            onClick={() => act({ action: "restart" })}
          >
            <Play />
            {local || botMatch ? "Ещё раз" : "Предложить реванш"}
          </button>
          <button className="plain" onClick={() => setReview(true)}>
            Посмотреть поле
          </button>
          <button className="resume" onClick={home}>
            В меню
          </button>
          {retrySave}
        </Modal>
      )}
      {recordingFailed && (!result || review || popup) && (
        <div role="alert" className="toast">
          {retrySave}
        </div>
      )}
      {message && (
        <div role="status" className="toast">
          {message}
        </div>
      )}
    </main>
  );
}
