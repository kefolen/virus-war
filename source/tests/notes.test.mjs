import { test } from "node:test";
import assert from "node:assert/strict";
import {
  brush,
  hitCell,
  toggleNote,
  frameKey,
  framesOnly,
  readFrames,
} from "../lib/notes.ts";

test("drawing on all 100 cell centers works from small screens to desktops, outside cancels", () => {
  for (const width of [249.25, 320, 379.7, 516]) {
    const rect = { left: 34, top: 51.25, width, height: width };
    for (let i = 0; i < 100; i++) {
      const x = rect.left + (((i % 10) + 0.5) * width) / 10;
      const y = rect.top + ((Math.floor(i / 10) + 0.5) * width) / 10;
      assert.equal(hitCell(x, y, rect), i);
    }
    assert.equal(hitCell(33, 100, rect), null);
    assert.equal(hitCell(100, 50, rect), null);
    assert.equal(hitCell(34, rect.top + rect.height, rect), null);
    assert.equal(hitCell(34 + rect.width, rect.top, rect), null);
  }
});
test("marking the same square or arrow twice removes it, reverse arrows are independent", () => {
  const circle = { from: 8, to: 8, ink: 2 };
  const arrow = { from: 8, to: 49, ink: 0 };
  const reverse = { from: 49, to: 8, ink: 0 };
  let notes = toggleNote([], circle);
  notes = toggleNote(toggleNote(notes, arrow), reverse);
  assert.deepEqual(notes, [circle, arrow, reverse]);
  assert.deepEqual(toggleNote(notes, circle), [arrow, reverse]);
  assert.deepEqual(toggleNote(notes, arrow), [circle, reverse]);
  const red = { ...arrow, ink: 1 };
  assert.deepEqual(toggleNote(notes, red), [circle, reverse, red]);
  assert.deepEqual(notes, [circle, arrow, reverse]);
});
test("normal tap plays, drawing taps use the palette, right drag accepts colour shortcuts", () => {
  const pointer = { button: 0, shiftKey: false, altKey: false, ctrlKey: false };
  assert.equal(brush(pointer, false, 2), null);
  assert.equal(brush({ ...pointer, shiftKey: true }, false, 2), 0);
  for (let i = 0; i < 4; i++) {
    assert.equal(brush(pointer, true, i), i);
    const mouse = {
      ...pointer,
      button: 2,
      shiftKey: !!(i & 1),
      altKey: !!(i & 2),
    };
    assert.equal(brush(mouse, false, 0), i);
  }
  assert.equal(brush({ ...pointer, button: 1 }, true, 0), null);
});
test("cell frames survive handovers and browser storage, arrows do not, keys are private per seat", () => {
  const notes = [
    { from: 55, to: 55, ink: 2 },
    { from: 15, to: 47, ink: 3 },
    { from: 0, to: 0, ink: 0 },
  ];
  const frames = framesOnly(notes);
  assert.deepEqual(frames, [notes[0], notes[2]]);
  assert.deepEqual(readFrames(JSON.stringify(frames)), frames);
  assert.deepEqual(framesOnly(frames), frames);
  assert.deepEqual(toggleNote(frames, notes[0]), [notes[2]]);
  assert.notEqual(frameKey("ABC123", 1), frameKey("ABC123", 2));
  assert.notEqual(frameKey("ABC123", 1), frameKey("XYZ789", 1));
  assert.deepEqual(readFrames("invalid"), []);
  assert.deepEqual(readFrames('[{"from":3,"to":3,"ink":9}]'), []);
});
