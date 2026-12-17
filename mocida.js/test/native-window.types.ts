import { NativeWindow } from "mocida.js/native-window";

const win = new NativeWindow({ title: "Typecheck", width: 300, height: 150 });
const box = { x: 0, y: 0, width: 180, height: 32 };
const input = win.add({ kind: "input", ...box });
const toggle = win.add({ kind: "toggle", ...box });
const button = win.add({ kind: "button", ...box });
const slider = win.add({ kind: "slider", ...box });
const text = win.add({ kind: "text", ...box });
input.onChange((value) => value.toUpperCase());
toggle.onChange((value) => toggle.setChecked(value));
slider.onChange((value) => slider.setValue(value + 1));
button.onChange(() => win.close());
win.on("change", (event) => {
  if (event.kind === "input") event.control.setText(event.value);
  if (event.kind === "slider") event.control.setValue(event.value);
});
// @ts-expect-error Labels do not have a slider value.
text.setValue(10);
// @ts-expect-error A checkbox receives a boolean, not a string.
toggle.setChecked("true");
// @ts-expect-error Images need a real source path.
win.add({ kind: "image", ...box });
// @ts-expect-error Files do not expose native window pointers.
win.on("pointer", () => {});

const tabs = win.add({ kind: "tabs", ...box, items: ["A", "B"] });
tabs.onChange((selected) => tabs.setSelected(selected));
const scroll = win.add({ kind: "scroll", ...box, contentHeight: 500 });
win.add({ kind: "text", ...box, width: 130, parent: scroll });
// @ts-expect-error Only a scroll container can own a control.
win.add({ kind: "text", ...box, parent: tabs });
// @ts-expect-error Native tab selection is an index.
tabs.setSelected("two");

const diagonal = win.add({ kind: "scroll", ...box, direction: "both", contentWidth: 640, contentHeight: 480 });
const notes = win.add({ kind: "textarea", ...box, parent: diagonal, text: "first\nsecond", wrap: false });
notes.onChange((text) => notes.setText(text.trim()));
// @ts-expect-error Horizontal scrolling needs an explicit document width.
win.add({ kind: "scroll", ...box, direction: "horizontal", contentHeight: 32 });
// @ts-expect-error TextArea wrapping is a boolean.
win.add({ kind: "textarea", ...box, wrap: "off" });

win.add({ kind: "canvas", ...box, paint(frame) {
  frame.fillRect(0, 0, frame.width, frame.height, 0xffffffff);
  // @ts-expect-error Backing colors must be packed RGBA integers.
  frame.fillCircle(10, 10, 2, "blue");
} });
// @ts-expect-error A native window Canvas requires a paint callback.
win.add({ kind: "canvas", ...box });
