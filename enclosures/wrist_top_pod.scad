// Top-of-wrist pod: 1000 mAh LiPo (803040) + XIAO ESP32-S3. Goes on the OTHER side of the band from the
// sensor case (wrist_sensor.scad, on the underside with the sensor facing the veins).
// The sensor wires run from this pod's cable slot, along the strap, to the sensor case.
// Open in OpenSCAD, set PART, press F5 to preview / F6 to render, File > Export > STL. Ready STLs are in enclosures/stl/.
// Print the pod floor-down and the lid flat; PETG or PLA. No supports needed.
//
// Seen from above, lid off. The strap lugs are on the two LONG sides, so the strap runs along Y:
//                      lug (strap)
//       +------------------------+--------------+
//       |                        |              |
//       |  1000 mAh LiPo 803040  |   XIAO S3    |=> USB-C opening in the short end wall (+X), clear of the lugs
//       |  (flat on the floor)   | upside down  |
//       |                        |  on ledges   |
//       |                        |  gap below   |
//       +------------------------+-[cable slot]-+   <- wide slot in the long wall, beside the lug, toward the strap
//                      lug (strap)
// The XIAO sits upside down on two edge ledges: USB-C and parts face the floor, the BAT pads and wire joints face the lid.
// The battery leads drop through an open slot in the divider to the XIAO's BAT+/BAT- pads.

PART = "pod";       // "pod", "lid", or "all"

// ---------- Your parts (mm) ----------
batt_w = 30.0;  batt_l = 42.0;  batt_t = 7.8;   // LiPo 803040 (40 x 30 x 7.8) + 2 mm on L (Dec 14: the protection board end was too tight); W along X, L along Y
mcu_x  = 21.0;  mcu_y  = 17.8;                  // XIAO ESP32-C5 / S3 (same footprint); USB-C on the 17.8 mm edge, facing +X (the end wall)
mcu_pcb_t = 1.2;                                // XIAO PCB thickness
mcu_top   = 3.4;                                // tallest part on the XIAO's component side (USB-C connector / shield) -- measure yours
xiao_inverted = true;                           // true: XIAO upside down, components + USB-C facing the floor, BAT pads and
                                                //       solder joints on top (Saul's build). false: components up, wires underneath
solder_h  = 2.5;                                // room above the PCB for solder joints and wire bends (inverted mode)
wire_gap  = 4.0;                                // room under the PCB for wires (non-inverted mode only)
usb_w = 9.5;  usb_h = 3.8;                      // USB-C opening; an outside recess lets the cable's plug body seat fully
cable_w = 12.0; cable_h = 3.0;                  // cable slot for the sensor wires (level with the XIAO's wire joints)
lead_notch_w = 8;                               // open-top slot through the divider for the battery leads

strap_w = 22;   strap_t = 3;                    // same strap as the sensor case

// ---------- Shape settings ----------
wall = 1.6;  floor_t = 1.2;  divider = 1.2;  lid_t = 1.6;
r = 3;  gap = 0.4;
$fn = 48;

elec_w = mcu_x + 2 * gap;   elec_l = mcu_y + 2 * gap;
bay_w  = batt_w + 2 * gap;  bay_l  = batt_l + 2 * gap;
// Ledges carry the PCB by its long edges. Inverted: the ledges are just taller than the parts hanging below the PCB.
ledge_h = xiao_inverted ? mcu_top + 0.3 : wire_gap;
cable_z = xiao_inverted ? floor_t + ledge_h + mcu_pcb_t + 0.2 : floor_t + 0.3;   // slot at the level of the wire joints
elec_h  = ledge_h + mcu_pcb_t + (xiao_inverted ? solder_h : mcu_top) + gap;
inner_h = max(elec_h, batt_t + 0.6 /*foam tape*/ + gap);
inner_w = bay_w + divider + elec_w;
inner_l = max(bay_l, elec_l);
outer_w = inner_w + 2 * wall;  outer_l = inner_l + 2 * wall;
outer_h = floor_t + inner_h + lid_t;

