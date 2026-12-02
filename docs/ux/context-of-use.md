<!-- SPDX-License-Identifier: MIT -->
# Context of use

How and where the radio is used, written as design inputs. [principles.md](principles.md) says what the UI must do;
this page says what the person holding the radio can see, reach and pay attention to, so a change can be judged
against the real situation and not against a PNG on a desktop monitor.

Facts measured or taken from a source say so. The rest is the design assumption we work from; a finding that
contradicts one updates this page ([findings.md](findings.md)).

| Contents | |
|---|---|
| 1 | The device in the hand |
| 2 | Seeing the screen: distance, size, daylight |
| 3 | Attention and situation |
| 4 | The people |
| 5 | What follows for the design |

## 1. The device in the hand

| Fact | Consequence |
|---|---|
| A handheld is held in one hand, display up, keys below the display, antenna up. PTT is on the side under the holding hand's thumb or fingers. | The holding hand can press PTT and, with the thumb, the top rows of the keypad (navigation, OK, Back). Digits and the lower rows usually need the second hand. |
| The keypad is below the display. | A finger on a key never covers the screen: feedback for a press is seen during the press. The hint row (the screen's bottom line) sits nearest the keys it names, so its left-to-right order should follow the keys' left-to-right order (Back is drawn on the right, above its key). |
| While transmitting, the radio is at the mouth, the screen turned away or at a steep angle. | Nothing the user must read can appear only during TX. TX state is also given by the LED and the talk permit tone. What happened during TX (denied, timed out) must still be on screen after PTT is released. |
| Keys are small, have little travel and are pressed through gloves. | No timing-critical presses, no chords (P3, P10). A press must give a visible and audible answer (P8). |
| Mobile radios: a front panel (few keys, a knob) and a hand mic with a keypad, the display at a distance on a dashboard. | Same principles; the glance budget is stricter, and key map V and P apply ([information-architecture.md](information-architecture.md)). |

## 2. Seeing the screen

### Distance and size

A handheld screen is read at arm's length or closer: **300 to 450 mm**, 400 mm used for checks. Legibility depends
on the angle a character fills, so the same pixel height reads differently on each panel.

| Display class | Panel | Pixel pitch | Source |
|---|---|---|---|
| `240x320i10x5` | 2.0" color TFT, 240x320; 220x310 visible inside the bezel | 0.127 mm | the radio's maker's product page ("2-inch color display") |
| `160x120i5`, `160x128` | 1.77" color TFT, 160x128 | 0.22 mm | the radio-reference pages (`docs/user/23-radios.md`) |
| `128x64` | monochrome LCD, 128x64 | not measured | |

Character height in visual angle, at 400 mm:

| Ink height | 0.127 mm pitch | 0.22 mm pitch |
|---|---|---|
| 8 px | 8.7' | 15.1' |
| 12 px | 13.1' | 22.7' |
| 16 px | 17.5' | 30.2' |
| 24 px | 26.2' | 45.4' |

Reading references: ISO 9241-303 asks at least 16 arc minutes for text that is read, 20 to 22 preferred. Text that is
only glanced at, as on Home or in a car, needs more. A 2.0" 240x320 panel has fine pixels: text that looks large in a
PNG is physically small. `uiSim --readability --pitch MM` (ui.md 7) measures every text this way.

### Daylight

The color panels are transmissive TFTs: in daylight, light reflected from the glass adds to every pixel and the
contrast collapses toward the bright end. One published review of a 2.0" model found the screen hard to read
outdoors even at full backlight. What this does:

- Dark grays and dim colors on a dark background go first. Secondary text in mid gray on black is the first thing
  lost; blue on black is almost always lost (blue carries little luminance).
- Saturated colors lose their difference: a red pill and an amber pill look alike at a glance.
- Thin strokes (anti-aliased edges, 1 px lines, small icons) wash out before solid ones.
- Black text on a light background and white text on black keep the most contrast; the light and high-contrast
  themes are the daylight candidates.

The monochrome panels reflect light and read well in daylight; they need the backlight in the dark.

The model in `uiSim --glare G` and `--readability` (ui.md 7) adds reflected light G (a fraction of the panel's white)
to every pixel: 0 indoors, 0.25 shade, 0.5 daylight with no sun on the screen (the review default), 1.0 or more with
sun on the glass. It is a model. Until it is checked against the radio outdoors (a photo beside a `--glare` render),
treat its thresholds as a ranking of what fails first, not as a pass mark.

Not yet observed on our radios: viewing angle (gray levels shift on some TFTs when looked at from below or above)
and polarized sunglasses (a panel can go dark at some rotations). Record them in [findings.md](findings.md) when seen.

## 3. Attention and situation

| Situation | What it means |
|---|---|
| Walking, at an event, on a trail, in a vehicle as a passenger, during an exercise or an emergency net. | The user looks for one or two seconds, then looks away. Each look must answer one question (P5). |
| Calls arrive mid-task. | A task must survive an interruption: banners don't steal keys (P4), and the user finds their place again. |
| A reply is expected within seconds (the hang time). | Replying is one press, and the screen says who will hear it (P2). |
| Noise, wind, a loud speaker. | Tones are not enough alone; the screen confirms. |
| Night, a dark car. | The backlight and the night theme matter; a bright screen hurts dark adaptation. |
| The battery matters for a day out. | The backlight times out. The first press on a dark screen should light it; whether that press also acts is a design decision to state (ui.md). |

## 4. The people

- Amateur radio operators from new licensees to people with decades of commercial radio use.
- Many come from another brand's radio and bring its habits (survey.md).
- Most never read a manual before the first use, and some never will. The radio must teach itself: the hint row,
  labels in plain words, an empty list that says how to fill it, a refused action that says why and what to do (P9).
- Some have reduced vision or use voice prompts (P10).

## 5. What follows for the design

These are checks for every UI change, on top of [principles.md](principles.md):

1. **Physical size first.** Judge text by its visual angle (`--readability --pitch`), not by how it looks in a PNG.
   The fine-pitch 2.0" class is the hardest case for size; the 1.77" class has fewer pixels for layout.
2. **Daylight is the normal case, not the edge case.** A change that lowers contrast needs a reason. Look at it with
   `--glare 0.5`. Information carried by a dim color alone is lost outdoors.
3. **The keys are below the screen.** The hint row names the keys in their physical order; the most used keys are
   the ones the holding thumb reaches.
4. **Nothing to read during TX.** What the user must know about a transmission is before PTT or after it.
5. **No manual.** Each screen shows what it is (title), what the focus is, what OK does and how to leave. A feature
   reached only by a long press or a hidden key has a visible hint or a row somewhere a user would look.
6. **Interruptible.** After a banner or a call the user is where they were.
