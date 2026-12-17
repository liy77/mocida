import type { ButtonProps } from "./button.js";
import type { SelectionProps, SegmentedControlProps } from "./chrome.js";
import type { ScrollProps } from "./container.js";
import type { CheckboxProps, ProgressBarProps, SliderProps, ToggleProps } from "./controls.js";
import type { ImageProps } from "./image.js";
import type { StackProps } from "./stack.js";
import type { Action, Dimension, Expression, Label, Reference, Value } from "./syntax.js";
import type { TextProps } from "./text.js";
import type { TextFieldProps } from "./textfield.js";

/** Known MUI properties. For a project-specific extension use node(name, props). */
type Fields<K extends string, T> = { readonly [P in K]?: T };
type Atom<T extends string> = T | Expression<"keyword">;
type Color = Expression<"color">;
type Numeric = number | Reference;
type Toggle = boolean | Reference;
type Common = Fields<"id", string | Reference> &
  Fields<"x" | "y" | "width" | "height", Dimension>;
type Style = Fields<"background" | "borderColor", Color> &
  Fields<"radius" | "borderWidth" | "opacity" | "zIndex", number>;
type Font = Fields<"font" | "fontFamily", string> &
  Fields<"fontSize" | "size", number> & Fields<"weight", Atom<"regular" | "bold">> &
  Fields<"italic", boolean>;
type CatalogProps<T> = Common & Omit<T, "id">;

type Shape = Style & Fields<"fill" | "bg" | "color" | "gradientFrom" | "gradientTo", Color> &
  Fields<"gradientDir", Expression<"keyword">>;
type StackLayout = CatalogProps<StackProps> & Style & Fields<"gap" | "padX" | "padY", number> &
  Fields<"wrap", boolean>;
type Grid = Style & Fields<"columns", number | readonly Value[]> &
  Fields<"cellHeight" | "gap", number>;
type GridView = Style & Fields<"columns" | "cellWidth" | "cellHeight" | "cellSize", number>;
type ListView = Style & Fields<"itemHeight", number>;
type Text = CatalogProps<TextProps> & Font &
  Fields<"wrap", boolean> & Fields<"text", Label> & Fields<"lineHeight", number>;
type LabelButton = CatalogProps<ButtonProps> & Style & Font &
  Fields<"textColor" | "hoverBackground", Color> & Fields<"enabled", Toggle> &
  Fields<"clickSound" | "sound", string>;

type TextInput = CatalogProps<TextFieldProps> & Style & Font &
  Fields<"text", Label | Reference> &
  Fields<"textColor" | "placeholderColor" | "caretColor" | "selectionColor" | "focusBorderColor" | "borderColorFocused" | "color", Color> &
  Fields<"password" | "placeholderAnimated" | "autofocus" | "autoFocus", boolean>;
type TextArea = CatalogProps<TextFieldProps> & Style & Font &
  Fields<"text", Label | Reference> & Fields<"selectionColor" | "color" | "textColor", Color> &
  Fields<"wrap", Toggle> & Fields<"lineNumbers", boolean> & Fields<"highlight", string | Expression>;

type Check = CatalogProps<CheckboxProps> & Style &
  Fields<"boxColor" | "checkColor" | "color", Color>;
type Radio = Style & Fields<"selected" | "value" | "checked" | "enabled", Toggle> &
  Fields<"group", string | Expression<"keyword">> & Fields<"dotColor" | "boxColor" | "color", Color> &
  Fields<"onClick" | "onChange", Action>;
type Switch = CatalogProps<ToggleProps> & Style & Fields<"value" | "checked", Toggle> &
  Fields<"onClick", Action> & Fields<"offColor" | "onColor" | "knobColor" | "color", Color>;
type MeterStyle = Fields<"trackColor" | "fillColor" | "color", Color>;
type Selection = CatalogProps<SelectionProps> & Style & Font &
  Fields<"textColor" | "selectedColor", Color>;
type Segment = Selection & CatalogProps<SegmentedControlProps> &
  Fields<"trackColor" | "selectedBackground" | "selectedTextColor", Color>;
type Tabs = Selection & Fields<"barColor" | "selectedTint" | "unselectedTint", Color>;
type Navbar = Style & Font & Fields<"brand" | "title" | "logo" | "page", string> &
  Fields<"menu" | "menuVisible" | "menuOpen", Toggle> & Fields<"selected", number | string | Reference> &
  Fields<"titleColor" | "brandColor" | "textColor" | "linkColor" | "selectedTextColor" | "linkActiveColor", Color>;
type Link = Style & Font & Fields<"onClick", Action> & Fields<"to" | "href" | "url", string | Reference> &
  Fields<"color" | "textColor", Color>;
type Image = CatalogProps<Partial<ImageProps>> & Style &
  Fields<"source", string> & Fields<"tint", Color> &
  Fields<"animated" | "cache" | "antialiasing", boolean>;
type Icon = Style & Font & Fields<"glyph" | "name" | "source" | "src" | "fallback" | "image", string> &
  Fields<"tint" | "color", Color> & Fields<"antialiasing", boolean>;
type Video = Style & Fields<"source" | "src", string> &
  Fields<"loop" | "repeat" | "muted" | "autoplay", boolean> &
  Fields<"volume", number> & Fields<"fillMode", Atom<"fit" | "cover" | "stretch" | "center" | "none">>;
