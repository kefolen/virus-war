import {
  useEffect,
  useRef,
  useState,
  type PointerEvent as Pointer,
  type MouseEvent as Click,
} from "react";
import { Pencil, Trash2, Undo2, Check, X } from "lucide-react";
import {
  brush,
  hitCell,
  inks,
  toggleNote,
  frameKey,
  framesOnly,
  readFrames,
  type Note,
} from "../lib/notes";
import { viewIndex, type Side } from "../lib/game";

type Drag = { pointer: number; from: number; ink: number };
function Stroke({ note, side }: { note: Note; side: Side }) {
  const from = viewIndex(note.from, side),
    to = viewIndex(note.to, side);
  const x = (from % 10) * 100 + 50,
    y = Math.floor(from / 10) * 100 + 50;
  const dx = ((to % 10) - (from % 10)) * 100,
    dy = (Math.floor(to / 10) - Math.floor(from / 10)) * 100;
  const len = Math.hypot(dx, dy);
  const color = inks[note.ink].color;
  if (from === to) return null;
  return (
    <g
      transform={
        "translate(" +
        x +
        " " +
        y +
        ") rotate(" +
        (Math.atan2(dy, dx) * 180) / Math.PI +
        ")"
      }
      fill={color}
    >
      <path
        d={
          "M0 -8 H" +
          (len - 41) +
          " V-22 L" +
          len +
          " 0 L" +
          (len - 41) +
          " 22 V8 H0 A8 8 0 0 1 0 -8Z"
        }
      />
    </g>
  );
}

