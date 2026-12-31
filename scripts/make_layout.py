# Writes the editor's layout, `resource/editor.uidesc`. Run it after changing it or the parameters in `src/plugin/parameters.hpp`.
# With `--check`, it only fails if the layout is out of date. Needs Python 3.11 or newer.

import argparse
import json
import re
import sys
from collections.abc import Iterator, Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import TypeAlias

ROOT = Path(__file__).resolve().parent.parent
LAYOUT_PATH = ROOT / "resource/editor.uidesc"
PARAMETERS_PATH = ROOT / "src/plugin/parameters.hpp"

# Views of the same class repeat a key, which a `dict` can't hold, so those are pairs.
Json: TypeAlias = "str | Mapping[str, Json] | Sequence[tuple[str, Json]]"

# Positions are from the window's corner here, but the layout stores them from the parent's.
@dataclass(frozen=True)
class View:
    kind: str
    x: int
    y: int
    width: int
    height: int
    attributes: dict[str, str]
    children: list["View"]

    def walk(self) -> Iterator["View"]:
        yield self
        for child in self.children:
            yield from child.walk()

    def to_json(self, left: int = 0, top: int = 0) -> Json:
        origin = f"{self.x - left}, {self.y - top}"
        size = f"{self.width}, {self.height}"
        layout: dict[str, Json] = {"attributes": {"class": self.kind, **self.attributes, "origin": origin, "size": size}}
        if self.children:
            layout["children"] = [(child.kind, child.to_json(self.x, self.y)) for child in self.children]

        return layout

# A slider with a box for its value.
@dataclass(frozen=True)
class Knob:
    text: str
    tag: str
    unit: str = ""

@dataclass(frozen=True)
class Choice:
    text: str
    tag: str

@dataclass(frozen=True)
class Switch:
    text: str
    tag: str

Control: TypeAlias = Knob | Choice | Switch

# A row can have a different control for each case of `visible-when`.
@dataclass(frozen=True)
class Effect:
    title: str
    switch: str
    name: str
    controls: list[Control | dict[str, Control]]

# In the order of `EffectStep`, which is how they run by default. The preset and the delay come after these.
EFFECTS = [
    Effect("Quality", "QualityOn", "quality", [Choice("Rate", "QualityRate"), Knob("Bits", "QualityBits"), Switch("Mono", "QualityMono")]),
    Effect("Voice", "VoiceOn", "voice", [
        Choice("Codec", "VoiceCodecType"),
        {"celt": Knob("Bitrate", "VoiceBitrate", "kbps"), "speex": Choice("Bitrate", "VoiceSpeexBitrate")},
        Knob("Loss", "VoicePacketLoss", "%"),
        {"celt": Choice("Rate", "VoiceRate")},
    ]),
    Effect("Gate", "GateOn", "gate", [
        Knob("Level", "GateThreshold", "dB"), Knob("Attack", "GateAttack", "ms"), Knob("Release", "GateRelease", "ms"),
    ]),
    Effect("Distortion", "DistortionOn", "distortion", [Knob("Drive", "DistortionDrive", "dB"), Knob("Mix", "DistortionMix", "%")]),
    Effect("Pitch", "PitchOn", "pitch", [Knob("Shift", "PitchShift", "st"), Knob("Slice", "PitchSlice", "ms")]),
    Effect("Filter", "FilterOn", "filter", [Choice("Type", "FilterType"), Knob("Cutoff", "FilterCutoff", "Hz"), Choice("Slope", "FilterSlope")]),
    Effect("Chorus", "ChorusOn", "chorus", [Knob("Rate", "ChorusRate", "Hz"), Knob("Mix", "ChorusMix", "%")]),
    Effect("Tremolo", "TremoloOn", "tremolo", [Choice("Wave", "TremoloWave"), Knob("Rate", "TremoloRate", "Hz"), Knob("Depth", "TremoloDepth", "%")]),
    Effect("Diffuse", "DiffuseOn", "diffuse", [Knob("Size", "DiffuseSize", "%"), Knob("Mix", "DiffuseMix", "%")]),
    Effect("Reverb", "ReverbOn", "reverb", [
        Knob("Size", "ReverbSize", "ms"), Knob("Decay", "ReverbDecay", "%"), Knob("Tone", "ReverbTone", "Hz"), Knob("Mix", "ReverbMix", "%"),
    ]),
]

