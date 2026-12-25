/** Whether a title bar over a page with this background (`#rrggbb`) is light or dark. */
export function titleBarTheme(background: string): "light" | "dark" {
  const [r, g, b] = [1, 3, 5].map((at) => parseInt(background.slice(at, at + 2), 16));
  return 0.2126 * r + 0.7152 * g + 0.0722 * b > 127 ? "light" : "dark";
}
