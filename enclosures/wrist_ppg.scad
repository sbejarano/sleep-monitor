// Wrist PPG enclosure for the MAX30102 + XIAO ESP32-S3 + small LiPo, plus an optional finger sleeve.
// Open in OpenSCAD (free), set PART below, press F6 (render), then File > Export > STL.
// Print in BLACK (ambient light ruins pulse/SpO2 readings): case and lid in PETG or PLA, finger sleeve in TPU 95A.
// MEASURE YOUR PARTS and edit the numbers in "Your parts" before printing; the defaults are typical sizes.

PART = "case";      // "case", "lid", "finger_sleeve", or "all" (preview of all three)

// ---------- Your parts (mm) ----------
sensor_w      = 20.5;   // MAX30102 board, long side
sensor_l      = 15.5;   // MAX30102 board, short side
sensor_pcb_t  = 1.6;    // board thickness
sensor_win_w  = 8;      // window over the optical chip (chip itself is 5.6 x 3.3)
sensor_win_l  = 6;
sensor_win_dx = 0;      // chip offset from the board centre (measure; 0 = centred)
sensor_win_dy = 0;

mcu_w  = 21.0;  mcu_l = 17.8;  mcu_t = 4.5;     // XIAO ESP32-S3 incl. parts (USB-C on a short side)
batt_w = 30.0;  batt_l = 20.0; batt_t = 4.5;    // LiPo 402030 (about 200-300 mAh) -- measure yours

strap_w = 22;   // strap / velcro width
strap_t = 3;    // strap thickness

finger_d = 17;  // finger sleeve inner diameter (measure the finger you'll use; TPU stretches ~1 mm)

// ---------- Shape settings ----------
wall   = 1.6;
floor_t = 1.2;          // skin-side floor under the sensor
proud  = 0;             // >0 adds a raised window boss that presses on the skin (needs supports when printing)
r      = 3;             // corner radius
gap    = 0.3;           // print clearance
$fn = 48;

inner_w = max(sensor_w, mcu_w, batt_w) + 2 * gap;
inner_l = max(sensor_l, mcu_l, batt_l) + 2 * gap;
inner_h = sensor_pcb_t + 2.5 /*wires*/ + batt_t + 0.6 /*tape*/ + mcu_t + gap;
outer_w = inner_w + 2 * wall;
outer_l = inner_l + 2 * wall;
outer_h = inner_h + floor_t;
lid_t   = 1.6;

module rbox(w, l, h, rr) {          // rounded box on the XY plane, centred in X/Y
  hull() for (x = [-w/2 + rr, w/2 - rr], y = [-l/2 + rr, l/2 - rr]) translate([x, y, 0]) cylinder(r = rr, h = h);
}

module case_body() {
  difference() {
    union() {
      rbox(outer_w, outer_l, outer_h, r);
      // window boss on the skin side
      if (proud > 0) translate([sensor_win_dx, sensor_win_dy, -proud]) rbox(sensor_win_w + 4, sensor_win_l + 4, proud + 0.01, 1.5);
      // strap lugs at both ends (along X)
      for (s = [-1, 1]) translate([s * (outer_w/2 + 3), 0, 0])
        rbox(8, strap_w + 2 * wall + 2, outer_h * 0.6, 1.5);
    }
    // cavity
    translate([0, 0, floor_t]) rbox(inner_w, inner_l, outer_h, max(r - wall, 0.5));
    // sensor pocket: board sits face-down on the floor
    translate([0, 0, floor_t - 0.01]) rbox(sensor_w + 2 * gap, sensor_l + 2 * gap, sensor_pcb_t + 0.5, 0.5);
    // optical window through floor + boss
    translate([sensor_win_dx, sensor_win_dy, -proud - 1]) rbox(sensor_win_w, sensor_win_l, floor_t + proud + 2, 1);
    // strap slots through the lugs
    for (s = [-1, 1]) translate([s * (outer_w/2 + 3), 0, -1]) cube([strap_t + 2 * gap, strap_w + 2 * gap, outer_h * 2], center = true);
    // USB-C access on one long end, at the MCU level (top of the stack)
    translate([outer_w/2 - wall/2, 0, outer_h - mcu_t / 2 - 1]) cube([wall * 3, 10, 4.5], center = true);
    // lid ledge
    translate([0, 0, outer_h - lid_t]) rbox(inner_w + wall, inner_l + wall, lid_t + 1, max(r - wall/2, 0.5));
  }
}

module lid() {
  difference() {
    rbox(inner_w + wall - 2 * gap, inner_l + wall - 2 * gap, lid_t, max(r - wall/2, 0.5));
    // small vent / reset-button access
    translate([0, 0, -1]) cylinder(d = 2, h = lid_t + 2);
  }
}

// Finger sleeve: holds the sensor against the fingertip pad, cable runs to the wrist case.
// Best for overnight SpO2 (fingertips give much cleaner readings than the wrist).
module finger_sleeve() {
  slen = sensor_l + 6;
  pocket_h = sensor_pcb_t + 2.5;
  difference() {
    union() {
      translate([0, 0, 0]) rotate([0, 90, 0]) cylinder(d = finger_d + 2 * 2, h = slen, center = true);
      // flat pad on the bottom that carries the sensor
      translate([0, 0, -(finger_d/2 + 2)]) cube([slen, sensor_w + 4, pocket_h + 2], center = true);
    }
    // finger hole (slightly open at one end is fine: print it, TPU flexes)
    rotate([0, 90, 0]) cylinder(d = finger_d, h = slen + 2, center = true);
    // sensor pocket facing up into the finger
    translate([0, 0, -(finger_d/2) - pocket_h/2 + 0.6]) cube([sensor_l + 2 * gap, sensor_w + 2 * gap, pocket_h], center = true);
    // cable exit
    translate([slen/2, 0, -(finger_d/2) - pocket_h/2 + 0.6]) cube([6, 6, 2.5], center = true);
  }
}

if (PART == "case")          case_body();
else if (PART == "lid")      lid();
else if (PART == "finger_sleeve") rotate([0, 0, 0]) finger_sleeve();
else {
  case_body();
  translate([0, outer_l + 10, 0]) lid();
  translate([0, -outer_l - 20, finger_d/2 + 6]) finger_sleeve();
}

echo(str("Case outer size: ", outer_w, " x ", outer_l, " x ", outer_h, " mm (plus lugs and ", proud, " mm window boss)"));