# How many steps it takes to go across each slider. An arrow key or a notch of the mouse wheel is one step.
STEPS = {
    "InputGain": 96, "Mix": 100, "OutputGain": 144,
    "QualityBits": 14,
    "VoiceBitrate": 60, "VoicePacketLoss": 100,
    "GateThreshold": 100, "GateAttack": 96, "GateRelease": 96,
    "DistortionDrive": 96, "DistortionMix": 100,
    "PitchShift": 48, "PitchSlice": 60,
    "FilterCutoff": 96,
    "ChorusRate": 79, "ChorusMix": 100,
    "TremoloRate": 96, "TremoloDepth": 100,
    "DiffuseSize": 95, "DiffuseMix": 100,
    "ReverbSize": 56, "ReverbDecay": 97, "ReverbTone": 100, "ReverbMix": 100,
    "DelayTime": 199, "DelaySteps": 767 / 24, "DelayFeedback": 95, "DelayMix": 100, "DelayPan": 40, "DelayPingPongPan": 40,
    "DelayTone": 100, "DelaySampleRate": 100, "DelayBits": 14, "DelayDiffusion": 100, "DelayChorus": 100, "DelayDrive": 72,
    "PositionAngle": 48, "PositionDistance": 100, "PositionLoudness": 80,
    "Seed": 999,
}

# These fill up from the middle.
CENTERED = {"InputGain", "PitchShift", "DelayPan", "DelayPingPongPan", "PositionAngle"}

# Where the columns on the right side start.
LABEL_X = 366
SLIDER_X = 440
BOX_X = 880
UNIT_X = 949

def view(kind: str, name: str | None, x: int, y: int, width: int, height: int, children: Sequence[View] = (), /, **attributes: str) -> View:
    fields = {"custom-view-name": name} if name else {}
    fields |= {key.replace("_", "-"): value for key, value in attributes.items()}

    return View(kind, x, y, width, height, fields, list(children))

def label(text: str, x: int, y: int, width: int, color: str = "text", **attributes: str) -> View:
    return view(
        "CTextLabel", "SteamLabel", x, y, width, 24, title=text, font="default", font_color=color, text_alignment="left", transparent="true",
        **attributes
    )

# A block and its gap are 6 pixels wide, so a width that's 4 more than a multiple of 6 leaves no space at the end.
def slider(tag: str, x: int, y: int, width: int) -> View:
    if width % 6 != 4:
        raise ValueError(f"The slider for {tag} can't be {width} pixels wide.")

    centered = {"draw_value_from_center": "true"} if tag in CENTERED else {}

    return view("CSlider", "SteamSlider", x, y, width, 24, control_tag=tag, wheel_inc_value=f"{round(1 / STEPS[tag], 6):g}", **centered)

def box(tag: str, x: int, y: int, width: int) -> View:
    return view("CTextEdit", "SteamTextBox", x, y, width, 24, control_tag=tag)

def drop_down(x: int, y: int, width: int, **attributes: str) -> View:
    return view("COptionMenu", "SteamDropDown", x, y, width, 24, **attributes)

def check_box(tag: str, text: str, x: int, y: int, width: int, **attributes: str) -> View:
    return view("CCheckBox", "SteamCheckBox", x, y, width, 24, control_tag=tag, title=text, **attributes)

def button(action: str, text: str, x: int, y: int) -> View:
    return view("CTextButton", "SteamArrow", x, y, 24, 24, action=action, title=text, kick_style="true")

def divider(x: int, y: int, width: int) -> View:
    # It's only two lines, but at 150% each one is 2 pixels thick, which doesn't fit in a height of 2.
    return view("CView", "SteamDivider", x, y, width, 3)

def background(name: str, x: int, y: int, width: int, height: int) -> View:
    return view("CView", name, x, y, width, height)

def group(x: int, y: int, width: int, height: int, children: Sequence[View], **attributes: str) -> View:
    return view("CViewContainer", None, x, y, width, height, children, transparent="true", **attributes)

