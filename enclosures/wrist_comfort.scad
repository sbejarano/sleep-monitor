// Comfort wrist sensor: MAX30102 + XIAO ESP32-C5 in one smooth "pebble" case, under the wrist,
// plus a separate clip-on battery pod (LiPo 37 x 25 x 5 mm) that only supplies power.
// Replaces wrist_sensor.scad + wrist_top_pod.scad. Ready STLs and previews are in enclosures/stl/.
//
// Why it is comfortable: no square corners anywhere. Every outside edge is a fillet (2.5 mm on the skin side,
// 3 mm on top), the plan corners are rounded, and the strap wings taper down and curl 1.5 mm up away from the skin,
// so the ends of the case follow the wrist instead of digging in. The strap slots have chamfered entries.
//
// Strap: same as now. The band comes up through one slot, runs over the lid, and goes down through the other slot.
// The battery pod snaps onto the band anywhere: right on top of the sensor case, or beside it.
//
// Seen from above, lid off (X runs along the strap):
//        _______________________________________________
//   ____/ [slot] |   MAX30102     ||   XIAO C5         | [slot] \____
//  wing          |  board 20.7 in Y||  upside down,     |          wing
//                |  window in floor||  BAT pads on top  |=o  battery wire hole (+Y wall)
//   ----\________|________________||___[USB-C]_________|_______/----
//                                      (USB-C in the -Y wall)
// Print in BLACK (ambient light ruins pulse/SpO2). PETG or PLA. No supports.
//   case: floor (skin side) down.  lid: flat face down, rounded top up.  batt_pod: outer face down.  batt_back: flat face down.

PART = "all";   // "case", "lid", "batt_pod", "batt_back", "all" (layout preview), "worn" (assembled preview)

// ---------- Your parts (mm) ----------
max_x = 20.71;  max_y = 15.49;  max_t = 1.6;     // MAX30102 board (board's own long / short side)
win_x = 3.39;   win_y = 5.67;                    // optical window, in the board's own axes (as on the old case)
win_dx = 0;     win_dy = 0;                      // window offset from board centre, board axes
mcu_x = 17.8;   mcu_y = 21.0;                    // XIAO ESP32-C5, USB-C on the 17.8 mm edge, facing -Y
mcu_pcb_t = 1.2;  mcu_top = 3.4;                 // PCB, tallest part on the component side (USB-C)
solder_h = 2.0;                                  // room above the upside-down XIAO for BAT pad + I2C joints
usb_w = 9.5;    usb_h = 3.8;                     // USB-C opening
bat_wire_w = 3.4; bat_wire_h = 2.4;              // battery lead hole into the case

batt_x = 37;  batt_y = 25;  batt_t = 5;          // LiPo
strap_w = 22;  strap_t = 3;                      // band (Saul's woven velcro band)

// ---------- Shape settings ----------
wall = 1.6;  floor_t = 1.0;  lid_t = 1.4;  gap = 0.3;  divider = 1.2;
r_plan = 4;          // plan-view corner radius
r_skin = 2.5;        // fillet on the skin-side edges
r_top  = 3.0;        // fillet on the top edges
wing_ext = 7.0;      // how far each strap wing reaches past the case end
wing_h   = 3.6;      // wing thickness at its tip
wing_lift = 1.5;     // tip of the wing curls up this far off the skin plane
slot_t = strap_t + 0.6;  slot_w = strap_w + 0.8;
$fn = 40;

// ---------- Derived ----------
maxbay_x = max_y + 2*gap;                        // board rotated: its 15.49 side runs along X
mcubay_x = mcu_x + 2*gap;
inner_x = maxbay_x + divider + mcubay_x;
inner_y = max(max_x, mcu_y, slot_w + 2*2.0 - 2*wall) + 2*gap;
outer_x = inner_x + 2*wall;   outer_y = inner_y + 2*wall;
ledge_h = mcu_top + 0.3;
inner_h = ledge_h + mcu_pcb_t + solder_h;
H = floor_t + inner_h + lid_t;                    // total case height
z_split = H - lid_t;
maxbay_c = -inner_x/2 + maxbay_x/2;
div_c    = -inner_x/2 + maxbay_x + divider/2;
mcubay_c =  inner_x/2 - mcubay_x/2;
slot_c = outer_x/2 + wing_ext - 2.0 - slot_t/2;   // 2 mm bar outside each slot

// ---------- Rounded solids ----------
module post(R, h, rb, rt) {           // rounded "puck": plan radius R, bottom fillet rb, top fillet rt
  rotate_extrude() intersection() {
    square([R, h]);
    hull() {
      square([0.01, h]);
      translate([R - rb, rb]) circle(rb);
      translate([R - rt, h - rt]) circle(rt);
    }
  }
}
module slab(w, l, h, R, rb, rt) {     // rounded box, all edges filleted
  hull() for (x = [-w/2 + R, w/2 - R], y = [-l/2 + R, l/2 - R]) translate([x, y, 0]) post(R, h, rb, rt);
}
module rbox(w, l, h, rr) { hull() for (x = [-w/2 + rr, w/2 - rr], y = [-l/2 + rr, l/2 - rr]) translate([x, y, 0]) cylinder(r = rr, h = h); }

