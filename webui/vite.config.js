/* SPDX-License-Identifier: GPL-3.0-or-later */
import { defineConfig } from "vite";
import { svelte } from "@sveltejs/vite-plugin-svelte";

export default defineConfig({
  base: "./",
  plugins: [svelte()],
  css: {
    transformer: "lightningcss",
    lightningcss: {
      targets: { chrome: 120 << 16 },
    },
  },
  build: {
    outDir: "../module/webroot",
    emptyOutDir: true,
    target: "es2024",
    modulePreload: false,
    cssMinify: "lightningcss",
    cssCodeSplit: false,
    rolldownOptions: {
      output: {
        entryFileNames: "assets/khush.js",
        chunkFileNames: "assets/[name].js",
        assetFileNames: "assets/[name][extname]",
      },
    },
  },
});