def wide_row(knob: Knob, y: int) -> list[View]:
    return [label(knob.text, LABEL_X, y, 78), slider(knob.tag, SLIDER_X, y, 430), box(knob.tag, BOX_X, y, 64), label(knob.unit, UNIT_X, y, 24)]

def first_half(knob: Knob, y: int) -> list[View]:
    return [label(knob.text, LABEL_X, y, 78), slider(knob.tag, SLIDER_X, y, 160), box(knob.tag, 608, y, 54), label(knob.unit, 667, y, 24)]

def second_half(knob: Knob, y: int) -> list[View]:
    row = [label(knob.text, 700, y, 32), slider(knob.tag, 734, y, 136), box(knob.tag, BOX_X, y, 64)]
    if knob.unit:
        row.append(label(knob.unit, UNIT_X, y, 24))

    return row

def thirds(first: Knob, second: Knob, third: Knob, y: int) -> list[View]:
    return [
        label(first.text, LABEL_X, y, 78), slider(first.tag, SLIDER_X, y, 64), box(first.tag, 510, y, 48), label(first.unit, 563, y, 18),
        label(second.text, 584, y, 54), slider(second.tag, 638, y, 64), box(second.tag, 708, y, 48), label(second.unit, 761, y, 18),
        label(third.text, 780, y, 56), slider(third.tag, 838, y, 52), box(third.tag, 896, y, 48), label(third.unit, UNIT_X, y, 24),
    ]

def effect_row(control: Control, x: int, y: int) -> list[View]:
    if isinstance(control, Switch):
        return [check_box(control.tag, control.text, x + 106, y, 80)]

    row = [label(control.text, x + 106, y, 48)]
    if isinstance(control, Choice):
        return [*row, drop_down(x + 156, y, 130, control_tag=control.tag)]

    # The longest unit takes some space from its box.
    is_long = len(control.unit) > 2
    row += [slider(control.tag, x + 156, y, 70), box(control.tag, x + 232, y, 44 if is_long else 54)]
    if control.unit:
        row.append(label(control.unit, x + (281 if is_long else 291), y, 32 if is_long else 22))

    return row

def make_effect(effect: Effect, x: int, y: int, width: int) -> list[View]:
    row_height = 30
    rows: list[list[View]] = []
    for i, control in enumerate(effect.controls):
        top = y + i * row_height
        if isinstance(control, dict):
            rows.append([group(x + 106, top, width - 106, 24, effect_row(case, x, top), visible_when=name) for name, case in control.items()])
        else:
            rows.append(effect_row(control, x, top))

    def lock(name: str, first: int, last: int) -> View:
        height = (last - first) * row_height - (row_height - 24)

        return group(x + 106, y + first * row_height, width - 106, height, [child for row in rows[first:last] for child in row], enabled_by=name)

    switch = check_box(effect.switch, effect.title, x + 22, y, 84)
    if effect.name == "voice":
        # The codec stays unlocked when its game is missing, so another one can be picked.
        return [switch, lock("voice", 0, 1), lock("voice-knobs", 1, len(rows))]

    return [switch, lock(effect.name, 0, len(rows))]

# The preset and the delay have their controls on the right side, so these only show what's picked there.
def make_link(title: str, name: str, x: int, y: int, width: int) -> list[View]:
    return [group(x + 41, y, width - 41, 24, [
        label(title, x + 41, y, 60), label("", x + 106, y, width - 106, **{f"{name}_name": "true"}),
    ], enabled_by=name)]

def make_row(controls: list[View], x: int, y: int, width: int) -> View:
    height = controls[-1].y + controls[-1].height + 10 - y
    handle = view("CView", "SteamDragHandle", x + 4, y + 12, 18, 24)

    return group(x, y, width, height, [divider(x + 8, y, width - 16), handle, *controls])

SCROLL_BAR_WIDTH = 17
LIST_BORDER = background("SteamTabPage", 12, 68, 334, 438)
LIST_WIDTH = LIST_BORDER.width - 2 - SCROLL_BAR_WIDTH