type Glass = Style & Fields<"blur" | "gap" | "noise" | "refraction" | "tintOpacity", number> &
  Fields<"effect" | "method" | "orientation" | "state" | "thickness" | "align" | "justify", string | Expression<"keyword">> &
  Fields<"tint", Color> & Fields<"pointerLight", boolean> &
  Fields<"metalPreset", Atom<"chrome" | "gold" | "gunmetal" | "rose">>;
type Canvas = Style & Font &
  Fields<"tabs", Reference | readonly Value[]> & Fields<"scrollX", Reference> &
  Fields<"tabHeight" | "tabWidth" | "overlap" | "leadingPad", Numeric> &
  Fields<"activeColor" | "barColor" | "dividerColor" | "inactiveColor" | "inactiveHoverColor" |
    "accentColor" | "labelColor" | "labelActiveColor" | "closeColor", Color>;
type Scene3D = Style & Fields<"color", Color> &
  Fields<"cameraX" | "cameraY" | "cameraZ" | "camX" | "camY" | "camZ" | "yaw" | "pitch" | "pitchMin" |
    "pitchMax" | "radius" | "sensitivity" | "perspective" | "zoom" | "eyeHeight" | "gravity" |
    "moveSpeed" | "walkSpeed" | "sprintSpeed" | "mouseSensitivity", Numeric> &
  Fields<"fps" | "firstPerson" | "fpsController" | "houseStairs" | "fpsAmbience", boolean> &
  Fields<"fpsX" | "fpsY" | "fpsZ" | "fpsYaw" | "fpsPitch" | "fpsActive" | "exploreOn" | "nearExit", Reference> &
  Fields<"mode" | "shader" | "useShader", string | Expression<"keyword">>;
type MouseArea = Style & Fields<"dragData" | "dragLabel" | "dropData" | "dragXSignal" | "dragYSignal" |
  "clickXSignal" | "clickYSignal" | "pressedSignal" | "onDropSignal", string> &
  Fields<"enabled" | "draggable" | "orbit" | "dragInvertX" | "dragInvertY", Toggle> &
  Fields<"onClick" | "onRelease" | "onMouseUp" | "onMouseDown" | "onDragEnd", Action> &
  Fields<"cursor", string | Expression<"keyword">> & Fields<"hoverBackground", Color>;
type Gesture = Style & Fields<"cursor", string | Expression<"keyword">> &
  Fields<"enabled" | "exclusive", Toggle> & Fields<"tapXSignal" | "tapYSignal" | "swipeDirSignal" | "directionSignal" |
    "dragXSignal" | "dragYSignal", string> & Fields<"dragMinDistance" | "longPressMs" | "minimumDistance" |
    "minimumDuration" | "swipeMinDistance" | "swipeMinVelocity" | "tapMaxDistance", number> &
  Fields<"onClick" | "onTap" | "onLongPress" | "onDrag" | "onDragChanged" | "onSwipe", Action>;

export interface ComponentPropMap {
  A: Link;
  Box: Shape;
  Button: LabelButton;
  Canvas: Canvas;
  Checkbox: Check;
  Dialog: Style & Fields<"cardColor" | "backdropColor", Color> & Fields<"cardWidth" | "cardHeight", Dimension> &
    Fields<"dismissOnBackdrop" | "visible", boolean>;
  Divider: Style & Fields<"color", Color> & Fields<"thickness", number>;
  DragGesture: Gesture;
  FileDrop: Style & Font & Fields<"prompt" | "onDrop", string> &
    Fields<"activeBackground" | "activeBorderColor" | "color" | "textColor", Color>;
  GestureArea: Gesture;
  Glass: Glass;
  Gradient: Shape;
  Grid: Grid;
  GridView: GridView;
  HStack: StackLayout;
  Hyperlink: Link;
  Icon: Icon;
  Image: Image;
  Input: TextInput;
  Link: Link;
  ListView: ListView;
  LongPressGesture: Gesture;
  MouseArea: MouseArea;
  NavBar: Navbar;
  NavigationBar: Navbar;
  Popup: Style & Fields<"visible", Toggle> & Fields<"padding" | "gap", number>;
  ProgressBar: CatalogProps<ProgressBarProps> & MeterStyle & Fields<"animated", boolean>;
  Radio: Radio;
  RadioButton: Radio;
  Rect: Shape;
  Rectangle: Shape;
  Scene25D: Scene3D;
  Scene3D: Scene3D;
  Scroll: CatalogProps<ScrollProps> & Style & Fields<"scrollbarColor" | "scrollbarTrackColor", Color>;
  Segmented: Segment;
  SegmentedControl: Segment;
  Slider: CatalogProps<SliderProps> & MeterStyle;
  Spacer: Fields<"minLength", number>;
  SpatialTapGesture: Gesture;
  Spinner: Style & Fields<"color", Color> & Fields<"speed" | "thickness", number>;
  Stack: StackLayout;
  SwipeGesture: Gesture;
  Switch: Switch;
  TabBar: Tabs;
  TabBarCanvas: Canvas;
  TapGesture: Gesture;
  Text: Text;
  TextArea: TextArea;
  TextField: TextInput;
  TextInput: TextInput;
  Toggle: Switch;
  VStack: StackLayout;
  Video: Video;
  WebView: Style & Fields<"src" | "url", string>;
  Webview: ComponentPropMap["WebView"];
  ZStack: StackLayout;
}

export type ComponentProps<N extends keyof ComponentPropMap> = Common & ComponentPropMap[N];
