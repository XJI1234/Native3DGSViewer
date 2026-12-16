import { defineConfig } from "vite";
const headers = {
  "Cross-Origin-Opener-Policy": "same-origin",
  "Cross-Origin-Embedder-Policy": "require-corp",
};
const proxy = process.env.VITE_SHOWCASE_MODEL
  ? { "/api/native3dgs/showcase/": "http://127.0.0.1:8791" }
  : undefined;
export default defineConfig({
  base: process.env.VIEWER_BASE ?? "/",
  server: { host: "127.0.0.1", headers, proxy },
  preview: { headers, proxy },
});