def make_scroll_view(name: str, height: int, rows: Sequence[View], tab: str) -> View:
    x = LIST_BORDER.x + 1
    y = LIST_BORDER.y + 1
    content = view("CViewContainer", name, x, y, LIST_WIDTH, height, rows, transparent="true")

    return view(
        "CScrollView", "SmoothScrollView", x, y, LIST_BORDER.width - 2, LIST_BORDER.height - 2, [content], visible_when=tab,
        container_size=f"{LIST_WIDTH}, {height}", horizontal_scrollbar="false", vertical_scrollbar="true", overlay_scrollbars="false",
        auto_hide_scrollbars="false", scrollbar_width=str(SCROLL_BAR_WIDTH), auto_drag_scrolling="false", bordered="false", transparent="true"
    )

# The tabs come after the border, since the open one covers its top edge. The code makes the rows of the preset.
def make_tabs() -> list[View]:
    return [
        label("Drag these to change their order.", 149, 43, 197, "dim-text", visible_when="effects-tab"),
        view(
            "CCheckBox", "SteamCheckBox", 146, 41, 66, 24, action="compare-preset", visible_when="preset-edited", title="Original",
            tooltip="Plays and shows the preset without your changes. Uncheck it to get them back."
        ),
        view(
            "CTextButton", "SteamButton", 214, 41, 40, 24, action="save-preset", visible_when="preset-edited", title="Save", kick_style="true",
            tooltip="Saves your changes as your own preset. It shows up at the end of the preset menu."
        ),
        view(
            "CTextButton", "SteamButton", 256, 41, 90, 24, action="reset-preset", visible_when="preset-edited", title="", kick_style="true",
            tooltip="Puts the preset back to the game's own."
        ),
        LIST_BORDER,
        view("CTextButton", "SteamTab", 12, 43, 64, 26, action="effects-tab", title="Effects", kick_style="true"),
        view(
            "CTextButton", "SteamTab", 77, 43, 64, 26, action="preset-tab", title="Preset", kick_style="true",
            tooltip="Change the values of the chosen preset. They're saved with the project."
        ),
        make_scroll_view("PresetList", LIST_BORDER.height - 2, [], "preset-tab"),
        make_effects_list(),
    ]

# The code moves the rows, so this is only their first order.
def make_effects_list() -> View:
    x = LIST_BORDER.x + 1
    top = LIST_BORDER.y + 1
    width = LIST_WIDTH
    rows: list[View] = []
    # The first divider is above the edge, where it doesn't show.
    y = top - 4
    for effect in EFFECTS:
        rows.append(make_row(make_effect(effect, x, y + 12, width), x, y, width))
        y += rows[-1].height

    for title, name in [("Preset", "preset"), ("Delay", "delay")]:
        rows.append(make_row(make_link(title, name, x, y + 12, width), x, y, width))
        y += rows[-1].height

    return make_scroll_view("EffectsList", y - top, rows, "effects-tab")

def make_preset() -> list[View]:
    return [
        label("Preset", LABEL_X, 54, 70),
        drop_down(SLIDER_X, 54, 416, preset_menu="true"),
        view(
            "CTextButton", "SteamButton", 862, 54, 50, 24, action="open-games", title="Games", kick_style="true",
            tooltip="Shows which games the plugin can use, and which ones you have."
        ),
        button("previous-preset", "\uf033", 920, 54),
        button("next-preset", "\uf034", 948, 54),
        *wide_row(Knob("Input", "InputGain", "dB"), 90),
        *first_half(Knob("Mix", "Mix", "%"), 124),
        *second_half(Knob("Seed", "Seed"), 124),
        *wide_row(Knob("Output", "OutputGain", "dB"), 158),
    ]