export function useNotes(
  code: string | undefined,
  round: number | undefined,
  turn: Side | undefined,
  side: Side | undefined,
) {
  const [drawing, setDrawing] = useState(false);
  const [ink, setInk] = useState(0);
  const [notes, setNotes] = useState<Note[]>([]);
  const key = frameKey(code, side);
  const viewSide = code === "local" ? 1 : (side ?? 1);
  const [loadedKey, setLoadedKey] = useState("");
  const [preview, setPreview] = useState<Note | null>(null);
  const overlay = useRef<SVGSVGElement>(null);
  const drag = useRef<Drag | null>(null);
  const suppressClick = useRef(false);
  const previous = useRef(turn);
  const cancel = () => {
    drag.current = null;
    setPreview(null);
  };
  const clear = () => {
    cancel();
    setNotes([]);
  };
  const done = () => {
    cancel();
    setDrawing(false);
  };
  useEffect(() => {
    let saved: Note[] = [];
    if (key)
      try {
        saved = readFrames(localStorage.getItem(key));
      } catch {}
    setNotes(saved);
    setLoadedKey(key);
    done();
  }, [key]);
  useEffect(() => {
    if (!key || key !== loadedKey) return;
    const frames = framesOnly(notes);
    try {
      if (frames.length) localStorage.setItem(key, JSON.stringify(frames));
      else localStorage.removeItem(key);
    } catch {}
  }, [notes, loadedKey, key]);
  useEffect(() => {
    setNotes(framesOnly);
    done();
  }, [round]);
  useEffect(() => {
    // Arrows are temporary. Cell borders are kept until explicitly removed.
    if (
      turn !== previous.current &&
      (code === "local" || previous.current === side)
    ) {
      setNotes(framesOnly);
      done();
    }
    previous.current = turn;
  }, [code, turn, side]);
  useEffect(() => {
    function keyboard(e: KeyboardEvent) {
      if (e.key !== "Escape" || document.querySelector("dialog[open]")) return;
      if (drag.current) cancel();
      else if (drawing) done();
    }
    window.addEventListener("keydown", keyboard);
    window.addEventListener("blur", cancel);
    return () => {
      window.removeEventListener("keydown", keyboard);
      window.removeEventListener("blur", cancel);
    };
  }, [drawing]);

  function cell(e: Pointer<HTMLDivElement>) {
    const rect = overlay.current?.getBoundingClientRect();
    const displayed = rect ? hitCell(e.clientX, e.clientY, rect) : null;
    return displayed === null ? null : viewIndex(displayed, viewSide);
  }
  function begin(e: Pointer<HTMLDivElement>) {
    if (drag.current || !e.isPrimary) return;
    const picked = brush(e, drawing, ink);
    suppressClick.current = picked !== null;
    if (picked === null) return;
    const from = cell(e);
    if (from === null) return;
    e.preventDefault();
    e.currentTarget.setPointerCapture(e.pointerId);
    drag.current = { pointer: e.pointerId, from, ink: picked };
    setPreview({ from, to: from, ink: picked });
  }
  function track(e: Pointer<HTMLDivElement>) {
    const d = drag.current;
    if (!d || d.pointer !== e.pointerId) return;
    const to = cell(e);
    setPreview((old) =>
      to === null
        ? null
        : old?.to === to
          ? old
          : { from: d.from, to, ink: d.ink },
    );
  }
  function finish(e: Pointer<HTMLDivElement>) {
    const d = drag.current;
    if (!d || d.pointer !== e.pointerId) return;
    const to = cell(e);
    if (to !== null)
      setNotes((old) => toggleNote(old, { from: d.from, to, ink: d.ink }));
    cancel();
  }
  function guard(e: Click<HTMLDivElement>) {
    if (
      drawing ||
      (suppressClick.current && e.detail > 0) ||
      e.shiftKey ||
      e.ctrlKey
    ) {
      e.preventDefault();
      e.stopPropagation();
    }
    suppressClick.current = false;
  }
  function interrupt(e: Pointer<HTMLDivElement>) {
    if (drag.current?.pointer === e.pointerId) cancel();
  }
  const frames = new Map(framesOnly(notes).map((n) => [n.from, n.ink]));
  if (preview && preview.from === preview.to)
    frames.set(preview.from, preview.ink);
  return {
    drawing,
    frame: (i: number) => {
      const color = frames.get(i);
      return color === undefined ? null : (
        <span
          className="cellFrame"
          aria-hidden
          style={{ borderColor: inks[color].color }}
        />
      );
    },
    events: {
      onPointerDownCapture: begin,
      onPointerMove: track,
      onPointerUp: finish,
      onPointerCancel: interrupt,
      onLostPointerCapture: interrupt,
      onClickCapture: guard,
      onContextMenu: (e: Click) => e.preventDefault(),
    },
    overlay: (
      <svg
        ref={overlay}
        className="inkLayer"
        viewBox="0 0 1000 1000"
        preserveAspectRatio="none"
        aria-hidden="true"
      >
        {notes
          .filter((n) => n.from !== n.to)
          .map((note) => (
            <Stroke
              key={note.from + "-" + note.to}
              note={note}
              side={viewSide}
            />
          ))}
        {preview && (
          <g opacity=".78">
            <Stroke note={preview} side={viewSide} />
          </g>
        )}
      </svg>
    ),
    toggle: (
      <>
        {!drawing && notes.length > 0 && (
          <button
            className="noteButton clearNotes"
            aria-label="Стереть пометки"
            title="Стереть пометки"
            onClick={clear}
          >
            <Trash2 />
          </button>
        )}
        <button
          className="noteButton pencil"
          aria-pressed={drawing}
          aria-label={
            drawing
              ? "Завершить рисование"
              : "Рисовать стрелки и выделять клетки"
          }
          title={drawing ? "К игре" : "Рисовать стрелки и выделять клетки"}
          onClick={() => (drawing ? done() : setDrawing(true))}
        >
          {drawing ? <X /> : <Pencil />}
        </button>
      </>
    ),
    controls: (
      <div className="inkTools" role="group" aria-label="Личные пометки">
        {inks.map(({ color, name }, i) => (
          <button
            key={name}
            className="swatch"
            aria-label={name}
            title={name}
            aria-pressed={ink === i}
            onClick={() => setInk(i)}
          >
            <span style={{ background: color }}>{i === ink && <Check />}</span>
          </button>
        ))}
        <button
          aria-label="Убрать последнюю пометку"
          title="Убрать последнюю пометку"
          disabled={!notes.length}
          onClick={() => setNotes((old) => old.slice(0, -1))}
        >
          <Undo2 />
        </button>
        <button
          aria-label="Стереть все пометки"
          title="Стереть все пометки"
          disabled={!notes.length}
          onClick={clear}
        >
          <Trash2 />
        </button>
        <button className="finishNotes" onClick={done}>
          Готово
        </button>
      </div>
    ),
  };
}
