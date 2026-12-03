# Compact return desktop stand

A 22-degree desktop stand for the Waveshare ESP32-S3-Touch-LCD-4 V4 NMEA display. The back is open, with a rounded front nameplate and a separate BOREALIS inlay.

![Orange and black stand color options](compact-return-color-comparison.png)

## Files and printing

- `compact-return-X1C-2color.3mf`: Bambu Studio project with the stand on filament 1 and the lettering on filament 2.
- `compact-return-stand.stl` and `compact-return-text.stl`: aligned body and lettering meshes.

Open the 3MF as a project in Bambu Studio and choose your PLA colors. The starting profile is for an X1 Carbon with a 0.4 mm nozzle, 0.20 mm layers, four walls, 25% infill, and automatic tree supports from the build plate. Slice again for your printer, plate, and filament. An AMS is recommended; the starting profile makes approximately 45 filament changes.

To use the STLs instead, import both together as **one object with multiple parts**, keeping their original alignment, and assign each part a different filament. Print with the flat base on the build plate. Remove the supports and clear the mounting slots before test-fitting.

## Mounting hardware

Start with **four M2.5 × 8 mm socket-head screws**, with heads no wider than 5.0 mm to leave clearance in the 5.2 mm counterbores. The printed material between the screw seat and the mounting land is approximately 5.9 mm, leaving about 2.1 mm of the nominal screw length to engage the display.

**The screw length and physical fit have not been verified.** Confirm the thread size on your display, measure the printed seat depth and the available thread depth, and choose a length that engages securely without bottoming out. Do not force the screws.

The mounting slots are 2.8 mm wide, with ±1 mm of vertical adjustment, on nominal 66.5 × 68.5 mm centers. The stand is 84.2 mm wide and has an approximately 84.2 × 52.4 mm footprint.

Check the display's mounting posts, plugged-in NMEA connector and cable bend, USB access, and stability before final assembly. The mount depth was inferred from an unversioned mechanical model; the design has not been physically test-fitted. PLA can soften in a hot car or direct sun.

## References

- [Waveshare ESP32-S3-Touch-LCD-4](https://www.waveshare.com/esp32-s3-touch-lcd-4.htm) and [dimensions](https://www.waveshare.com/img/devkit/ESP32-S3-LCD-4/ESP32-S3-Touch-LCD-4-details-size.jpg).
- [Wall mount for the ESP32-S3-Touch-LCD-4](https://www.pcbway.com/project/shareproject/Wall_Box_Mount_for_Waveshare_ESP32_S3_Touch_LCD_4_85c3de34.html), a third-party design that specifies four M2.5 screws; its screw length and display revision are not specified.