def make_delay() -> list[View]:
    y = 212
    time_y = y + 34
    filter_y = y + 102

    return [
        group(LABEL_X, y, 614, 194, [
            group(700, y, 272, 24, second_half(Knob("Pan", "DelayPan"), y), visible_when="standard"),
            group(700, y, 272, 24, second_half(Knob("Pan", "DelayPingPongPan"), y), visible_when="ping-pong"),
            group(LABEL_X, time_y, 614, 24, [
                label("Time", LABEL_X, time_y, 78), slider("DelayTime", SLIDER_X, time_y, 340), box("DelayTime", BOX_X, time_y, 64),
                label("ms", UNIT_X, time_y, 24),
            ], visible_when="milliseconds"),
            group(LABEL_X, time_y, 614, 24, [
                label("Steps", LABEL_X, time_y, 78), slider("DelaySteps", SLIDER_X, time_y, 208), drop_down(660, time_y, 120, note_menu="true"),
                box("DelaySteps", BOX_X, time_y, 64),
            ], visible_when="steps"),
            check_box("DelaySync", "Tempo", 796, time_y, 72),
            *first_half(Knob("Feedback", "DelayFeedback", "%"), y + 68),
            *second_half(Knob("Mix", "DelayMix", "%"), y + 68),
            label("Filter", LABEL_X, filter_y, 78),
            drop_down(SLIDER_X, filter_y, 160, control_tag="DelayFilterType"),
            slider("DelayTone", 608, filter_y, 262),
            box("DelayTone", BOX_X, filter_y, 64),
            label("Hz", UNIT_X, filter_y, 24),
            *first_half(Knob("Sample rate", "DelaySampleRate", "Hz"), y + 136),
            *second_half(Knob("Bits", "DelayBits"), y + 136),
            *thirds(Knob("Diffuse", "DelayDiffusion", "%"), Knob("Chorus", "DelayChorus", "%"), Knob("Drive", "DelayDrive", "dB"), y + 170),
        ], enabled_by="delay"),
        # These come after the group, since it covers them and would take the mouse from them.
        label("Delay", LABEL_X, y, 78),
        drop_down(SLIDER_X, y, 160, control_tag="DelayType"),
    ]

def make_position() -> list[View]:
    y = 437
    knobs = thirds(Knob("Angle", "PositionAngle", "°"), Knob("Distance", "PositionDistance", "u"), Knob("Loudness", "PositionLoudness", "dB"), y + 34)

    return [
        label("Position", LABEL_X, y, 78),
        drop_down(SLIDER_X, y, 160, control_tag="PositionMode"),
        check_box(
            "PositionRoom", "Reverb by distance", 608, y, 180, enabled_by="position-room",
            tooltip="Like in the game, you hear more of the preset the further away the sound is. When this is off, you always hear all of it. Needs a preset."
        ),
        group(LABEL_X, y + 34, 614, 24, knobs, enabled_by="position"),
    ]

# The code makes the rows.
def make_games_page() -> list[View]:
    return [
        background("SteamLightBox", 12, 44, 970, 462),
        label("Games", 22, 52, 200, "bright-text"),
        view("CTextButton", "SteamButton", 850, 52, 60, 24, action="refresh-games", title="Refresh", kick_style="true"),
        view("CTextButton", "SteamButton", 918, 52, 54, 24, action="close-games", title="Close", kick_style="true"),
        divider(22, 84, 950),
        view("CViewContainer", "GamesPage", 22, 96, 950, 400, transparent="true"),
    ]

def kofi_link(x: int, y: int) -> View:
    return view("CTextButton", "SteamHeartLink", x, y, 146, 24, action="open-kofi", title="Support me on Ko-fi", kick_style="true")

def make_display() -> list[View]:
    return [
        group(12, 516, 970, 132, [
            background("SteamLightBox", 12, 516, 970, 132),
            kofi_link(22, 614),
            background("SteamDisplayBox", 184, 526, 786, 112),
            view("CView", "DisplayView", 185, 527, 784, 110),
        ], visible_when="display-on"),
        # The window ends right below this one while the display is off. `DISPLAY_OFF_HEIGHT` in the controller is the difference.
        group(12, 516, 970, 36, [background("SteamLightBox", 12, 516, 970, 36), kofi_link(188, 522)], visible_when="display-off"),
        label("Display", 22, 522, 46),
        drop_down(
            70, 522, 104, display_menu="true",
            tooltip="Shows the sound that comes out of the plugin. Your choice stays the same in every project."
        ),
    ]

