// The pedal's own screens in a canvas: jamzero-ui.wasm draws them (LVGL, as on the device) on a replica node of the page;
// the canvas shows the pixels and gives the pointer back (mouse, pen or finger).

import type { JamZeroCore } from "./core.js";

export interface ScreenOptions {
  theme?: "dark" | "light";
  // The screen's size in pixels: 640 x 480 is the pedal's panel; 480 x 640 its portrait layout
  width?: number;
  height?: number;
}

export class PedalScreen {
  readonly width: number;
  readonly height: number;
  private readonly ui: number;
  private readonly image: ImageData;
  private readonly context: CanvasRenderingContext2D;
  private frame = 0;
  private last = 0;
  private destroyed = false;
  private readonly detach: () => void;

  // onFrame: called before each frame is drawn (the page hands commands and notifications over there)
  constructor(
    private readonly core: JamZeroCore,
    private readonly canvas: HTMLCanvasElement,
    options: ScreenOptions,
    private readonly onFrame: () => void,
  ) {
    const { exports: x, node } = core.internals;
    if (!x.jz_ui_create) throw new Error("jamzero: this module has no screens (load jamzero-ui.wasm)");
    this.ui = x.jz_ui_create(node, options.width ?? 640, options.height ?? 480, options.theme === "light" ? 1 : 0);
    if (!this.ui) throw new Error("jamzero: the screens could not start");
    this.width = x.jz_ui_width!(this.ui);
    this.height = x.jz_ui_height!(this.ui);
    canvas.width = this.width;
    canvas.height = this.height;
    if (!canvas.style.aspectRatio) canvas.style.aspectRatio = `${this.width} / ${this.height}`;
    canvas.style.touchAction = "none";  // a drag on a list scrolls the list, not the page
    const context = canvas.getContext("2d");
    if (!context) throw new Error("jamzero: no 2D context on the canvas");
    this.context = context;
    this.image = context.createImageData(this.width, this.height);
    this.detach = this.listen();
    this.last = performance.now();
    this.frame = requestAnimationFrame((t) => this.tick(t));
  }

  // Notifications of the playing node (tuner, player, health)
  feed(lines: string[]): void {
    if (this.destroyed || lines.length === 0) return;
    const { exports: x, cstr } = this.core.internals;
    const p = cstr(lines.join("\n"));
    x.jz_ui_feed!(this.ui, p);
    x.free(p);
  }

  // The commands the screen ran since the last call, as protocol lines for the playing node ("" when none)
  takeCommands(): string {
    if (this.destroyed) return "";
    const { exports: x, str } = this.core.internals;
    return str(x.jz_ui_take_commands!(this.ui));
  }

  destroy(): void {
    if (this.destroyed) return;
    this.destroyed = true;
    cancelAnimationFrame(this.frame);
    this.detach();
    this.core.internals.exports.jz_ui_destroy!(this.ui);
  }

  private tick(now: number) {
    if (this.destroyed) return;
    const { exports: x } = this.core.internals;
    const elapsed = Math.max(0, Math.min(1000, Math.round(now - this.last)));
    this.last += elapsed;
    this.onFrame();
    if (x.jz_ui_update!(this.ui, elapsed)) {
      const ptr = x.jz_ui_pixels!(this.ui);
      this.image.data.set(new Uint8ClampedArray(x.memory.buffer, ptr, this.width * this.height * 4));
      this.context.putImageData(this.image, 0, 0);
    }
    this.onFrame();  // what this frame's taps ran goes out now, not a frame later
    this.frame = requestAnimationFrame((t) => this.tick(t));
  }

  // Pointer events on the canvas, in screen pixels
  private listen(): () => void {
    const { exports: x } = this.core.internals;
    let pressed = false;
    const at = (e: PointerEvent) => {
      const r = this.canvas.getBoundingClientRect();
      const px = Math.round(((e.clientX - r.left) / Math.max(1, r.width)) * this.width);
      const py = Math.round(((e.clientY - r.top) / Math.max(1, r.height)) * this.height);
      x.jz_ui_pointer!(this.ui, Math.max(0, Math.min(this.width - 1, px)), Math.max(0, Math.min(this.height - 1, py)), pressed ? 1 : 0);
    };
    const down = (e: PointerEvent) => {
      if (e.button !== 0) return;
      pressed = true;
      at(e);
      try {
        this.canvas.setPointerCapture(e.pointerId);  // a drag that leaves the canvas still ends on it
      } catch {
        // a pointer the browser does not know (a synthetic event): the press counts anyway
      }
      e.preventDefault();
    };
    const move = (e: PointerEvent) => at(e);
    const up = (e: PointerEvent) => {
      if (!pressed) return;
      pressed = false;
      at(e);
    };
    this.canvas.addEventListener("pointerdown", down);
    this.canvas.addEventListener("pointermove", move);
    this.canvas.addEventListener("pointerup", up);
    this.canvas.addEventListener("pointercancel", up);
    return () => {
      this.canvas.removeEventListener("pointerdown", down);
      this.canvas.removeEventListener("pointermove", move);
      this.canvas.removeEventListener("pointerup", up);
      this.canvas.removeEventListener("pointercancel", up);
    };
  }
}
