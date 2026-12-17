import { App } from "mocida.js/app";
import { Button } from "mocida.js/button";
import { TabBar, TabItem, SegmentedControl, Segment } from "mocida.js/chrome";
import { Scroll } from "mocida.js/container";
import { add, fromEvent } from "mocida.js/event";
import { VStack } from "mocida.js/stack";
import { Window } from "mocida.js/window";
import { MuiRuntime, type ScriptStep } from "mocida.js/runtime";
import { type ComponentName } from "mocida.js/catalog";
import { keyword, ref, rgb, Text } from "mocida.js";

const channel = ref("channel");
const panel = VStack({ width: Window.width, alignment: "stretch" }, [
  TabBar({ selected: channel, onChange: fromEvent("channel") }, [TabItem("A"), TabItem("B")]),
  SegmentedControl({ selected: channel }, [Segment("A"), Segment("B")]),
  Scroll({ width: 400, height: 200, direction: "vertical", dragScroll: false }, [
    Button("Next", { onClick: add("channel", 1), width: 120 }),
  ]),
  Text("A plain label"),
]);
const app = new App("Hello from JS", 500, 400).signal("channel", 0).setChildren(panel);
const steps: ScriptStep[] = [{ kind: "scroll", target: { field: "type", value: "scroll" }, delta: -3 }];
const scene: ComponentName = "Scene3D";
const runtime = new MuiRuntime({ host: "mui-dev", backend: "sdl", executable: "/local/mui-dev" });
void [app, steps, scene, runtime];

// @ts-expect-error A segmented choice is not a tab item.
TabBar({ selected: channel }, [Segment("A")]);
// @ts-expect-error The MUI event API takes typed actions, not JS callbacks.
Button("Bad", { onClick: () => 1 });
// @ts-expect-error Syntax and direction values have independent types.
Scroll({ direction: "right" });
// @ts-expect-error Dimensions are numbers or validated references, not dirty source.
Text("Bad", { width: '0) { Button("X") }' });
// @ts-expect-error A raw command is not a typed automation step.
steps.push({ kind: "command", value: "quit" });

import { components } from "mocida.js/catalog";
components.Glass({ props: { effect: "liquid-metal", metalPreset: "gunmetal", radius: 18, pointerLight: true } });
components.TextArea({ props: { text: "abc", lineNumbers: true, onChange: fromEvent("buffer") } });
components.GridView({ props: { columns: 3, cellWidth: 135 } });
components.MouseArea({ props: { dragData: "mesh", onClick: fromEvent("picked") } });
components.Gradient({ props: {
  gradientFrom: rgb(0, 80, 120), gradientTo: rgb(92, 180, 180), gradientDir: keyword("horizontal"),
} });
components.Switch({ props: { value: channel, onClick: add("changes", 1) } });
components.A({ props: { to: "docs:install", onClick: add("visits", 1) } });
components.Popup({ props: { visible: channel, padding: 16, gap: 8, background: rgb(50, 50, 50) } });
// @ts-expect-error Popup visibility needs a boolean or signal reference.
components.Popup({ props: { visible: "true" } });
components.Scene3D({ props: { cameraX: 120, nearExit: channel } });
// @ts-expect-error Glass effect opacity is numeric.
components.Glass({ props: { opacity: "bright" } });
// @ts-expect-error TextArea does not accept an untyped callback.
components.TextArea({ props: { onChange: () => {} } });
// @ts-expect-error GridView column count is not an arbitrary CSS string.
components.GridView({ props: { columns: "3 columns" } });
// @ts-expect-error A geometric property belongs to its own component.
components.WebView({ props: { metalPreset: "chrome" } });
// @ts-expect-error Wrong type on an alias.
components.Radio({ props: { selected: "yes" } });
