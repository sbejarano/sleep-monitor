// Stacked top-of-wrist pod: XIAO ESP32-C5 upside down on the floor, a 1 mm soldering gap above it,
// and the 450 mAh LiPo (37 x 26 x 5 mm) lying on a shelf on top. Alternative to wrist_top_pod.scad
// (1000 mAh 803040 side by side with the XIAO), so both batteries can be compared.
// Same comfort shape as wrist_comfort.scad: every outside edge is filleted, the strap wings taper and lift off the skin.
// Print in PETG or PLA, no supports: pod floor-down, lid flat face down. Ready STLs are in enclosures/stl/.
//
// Side section (X along the arm, strap runs along Y):
//      _________________ lid __________________
//     |  [ LiPo 37 x 26 x 5, on the shelf ]   |
//     |=shelf===========1 mm gap=====shelf====|   <- battery leads drop down at the -X end to the BAT pads
//     |   (open)   |  XIAO C5, upside down   |=> USB-C (+X end)
//     |____________|__ledge________ledge_____|
//   sensor wires (4) leave through the slot in the -Y side, level with the gap
//
PART = "all";   // "pod", "lid", "all"

// ---------- Your parts (mm) ----------
batt_x = 37;  batt_y = 26;  batt_t = 5;          // 450 mAh LiPo
mcu_x = 21.0; mcu_y = 17.8;                      // XIAO C5, USB-C on the 17.8 edge, facing +X
mcu_pcb_t = 1.2;  mcu_top = 3.4;                 // PCB; tallest part on the component side (USB-C), hangs below when inverted
solder_gap = 1.0;                                // gap between the XIAO's top (BAT pads) and the battery
usb_w = 9.5;  usb_h = 3.8;
cable_w = 7.0;  cable_h = 2.4;                   // exit for the 4 sensor wires
strap_w = 22;  strap_t = 3;

// ---------- Shape settings ----------
wall = 1.6;  floor_t = 1.2;  lid_t = 1.4;  gap = 0.4;
r_plan = 5;  r_skin = 2.5;  r_top = 3.0;
wing_ext = 7.0;  wing_h = 3.6;  wing_lift = 1.5;
slot_t = strap_t + 0.6;  slot_w = strap_w + 0.8;
shelf_w = 1.6;                                   // battery shelf ribs along the long walls
$fn = 40;

// ---------- Derived ----------
inner_x = batt_x + 2*gap;   inner_y = batt_y + 2*gap;
outer_x = inner_x + 2*wall; outer_y = inner_y + 2*wall;
ledge_h = mcu_top + 0.3;
shelf_z = floor_t + ledge_h + mcu_pcb_t + solder_gap;   // battery underside
H = shelf_z + batt_t + 0.4 + lid_t;
z_split = H - lid_t;
mcu_c = inner_x/2 - (mcu_x + 0.3)/2;            // XIAO against the +X wall
slot_c = outer_y/2 + wing_ext - 2.0 - slot_t/2;

module post(R, h, rb, rt) {
  rotate_extrude() intersection() {
    square([R, h]);
    hull() { square([0.01, h]); translate([R - rb, rb]) circle(rb); translate([R - rt, h - rt]) circle(rt); }
  }
}
module slab(w, l, h, R, rb, rt) { hull() for (x = [-w/2 + R, w/2 - R], y = [-l/2 + R, l/2 - R]) translate([x, y, 0]) post(R, h, rb, rt); }
module rbox(w, l, h, rr) { hull() for (x = [-w/2 + rr, w/2 - rr], y = [-l/2 + rr, l/2 - rr]) translate([x, y, 0]) cylinder(r = rr, h = h); }

module pebble() {
  hull() {
    slab(outer_x, outer_y, H, r_plan, r_skin, r_top);
    for (s = [-1, 1]) translate([0, s * (outer_y/2 + wing_ext - 3), wing_lift]) slab(slot_w + 4.4, 6, wing_h, 3, 1.6, 1.6);
  }
}
module strap_slot(s) {
  translate([0, 0, -5]) rbox(slot_w, slot_t, H + 10, 1.0);
  translate([0, 0, -1]) hull() { translate([0, s*0.6, 0]) rbox(slot_w + 1.6, slot_t + 1.2, 0.01, 1.6); translate([0,0,1.9]) rbox(slot_w, slot_t, 0.01, 1.0); }
  translate([0, 0, wing_lift + wing_h - 1.0]) hull() { rbox(slot_w, slot_t, 0.01, 1.0); translate([0, s*1.2, 3]) rbox(slot_w + 1.6, slot_t + 2.4, 0.01, 1.6); }
}

