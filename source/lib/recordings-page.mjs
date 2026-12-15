import { botProfile } from "./bot-profiles.mjs";

const date = new Intl.DateTimeFormat("ru-RU", {
  dateStyle: "medium",
  timeStyle: "short",
  timeZone: "Europe/Berlin",
});
const status = {
  playing: "В процессе",
  restarted: "Перезапущена",
  abandoned: "Прервана",
};

function recordingRow(record, basePath) {
  const legacyOpening =
    record.bot === "opening-wide-combined" && record.policy?.budgetMs === 500;
  const bot = legacyOpening
    ? "Широкий дебют, до 0,5 с"
    : (botProfile(record.bot)?.recordingLabel ?? "Бот");
  const color = record.humanSide === 1 ? "крестики" : "нолики";
  const result =
    record.status === "completed"
      ? record.outcome === "draw"
        ? "Ничья"
        : record.outcome === record.humanSide
          ? "Вы выиграли"
          : "Бот выиграл"
      : status[record.status];
  const id = encodeURIComponent(record.id);
  return `<li><div><strong>${bot}</strong><span>Ваш цвет — ${color} · ${date.format(new Date(record.startedAt))}</span></div>
    <div><strong>${result}</strong><span>Записано действий — ${record.eventCount}</span></div>
    <a href="${basePath}/${id}" download="${id}.json">Скачать JSON</a></li>`;
}

export function recordingsPage(records, basePath, rootPath = "") {
  return `<!doctype html>
<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Записи партий · Война вирусов</title><link rel="icon" href="${rootPath}/favicon.svg">
<style>
@font-face{font-family:Rubik;src:url(${rootPath}/fonts/rubik-cyrillic-wght-normal.woff2) format('woff2');font-weight:300 900;font-display:swap;unicode-range:U+0400-045F,U+0490-0491,U+04B0-04B1,U+2116}
@font-face{font-family:Rubik;src:url(${rootPath}/fonts/rubik-latin-wght-normal.woff2) format('woff2');font-weight:300 900;font-display:swap;unicode-range:U+0000-00FF,U+0131,U+0152-0153,U+02C6,U+02DA,U+02DC,U+2000-206F,U+20AC,U+2122,U+2190-2199,U+2212,U+2215,U+FEFF,U+FFFD}
:root{color-scheme:dark;font-family:Rubik,system-ui,sans-serif;color:#edf0ff;background:#11152a}
body{margin:0}main{width:min(52rem,calc(100% - 2rem));margin:2.5rem auto}
h1{margin:1rem 0 1.5rem;font-size:clamp(1.65rem,4vw,2.5rem)}a{color:#b9c9ff}
ul{list-style:none;margin:0;padding:0;display:grid;gap:.65rem}
li{display:flex;align-items:center;gap:1rem;flex-wrap:wrap;padding:1rem;border:1px solid #373f65;border-radius:.8rem;background:#1d2340}
li>div{flex:1 1 11rem}li span{display:block;margin-top:.3rem;font-size:.9rem;color:#bac2e1}p{color:#bac2e1}
</style></head><body><main>
<a href="${rootPath}/">← В игру</a><h1>Записи партий с ботами</h1>
${records.length ? `<ul>${records.map((record) => recordingRow(record, basePath)).join("")}</ul>` : "<p>Начните партию с ботом. Запись появится здесь автоматически.</p>"}
</main></body></html>`;
}