def make_editor() -> View:
    children = [
        label("Source DSP", 12, 6, 72, "bright-text"),
        # This fits a version like `v1.10.10 (3728de5)` at every size.
        view("CTextButton", "SteamLink", 88, 6, 326, 24, action="open-repository", title="", kick_style="true"),
        view(
            "CMultiLineTextLabel", None, 418, 0, 228, 34, control_tag="Status", title="", font="status", font_color="status-text",
            font_antialias="false", style_no_frame="true", text_alignment="right", text_inset="0, 0", line_layout="wrap", auto_height="false",
            vertical_centered="true", transparent="true", status_label="true"
        ),
        view("CTextButton", "SteamButton", 654, 5, 40, 24, action="undo", title="Undo", kick_style="true", tooltip="Ctrl+Z"),
        view("CTextButton", "SteamButton", 698, 5, 40, 24, action="redo", title="Redo", kick_style="true", tooltip="Ctrl+Y or Ctrl+Shift+Z"),
        drop_down(746, 6, 92, theme_menu="true", tooltip="How this window looks. It stays the same in every project."),
        drop_down(842, 6, 64, size_menu="true", tooltip="The size of this window. It stays the same in every project."),
        check_box("Bypass", "Bypass", 914, 6, 68),
        divider(12, 34, 970),
        group(12, 41, 970, 465, [
            *make_tabs(),
            background("SteamDarkBox", 358, 44, 624, 148),
            background("SteamLightBox", 358, 202, 624, 214),
            background("SteamLightBox", 358, 426, 624, 80),
            *make_preset(),
            *make_delay(),
            *make_position(),
        ], visible_when="main-page"),
        group(12, 41, 970, 465, make_games_page(), visible_when="games-page"),
        *make_display(),
    ]

    return view(
        "CViewContainer", None, 0, 0, 994, 660, children, background_color="background", background_color_draw_style="filled", transparent="false"
    )

# Each control finds its parameter by the number it has in the `Parameter` enum.
def read_tags() -> dict[str, str]:
    source = re.sub(r"//.*", "", PARAMETERS_PATH.read_text(encoding="utf-8"))
    enum = re.search(r"enum Parameter\b[^{]*\{(.*?)\}", source, re.DOTALL)
    status = re.search(r"STATUS_PARAMETER = (\d+);", source)
    if not enum or not status:
        sys.exit(f"Couldn't find the parameters in `{PARAMETERS_PATH}`.")

    tags: dict[str, str] = {}
    number = 0
    for entry in filter(None, map(str.strip, enum[1].split(","))):
        name, _, value = map(str.strip, entry.partition("="))
        number = int(value) if value else number
        tags[name] = str(number)
        number += 1

    return tags | {"Status": status[1]}

def write(value: Json, depth: int = 0) -> str:
    if isinstance(value, str):
        return json.dumps(value)

    pairs = value.items() if isinstance(value, Mapping) else value
    indent = "\t" * depth
    lines = [f"{indent}\t{json.dumps(key)}: {write(child, depth + 1)}" for key, child in pairs]

    return "{\n" + ",\n".join(lines) + f"\n{indent}}}"

def make_layout() -> str:
    tags = read_tags()
    editor = make_editor()

    # The code fills the preset menu itself, and the list saves its own order.
    places = {tag for tag in tags if tag.endswith("Place")}
    used = {child.attributes["control-tag"] for child in editor.walk() if "control-tag" in child.attributes}
    if missing := tags.keys() - used - places - {"PresetIndex"}:
        sys.exit(f"These parameters don't have a control: {', '.join(sorted(missing))}.")

    if unknown := used - tags.keys():
        sys.exit(f"These controls don't have a parameter: {', '.join(sorted(unknown))}.")

    layout = write({"vstgui-ui-description": {
        "version": "1",
        "fonts": {"default": {"font-name": "Tahoma", "size": "13"}, "status": {"font-name": "Tahoma", "size": "11"}},
        "control-tags": tags,
        "colors": {"background": "#4c5844ff", "text": "#d8ded3ff", "bright-text": "#ffffffff", "dim-text": "#a0aa95ff", "status-text": "#ffb23eff"},
        "templates": {"Editor": editor.to_json()},
    }})

    return layout + "\n"

def main() -> None:
    parser = argparse.ArgumentParser(description="Writes the editor's layout.")
    parser.add_argument("--check", action="store_true", help="only fail if the layout is out of date")
    arguments = parser.parse_args()
    layout = make_layout().encode()
    if not arguments.check:
        LAYOUT_PATH.write_bytes(layout)
    elif not LAYOUT_PATH.exists() or LAYOUT_PATH.read_bytes() != layout:
        sys.exit("`resource/editor.uidesc` is out of date. Run `python scripts/make_layout.py`.")

if __name__ == "__main__":
    main()