bay_x  = -inner_w/2 + bay_w/2;
elec_x =  inner_w/2 - elec_w/2;                 // XIAO bay against the +X end wall (USB side)
elec_y = 0;
div_x  = -inner_w/2 + bay_w + divider/2;
usb_z  = xiao_inverted ? floor_t + ledge_h - usb_h/2 + 0.3          // connector hangs below the PCB
                       : floor_t + ledge_h + mcu_pcb_t + usb_h/2 - 0.3;
lug_w  = strap_w + 2 * wall + 2;                // lug length along X
cable_x = (lug_w/2 + 1.5 + cable_w/2 + inner_w/2 - 1) / 2 + 0;   // between the lug and the +X corner
cable_xc = min(cable_x, inner_w/2 - cable_w/2 - 1);

module rbox(w, l, h, rr) { hull() for (x = [-w/2 + rr, w/2 - rr], y = [-l/2 + rr, l/2 - rr]) translate([x, y, 0]) cylinder(r = rr, h = h); }

module pod() {
  difference() {
    union() {
      rbox(outer_w, outer_l, outer_h, r);
      for (s = [-1, 1]) translate([0, s * (outer_l/2 + 2.5), 0]) rbox(lug_w, 9, min(outer_h * 0.6, 7), 1.5);
    }
    translate([0, 0, floor_t]) rbox(inner_w, inner_l, outer_h, 1);                         // cavity
    // USB-C opening in the +X end wall, plus an outside recess for the cable's plug body
    translate([outer_w/2 - wall/2, elec_y, usb_z]) cube([wall * 3, usb_w, usb_h], center = true);
    translate([outer_w/2 + 0.01, elec_y, usb_z]) rotate([0, -90, 0]) linear_extrude(height = 0.8) offset(r = 1) square([usb_h + 1.5, usb_w + 1], center = true);
    // cable slot in the -Y long wall, beside the lug, level with the wire joints
    translate([cable_xc, -outer_l/2 + wall/2, cable_z + cable_h/2]) cube([cable_w, wall * 3, cable_h], center = true);
    // strap slots
    for (s = [-1, 1]) translate([0, s * (outer_l/2 + 2.5), -1]) cube([strap_w + 2 * gap, strap_t + 2 * gap, outer_h * 2], center = true);
    // lid recess
    translate([0, 0, outer_h - lid_t]) rbox(inner_w + wall, inner_l + wall, lid_t + 1, max(r - wall/2, 0.5));
  }
  // divider, with an open-top slot (full height) so the battery leads drop straight through
  difference() {
    // (no separate XIAO end stop: the divider itself is the stop; an extra wall here left the bay shorter than the board)
    translate([div_x - divider/2, -inner_l/2, floor_t]) cube([divider, inner_l, inner_h]);
    translate([div_x, elec_y, floor_t + 0.6 + inner_h/2]) cube([divider + 1, lead_notch_w, inner_h + 0.1], center = true);
  }
  // ledges along the XIAO's two long edges (middle stays clear for the wires)
  for (s = [-1, 1]) translate([elec_x - elec_w/2, elec_y + s * (elec_l/2 + 0.6) - 0.9, floor_t]) cube([elec_w, 1.8, ledge_h]);
}

module lid() {
  difference() {
    rbox(inner_w + wall - 2 * gap, inner_l + wall - 2 * gap, lid_t, max(r - wall/2, 0.5));
    translate([elec_x + 3, elec_y + 3, -1]) cylinder(d = 1.5, h = lid_t + 2);   // peek hole for the charge LED (move to match yours)
  }
  xiao_tab = inner_h - elec_h + gap - 0.2;
  batt_tab = inner_h - batt_t - 0.6 - 0.2;
  // no tab over the XIAO: its top-side solder joints need the space
  if (batt_tab > 0.2) translate([bay_x - 5, -5, -batt_tab]) cube([10, 10, batt_tab + 0.01]);
}

if (PART == "pod")      pod();
else if (PART == "lid") rotate([180, 0, 0]) lid();
else { pod(); translate([0, outer_l + 25, lid_t]) rotate([180, 0, 0]) lid(); }

echo(str("Pod outer size: ", outer_w, " x ", outer_l, " x ", outer_h, " mm (plus strap lugs on the long sides)"));
