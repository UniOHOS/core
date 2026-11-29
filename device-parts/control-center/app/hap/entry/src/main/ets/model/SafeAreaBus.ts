/* Plain TypeScript safe-area bus (zero functions stored in AppStorage) */
let currentTopVp: number = 48;
let currentBottomVp: number = 16;
let activeListener: ((topVp: number, botVp: number) => void) | undefined = undefined;

export function getSafeTopVp(): number {
  return currentTopVp;
}

export function getSafeBottomVp(): number {
  return currentBottomVp;
}

export function updateSafeArea(topVp: number, botVp: number): void {
  currentTopVp = topVp;
  currentBottomVp = botVp;
  const fn = activeListener;
  if (typeof fn === "function") {
    try {
      fn(topVp, botVp);
    } catch (_e) {
    }
  }
}

export function setSafeAreaListener(fn: ((topVp: number, botVp: number) => void) | undefined): void {
  activeListener = fn;
}
