// Wrist sensor case: MAX30102 board only, on the underside of the wrist facing the veins.
// The XIAO and the 1000 mAh battery live in the top pod (wrist_top_pod.scad); the wires run along the strap.
// Sized to Saul's measured board: 20.71 x 15.49 mm, optical window 5.67 x 3.39 mm, total height 6 mm,
// cable opening 8 x 2 mm. Ready STLs are in enclosures/stl/.
// Print in BLACK (ambient light ruins pulse/SpO2 readings), case floor-down, lid flat; PETG or PLA, no supports.

PART = "case";      // "case", "lid", or "all"

// ---------- Your parts (mm) ----------
board_x = 20.71;  board_y = 15.49;  board_t = 1.6;   // MAX30102 board (X along the strap)
win_x = 3.39;     win_y = 5.67;                      // optical window: portrait (long side across the strap) on the landscape board
win_dx = 0;       win_dy = 0;                        // window offset from the board centre (0 = centred)
win_clear = 0.2;                                     // extra around the window so it never shades the LEDs
total_h = 6.0;                                       // case + lid
cable_w = 8.0;    cable_h = 2.0;                     // cable opening
cable_side = "side";   // "side" = long wall (along the arm); "end" = through the strap-end wall, above a lower lug

strap_w = 22;  strap_t = 3;

// ---------- Shape settings ----------
wall = 1.4;  floor_t = 1.0;  lid_t = 1.2;  r = 2.5;  gap = 0.3;
$fn = 48;

inner_x = board_x + 2 * gap;   inner_y = board_y + 2 * gap;
outer_x = inner_x + 2 * wall;  outer_y = inner_y + 2 * wall;
inner_h = total_h - floor_t - lid_t;                   // 3.8 mm for the board, parts on its back and solder joints
lug_h   = cable_side == "end" ? total_h - lid_t - cable_h - 0.6 : 4.0;
cable_z = floor_t + board_t + 0.2;                      // bottom of the cable opening, just above the board

module rbox(w, l, h, rr) { hull() for (x = [-w/2 + rr, w/2 - rr], y = [-l/2 + rr, l/2 - rr]) translate([x, y, 0]) cylinder(r = rr, h = h); }

module case_body() {
  difference() {
    union() {
      rbox(outer_x, outer_y, total_h - lid_t + lid_t, r);
      for (s = [-1, 1]) translate([s * (outer_x/2 + 2.5), 0, 0]) rbox(9, strap_w + 2 * wall + 2, lug_h, 1.5);
    }
    translate([0, 0, floor_t]) rbox(inner_x, inner_y, total_h, 0.8);                       // cavity
    translate([win_dx, win_dy, -1]) rbox(win_x + 2 * win_clear, win_y + 2 * win_clear, floor_t + 2, 0.5);   // optical window
    if (cable_side == "side")
      translate([0, outer_y/2 - wall/2, cable_z + cable_h/2]) cube([cable_w, wall * 3, cable_h], center = true);
    else
      translate([outer_x/2 - wall/2, 0, lug_h + 0.3 + cable_h/2]) cube([wall * 3, cable_w, cable_h], center = true);
    for (s = [-1, 1]) translate([s * (outer_x/2 + 2.5), 0, -1]) cube([strap_t + 2 * gap, strap_w + 2 * gap, 20], center = true);   // strap slots
    translate([0, 0, total_h - lid_t]) rbox(inner_x + wall, inner_y + wall, lid_t + 1, max(r - wall/2, 0.5));        // lid recess
  }
}

module lid() {
  rbox(inner_x + wall - 2 * gap, inner_y + wall - 2 * gap, lid_t, max(r - wall/2, 0.5));
  // pad that presses the board flat onto the floor (leaves room for its back-side parts at the edges)
  pad = inner_h - board_t - 1.2;
  if (pad > 0.2) translate([-4, -3, -pad]) cube([8, 6, pad + 0.01]);
}

if (PART == "case")     case_body();
else if (PART == "lid") rotate([180, 0, 0]) lid();
else { case_body(); translate([0, outer_y + 15, lid_t]) rotate([180, 0, 0]) lid(); }

echo(str("Sensor case outer: ", outer_x, " x ", outer_y, " x ", total_h, " mm (plus strap lugs)"));
