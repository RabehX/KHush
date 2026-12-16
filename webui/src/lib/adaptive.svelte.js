/* SPDX-License-Identifier: GPL-3.0-or-later */
export const adaptive = $state({
  width: typeof window !== "undefined" ? window.innerWidth : 393,
  sizeClass: "compact",
  railExpanded: false,
});

const computeClass = (w) => (w >= 840 ? "expanded" : w >= 600 ? "medium" : "compact");

export function initAdaptive() {
  const update = () => {
    const w = window.innerWidth;
    adaptive.width = w;
    const next = computeClass(w);
    if (next !== adaptive.sizeClass) {
      adaptive.sizeClass = next;
      adaptive.railExpanded = next === "expanded";
    }
  };
  update();
  adaptive.railExpanded = adaptive.sizeClass === "expanded";
  window.addEventListener("resize", update, { passive: true });
  return () => window.removeEventListener("resize", update);
}

export const isCompact = () => adaptive.sizeClass === "compact";
export const isExpanded = () => adaptive.sizeClass === "expanded";
