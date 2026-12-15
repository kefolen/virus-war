const profiles = {
  "cached-reach": {
    policy: { budgetMs: 500 },
    recordingLabel: "Альфа-бета с кэшированием, до 0,5 с",
  },
  hybrid: {
    policy: { budgetMs: 25, depth: 4 },
    maxBudgetMs: 250,
    recordingLabel: "Гибрид, 25 мс",
  },
  cnn: {
    policy: { shortlist: 8 },
    maxBudgetMs: 250,
    recordingLabel: "CNN top‑8",
  },
  "alpha-beta": {
    policy: { budgetMs: 1000, depth: 6, opening: "wide-area" },
    maxBudgetMs: 1000,
    recordingLabel: "Альфа-бета, до 1 с",
  },
  "opening-wide-combined": {
    policy: {
      budgetMs: 2500,
      ordinaryBudgetMs: 500,
      depth: 6,
      opening: "wide-combined",
    },
    maxBudgetMs: 2500,
    recordingLabel: "Широкий дебют, до 2,5 с на сложном ходу",
  },
  "opening-exact-captures": {
    policy: { budgetMs: 10000, depth: 6, opening: "exact-captures" },
    maxBudgetMs: 10000,
    recordingLabel: "Точный первый контакт, до 10 с",
  },
};

export function botProfile(id) {
  return typeof id === "string" && Object.hasOwn(profiles, id)
    ? profiles[id]
    : undefined;
}