// ---------- Sensor case ----------
module pebble() {
  hull() {
    slab(outer_x, outer_y, H, r_plan, r_skin, r_top);
    for (s = [-1, 1]) translate([s * (outer_x/2 + wing_ext - 3), 0, wing_lift]) slab(6, outer_y, wing_h, 3, 1.6, 1.6);
  }
}
module strap_slot(s) {             // through-slot; entries chamfered, flaring away from the case body
  translate([0, 0, -5]) rbox(slot_t, slot_w, H + 10, 1.0);
  translate([0, 0, -1]) hull() { translate([s*0.6, 0, 0]) rbox(slot_t + 1.2, slot_w + 1.6, 0.01, 1.6); translate([0,0,1.9]) rbox(slot_t, slot_w, 0.01, 1.0); }
  translate([0, 0, wing_lift + wing_h - 1.0]) hull() { rbox(slot_t, slot_w, 0.01, 1.0); translate([s*1.2, 0, 3]) rbox(slot_t + 2.4, slot_w + 1.6, 0.01, 1.6); }
}
module cavity() {
  translate([0, 0, floor_t]) slab(inner_x, inner_y, inner_h + 5, 2.4, 0.8, 0.01);
}
module case_part() {
  difference() {
    intersection() { pebble(); translate([-100, -100, -1]) cube([200, 200, z_split + 1]); }
    cavity();
    for (s = [-1, 1]) translate([s * slot_c, 0, 0]) strap_slot(s);
    // optical window, countersunk 0.4 mm on the skin side so its edge is soft
    translate([maxbay_c + win_dy, win_dx, -0.01]) hull() {
      rbox(win_y + 0.4 + 0.8, win_x + 0.4 + 0.8, 0.01, 0.8);
      translate([0, 0, 0.4]) rbox(win_y + 0.4, win_x + 0.4, floor_t, 0.5);
    }
    // USB-C in the -Y wall (connector hangs under the upside-down PCB) + outside recess for the plug body
    translate([mcubay_c, -outer_y/2, floor_t + ledge_h - usb_h/2 + 0.3]) {
      rotate([90, 0, 0]) translate([0, 0, -wall*2]) linear_extrude(wall*4) offset(r = 1) square([usb_w - 2, usb_h - 2], center = true);
      rotate([90, 0, 0]) translate([0, 0, -0.9]) linear_extrude(2) offset(r = 1.5) square([usb_w + 1 - 3, usb_h + 1.5 - 3], center = true);
    }
    // battery lead hole in the +Y wall, level with the XIAO's top-side BAT pads
    translate([mcubay_c + mcubay_x/2 - 4, outer_y/2, floor_t + ledge_h + mcu_pcb_t + bat_wire_h/2 + 0.3])
      rotate([90, 0, 0]) translate([0, 0, -wall*2]) linear_extrude(wall*4) offset(r = 0.8) square([bat_wire_w - 1.6, bat_wire_h - 1.6], center = true);
    // groove for the lid's snap ridges
    for (s = [-1, 1]) translate([0, s * (inner_y/2 + 0.15), z_split - 0.9]) cube([inner_x - 8, 0.6, 0.6], center = true);
  }
  // locating rim around the MAX30102 board (window stays lined up)
  translate([0, 0, floor_t]) difference() {
    translate([maxbay_c, 0, 0.5]) cube([maxbay_x - 0.01, inner_y - 0.01, 1.0], center = true);
    translate([maxbay_c, 0, 0]) rbox(max_y + 2*gap, max_x + 2*gap, 3, 0.5);
  }
  // divider (also a light wall between the XIAO's LEDs and the sensor), open notch on top for the 4 I2C/power wires
  difference() {
    translate([div_c - divider/2, -inner_y/2, floor_t]) cube([divider, inner_y, inner_h - 0.2]);
    translate([div_c, 0, z_split - 1.25]) cube([divider + 1, 8, 2.6], center = true);
  }
  // ledges under the XIAO's long edges, end stop at +Y so the USB-C sits against the -Y wall
  for (s = [-1, 1]) translate([mcubay_c + s * (mcubay_x/2 - 0.8), 0, floor_t + ledge_h/2]) cube([1.6, inner_y - 0.1, ledge_h], center = true);
  stop = inner_y - mcu_y - gap;
  if (stop > 0.4) translate([mcubay_c, inner_y/2 - stop/2, floor_t + (ledge_h + mcu_pcb_t)/2]) cube([mcubay_x - 0.1, stop, ledge_h + mcu_pcb_t], center = true);
}

