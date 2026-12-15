// Notes never enter the shared game or the room API.
export const inks = [
  { name: "Зелёный", color: "#60ff95" },
  { name: "Красный", color: "#ff5d54" },
  { name: "Синий", color: "#53b7ff" },
  { name: "Жёлтый", color: "#ffe342" },
] as const;
export type Note = { from: number; to: number; ink: number };

export function toggleNote(notes: Note[], note: Note) {
  const at = notes.findIndex((n) => n.from === note.from && n.to === note.to);
  if (at < 0) return [...notes, note];
  const rest = notes.filter((_, idx) => idx !== at);
  return notes[at].ink === note.ink ? rest : [...rest, note];
}

export function hitCell(
  x: number,
  y: number,
  rect: { left: number; top: number; width: number; height: number },
) {
  const col = Math.floor(((x - rect.left) * 10) / rect.width);
  const row = Math.floor(((y - rect.top) * 10) / rect.height);
  return col >= 0 && col < 10 && row >= 0 && row < 10 ? row * 10 + col : null;
}

export function brush(
  e: { button: number; shiftKey: boolean; altKey: boolean; ctrlKey: boolean },
  active: boolean,
  selected: number,
) {
  const right = e.button === 2;
  if (!right && (e.button !== 0 || (!active && !e.shiftKey && !e.ctrlKey)))
    return null;
  if (active && !right && !e.shiftKey && !e.altKey && !e.ctrlKey)
    return selected;
  const red = (right && e.shiftKey) || e.ctrlKey;
  return (e.altKey ? 2 : 0) + (red ? 1 : 0);
}

export function frameKey(code: string | undefined, side: number | undefined) {
  return code && side ? "vwar:frames:" + code + ":" + side : "";
}
export function framesOnly(notes: Note[]) {
  return notes.filter((n) => n.from === n.to);
}
export function readFrames(raw: string | null): Note[] {
  if (!raw) return [];
  try {
    const saved = JSON.parse(raw);
    if (!Array.isArray(saved)) return [];
    return saved
      .filter(
        (n) =>
          n &&
          Number.isInteger(n.from) &&
          n.from >= 0 &&
          n.from < 100 &&
          n.to === n.from &&
          Number.isInteger(n.ink) &&
          inks[n.ink],
      )
      .slice(0, 100);
  } catch {
    return [];
  }
}
