import { spawnSync } from "node:child_process";
import { mkdirSync } from "node:fs";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../../", import.meta.url));
const windows = process.platform === "win32";
const outputDirectory = ".local/bin";
const output = `${outputDirectory}/virus-war-bot${windows ? ".exe" : ""}`;
mkdirSync(new URL(`../../${outputDirectory}/`, import.meta.url), {
  recursive: true,
});

const compiler = windows ? "powershell.exe" : process.env.CXX || "c++";
const argumentsForCompiler = windows
  ? [
      "-NoProfile",
      "-NonInteractive",
      "-ExecutionPolicy",
      "Bypass",
      "-File",
      "source/native/build-arena.ps1",
      "-Source",
      "bot.cpp",
      "-Output",
      output,
    ]
  : ["-std=c++20", "-O3", "-DNDEBUG", "source/native/bot.cpp", "-o", output];
const build = spawnSync(compiler, argumentsForCompiler, {
  cwd: root,
  stdio: "inherit",
  windowsHide: true,
});
if (build.error) throw build.error;
if (build.status !== 0) process.exit(build.status ?? 1);
