export const PASS = -1;

const CELLS = 100;
const DRAW = 3;

/** Convert a headless action to an input accepted by game.ts and the lobby API. */
export function toGameCommand(action) {
  if (action === PASS) return { action: "pass" };
  if (!Number.isInteger(action) || action < 0 || action >= CELLS) {
    throw new RangeError("Недоступная клетка");
  }
  return { action: "move", at: action };
}

/** Each instance owns a mutable position. Compile the Wasm module once and reuse it. */
export class HeadlessGame {
  #engine;
  #positionCells;
  #moves = new Uint8Array(CELLS);
  #movesReady = false;

  /** @param {WebAssembly.Module} module
   *  @param {Pick<import('./game.ts').Game, 'board' | 'turn' | 'steps' | 'passed' | 'outcome'>} [position]
   */
  constructor(module, position) {
    this.#engine = new WebAssembly.Instance(module).exports;
    this.#positionCells = new Int32Array(
      this.#engine.memory.buffer,
      this.#engine.position_cells(),
      CELLS,
    );
    this.reset(position);
  }

  get turn() {
    return this.#engine.turn();
  }
  get steps() {
    return this.#engine.steps();
  }
  get passed() {
    return this.#engine.passed() !== 0;
  }
  get outcome() {
    const result = this.#engine.outcome();
    return result === DRAW ? "draw" : result;
  }
  get legalCount() {
    return this.#engine.legal_count();
  }

  /** Read-only borrowed buffer. Its first legalCount entries are valid until play or reset. */
  get legalMoves() {
    if (!this.#movesReady) {
      const count = this.legalCount;
      for (let rank = 0; rank < count; rank++)
        this.#moves[rank] = this.#engine.legal_at(rank);
      this.#movesReady = true;
    }
    return this.#moves;
  }

  cellAt(cell) {
    if (!Number.isInteger(cell) || cell < 0 || cell >= CELLS) return undefined;
    return this.#engine.cell_at(cell);
  }

  reset(position) {
    if (position === undefined) {
      this.#engine.reset_game();
    } else {
      const { board, turn, steps, passed, outcome } = position;
      if (
        !(Array.isArray(board) || ArrayBuffer.isView(board)) ||
        board.length !== CELLS
      ) {
        throw new RangeError("Ожидается поле из 100 клеток");
      }
      if (
        (turn !== 1 && turn !== 2) ||
        typeof passed !== "boolean" ||
        (outcome !== 0 &&
          outcome !== 1 &&
          outcome !== 2 &&
          outcome !== "draw") ||
        !Number.isInteger(steps) ||
        steps < 0 ||
        steps > (outcome ? 3 : 2)
      ) {
        throw new RangeError("Некорректное состояние партии");
      }
      for (let cell = 0; cell < CELLS; cell++) {
        const value = board[cell];
        if (!Number.isInteger(value) || value < -2 || value > 2) {
          throw new RangeError("Некорректное значение клетки");
        }
        this.#positionCells[cell] = value;
      }
      if (
        !this.#engine.load_game(
          turn,
          steps,
          Number(passed),
          outcome === "draw" ? DRAW : outcome,
        )
      ) {
        throw new RangeError("Некорректное состояние партии");
      }
    }
    this.#movesReady = false;
  }

  play(action) {
    if (
      Number.isInteger(action) &&
      action >= PASS &&
      action < CELLS &&
      this.#engine.play(action)
    ) {
      this.#movesReady = false;
      return;
    }
    if (this.outcome) throw new Error("Партия завершена");
    if (action === PASS) throw new Error("Пропустить можно только целый ход");
    throw new Error("Недоступная клетка");
  }
}