module cable_exit() {   // sensor cable exit in the -Y side, near the -X end (clear of the strap wing), level with the soldering gap
  translate([-inner_x/2 + 3 + cable_w/2, -outer_y/2, floor_t + ledge_h + mcu_pcb_t + cable_h/2 - 0.4])
    rotate([90, 0, 0]) translate([0, 0, -6]) linear_extrude(20) offset(r = 0.8) square([cable_w - 1.6, cable_h - 1.6], center = true);
}
module pod() difference() { pod_body(); cable_exit(); }
module pod_body() {
  difference() {
    intersection() { pebble(); translate([-100, -100, -1]) cube([200, 200, z_split + 1]); }
    translate([0, 0, floor_t]) slab(inner_x, inner_y, H, 2.4, 0.8, 0.01);
    for (s = [-1, 1]) translate([0, s * slot_c, 0]) strap_slot(s);
    // USB-C in the +X end (connector hangs under the upside-down PCB) + outside recess for the plug body
    translate([outer_x/2, 0, floor_t + ledge_h - usb_h/2 + 0.3]) {
      rotate([0, 90, 0]) translate([0, 0, -wall*2]) linear_extrude(wall*4) offset(r = 1) square([usb_h - 2, usb_w - 2], center = true);
      rotate([0, 90, 0]) translate([0, 0, -0.9]) linear_extrude(3) offset(r = 1.5) square([usb_h + 1.5 - 3, usb_w + 1 - 3], center = true);
    }
    // snap grooves for the lid
    for (s = [-1, 1]) translate([0, s * (inner_y/2 + 0.15), z_split - 0.9]) cube([inner_x - 10, 0.6, 0.6], center = true);
  }
  // XIAO ledges under its long edges, and an end stop at -X so the USB-C stays against the +X wall
  for (s = [-1, 1]) translate([mcu_c, s * (mcu_y/2 + 0.15 - 0.8), floor_t + ledge_h/2]) cube([mcu_x + 0.3, 1.6, ledge_h], center = true);
  translate([mcu_c - (mcu_x + 0.3)/2 - 0.8, 0, floor_t + (ledge_h + mcu_pcb_t)/2]) cube([1.6, mcu_y - 6, ledge_h + mcu_pcb_t], center = true);
  // battery shelf: ribs along both long walls (the XIAO slides in under them), plus two pillars in the free -X area
  for (s = [-1, 1]) translate([0, s * (inner_y/2 - shelf_w/2 + 0.01), floor_t + (shelf_z - floor_t)/2]) cube([inner_x - 4, shelf_w, shelf_z - floor_t], center = true);
  for (y = [-6, 6]) translate([-inner_x/2 + 5, y, floor_t]) cylinder(d = 3, h = shelf_z - floor_t);
}

module lid() {
  intersection() { pebble(); translate([-100, -100, z_split]) cube([200, 200, 20]); }
  for (s = [-1, 1]) for (x = [-9, 9]) translate([x, s * (inner_y/2 - 0.15 - 0.5), z_split - 1.6]) {
    translate([0, 0, 0.8]) cube([12, 1.0, 1.61], center = true);
    translate([0, s * 0.5, 0.7]) rotate([0, 90, 0]) cylinder(d = 0.7, h = 12, center = true, $fn = 12);
  }
  // light pad that keeps the battery from rattling (add foam tape if it still moves)
  translate([0, 0, z_split - 0.3]) rbox(20, 14, 0.31, 2);
}

if (PART == "pod") pod();
else if (PART == "lid") translate([0, 0, -z_split]) lid();
else { pod(); translate([0, outer_y + 2*wing_ext + 6, -z_split]) lid(); }

echo(str("Stack pod: ", outer_x, " x ", outer_y + 2*wing_ext, " x ", H, " mm (", outer_y, " body + strap wings)"));