module lid_part() {
  intersection() { pebble(); translate([-100, -100, z_split]) cube([200, 200, 20]); }
  // plug tabs along the two long walls (clear of the XIAO's pin rows), with small snap ridges
  for (s = [-1, 1]) for (c = [maxbay_c, mcubay_c]) translate([c, s * (inner_y/2 - 0.15 - 0.5), z_split - 1.6]) {
    translate([0, 0, 0.8]) cube([10, 1.0, 1.61], center = true);
    translate([0, s * 0.5, 0.7]) rotate([0, 90, 0]) cylinder(d = 0.7, h = 10, center = true, $fn = 12);
  }
}

// ---------- Battery pod ----------
bwall = 1.4;  btop = 1.0;  bback = 1.2;
bin_x = batt_x + 0.8;  bin_y = batt_y + 0.8;  bin_h = batt_t + 0.6;
bout_x = bin_x + 2*bwall;  bout_y = bin_y + 2*bwall;
BH = btop + bin_h + bback;
clip_gap = strap_t + 0.3;   lip = 0.8;   rail_t = 1.6;  chan_w = strap_w + 0.6;
module bpebble() slab(bout_x, bout_y, BH, 5, 2.0, 1.5);
module batt_pod_part() {          // z = 0 is the outer face (away from the band)
  difference() {
    intersection() { bpebble(); translate([-100, -100, -1]) cube([200, 200, BH - bback + 1]); }
    translate([0, 0, btop]) slab(bin_x, bin_y, bin_h + 5, 2.5, 0.8, 0.01);
    // lead notch at the open edge of the +X end (toward the sensor)
    translate([bout_x/2, bout_y/2 - 6, BH - bback]) cube([bwall*4, 3.4, 5.0], center = true);
    for (s = [-1, 1]) translate([0, s * (bin_y/2 + 0.15), BH - bback - 0.9]) cube([bin_x - 8, 0.6, 0.6], center = true);
  }
}
module rail_profile() {           // +X rail cross-section (X, Z), soft edges everywhere
  offset(r = 0.4) offset(delta = -0.4) polygon([
    [chan_w/2, -0.5], [chan_w/2 + rail_t, -0.5], [chan_w/2 + rail_t, clip_gap + 1.1],
    [chan_w/2 - lip + 0.5, clip_gap + 1.1], [chan_w/2 - lip, clip_gap + 0.5], [chan_w/2 - lip, clip_gap], [chan_w/2, clip_gap]]);
}
module batt_back_part() {
  intersection() { bpebble(); translate([-100, -100, BH - bback]) cube([200, 200, 20]); }
  for (s = [-1, 1]) translate([0, s * (bin_y/2 - 0.15 - 0.5), BH - bback - 1.6]) {
    translate([0, 0, 0.8]) cube([14, 1.0, 1.61], center = true);
    translate([0, s * 0.5, 0.7]) rotate([0, 90, 0]) cylinder(d = 0.7, h = 14, center = true, $fn = 12);
  }
  // band clip: channel runs along Y (the pod's short side), so the 37 mm side lies along the arm, not around the wrist
  translate([0, 0, BH]) intersection() {
    for (m = [0, 1]) mirror([m, 0, 0]) rotate([90, 0, 0]) linear_extrude(bout_y, center = true) rail_profile();
    translate([0, 0, -1]) rbox(chan_w + 2*rail_t + 1, bout_y - 4, clip_gap + 3, 3);
  }
}

// ---------- Output ----------
if (PART == "case") case_part();
else if (PART == "lid") translate([0, 0, -z_split]) lid_part();
else if (PART == "batt_pod") batt_pod_part();
else if (PART == "batt_back") translate([0, 0, -(BH - bback)]) batt_back_part();
else if (PART == "worn") {
  color("dimgray") case_part();
  color("gray") translate([0, 0, 0.0]) lid_part();
  color("olive", 0.35) translate([0, 0, H + 0.2]) cube([outer_x + 2*wing_ext - 6, strap_w, strap_t], center = true);
  translate([0, 0, H + 0.2 + strap_t/2 + BH - bback + clip_gap/2]) rotate([180, 0, 90]) {
    color("dimgray") batt_pod_part(); color("gray") batt_back_part();
  }
} else {
  case_part();
  translate([0, outer_y + 8, -z_split]) lid_part();
  translate([0, -(outer_y/2 + bout_y/2 + 10), 0]) batt_pod_part();
  translate([bout_x + 12, -(outer_y/2 + bout_y/2 + 10), -(BH - bback)]) batt_back_part();
}

echo(str("Sensor case: ", outer_x + 2*wing_ext, " x ", outer_y, " x ", H, " mm (", outer_x, " body + wings)"));
echo(str("Battery pod: ", bout_x, " x ", bout_y, " x ", BH, " mm + ", clip_gap + 1.1, " mm clip"));
