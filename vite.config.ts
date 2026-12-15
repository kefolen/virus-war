import { defineConfig } from "vite";

export default defineConfig({
  publicDir: "source/public",
  oxc: { jsx: { runtime: "automatic" } },
});
