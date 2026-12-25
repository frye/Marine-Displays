# Square display wall enclosure

A two-piece, 120 mm square printable case for the Waveshare ESP32-S3-Touch-LCD-4 **V4**. The display screws into the back of the front bezel, and the bezel snaps onto a backplate that's screwed to the wall. **No screws show** once it's on. The three right-side plungers reach PWRKEY, RESET and BOOT.

There's one front and two backplates. Pick the one that matches where your wall hole is:

| File | Overall depth | Connector position |
|---|---:|---|
| `print/backplate-corner-connector.stl` | 28 mm | Lower-left corner (viewed from the front), beside the board. Slimmest. |
| `print/backplate-center-connector.stl` | 37.5 mm | Middle of the plate, behind the display, so the wall hole is fully hidden. A 9.5 mm spacer rim makes room for the wires behind the board. |

Both use `print/front.stl`, `print/button-plunger-print-3.stl` (print three) and the same wall-screw pattern.

## How it closes and opens

Four snap strips on the backplate's rim click into hidden grooves inside the front's four walls. Push the front straight on until it clicks all round. To remove it, put a 4–6 mm flat screwdriver in the notch under the bottom edge and twist; the angled barbs release and the front comes straight off. Work along the bottom edge if it's stiff. The connector and backplate stay on the wall.

## Room for the connector and wires

The script checks these clearances every time it generates the parts and stops if anything intrudes. Distances are measured back from the display glass.

- **Display:** The board's back face is 8 mm behind the glass, and the screw lands are at 12 mm, from Waveshare's 3D model. Board parts are allowed up to 13 mm behind the glass. The V4 terminal block and the space where its wires enter from below are allowed up to 21.5 mm. The published 3D model predates the V4 terminal block, so this height is an estimate.
- **Connector body:** The [FOWIUNYE M12 rear-mount connector](https://www.amazon.com/dp/B0CB6SCTJ1) goes through the plate from the inside; its nut and mating end are in the wall cavity. The design reserves a 20 mm diameter, 12 mm long body inside the case with 1 mm of radial clearance. That's deliberately larger than the listing's 21 mm overall length implies. There's another 8 mm in front of the body for the pigtail wires to turn.
- **Corner plate:** The body sits beside the board, with 9.7 mm in front of it before the bezel. The wires run along the bottom of the case to the terminal block. The plate is 3 mm behind the terminal block's assumed top.
- **Center plate:** The body sits behind the middle of the board, with 9 mm between its end and the board parts, and 12.5 mm over the terminal block.

If your connector body is larger, regenerate with its actual size, for example `python generate.py --connector-body 22 --connector-length 14`. The script reports any part that no longer fits.

## Print and dry-fit

1. Print `print/connector-fit-gauge.stl` first. The openings are **12.3, 15.9 and 16.3 mm**, in ascending order; the default 16.3 mm bore adds 0.3 mm to the 16 mm cutout in the [connector reference](https://manuals.plus/asin/B0CB6SCTJ1.pdf). Use the smallest opening that fits the **panel mounting barrel**. Check that the flange spans the hole, the nut engages fully, and the connector can't turn. Regenerate with `--connector-hole` if needed.
2. Print the front face down and the backplate wall side down, as exported. Use ASA or PETG, not PLA: the snap strips flex about 0.6 mm and PLA can crack. Start with a 0.4 mm nozzle, 0.16–0.20 mm layers and four walls. Support the front's screw lands and button collars. Clear the bores without enlarging them.
3. Insert the three plungers from inside, narrow switch tip toward the display. Dry-fit the display and check that each button clicks and releases; sand a tip if it preloads its switch. Fit four M2.5 screws from behind. Start by **checking** M2.5 × 6 mm: the lands are 3.4 mm thick, so that length reaches 2.6 mm into the display's standoffs. Don't let a screw bottom out.
4. Fit the connector to the backplate with its locking hardware before mounting the plate. Leave enough pigtail slack to lift the front off while it's wired. Verify wire functions before connecting; don't assume pigtail colors match the display.
5. Use the backplate as the drilling template. Fasten it with four corrosion-resistant countersunk screws through the 4.5 mm holes, appropriate for the wall; heads must sit below the plate's inner face. The wall hole needs room for the locknut, mated plug and cable bend. **30 mm is a starting clearance, not a drill template**. Check what's behind the wall before drilling, and bed the penetration and fasteners appropriately on the boat.

**Before drilling the boat:** dry-fit the display, wired terminal block and connector pigtail together and confirm the front still snaps on, the buttons work, and you can reach the bottom notch once installed. Check the snap strips for whitening or cracks after a few cycles. The case has no IP rating; keep it out of direct spray.

## Adjusting the design

The STLs are ready to import into a slicer. To regenerate them, run `generate.py` with Python 3.10+, `manifold3d` 4.0 and `numpy`. Dimensions are in millimeters.

The screw pattern (66.5 × 68.5 mm), glass envelope (84.2 mm square) and switch pitch come from the [Waveshare V4 dimension drawing](https://www.waveshare.com/img/devkit/ESP32-S3-LCD-4/ESP32-S3-Touch-LCD-4-details-size.jpg); the mounting depth comes from the [Waveshare 3D model](https://docs.waveshare.com/ESP32-S3-Touch-LCD-4/Resources-And-Documents). The supplied `caja+ESP32Touch` and `Sq_Display_Case` files inform the screw-through mounting and guided plungers, respectively. Neither reference mesh is included or reused.
