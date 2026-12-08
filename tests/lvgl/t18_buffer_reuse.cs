// args: --lvgl=100x60
// Arrays and image sources LVGL keeps pointing to. A line, button map or object updated over and over
// reuses its storage (a block per call used to exhaust the LVGL heap of a long-running GUI), deleted
// objects give theirs back, the screen shows the latest data, and a timer LVGL freed is disposed.
var scr = lv_screen_active();
lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

var line = lv_line_create(scr);
lv_obj_set_pos(line, 0, 0);
lv_obj_set_style_line_color(line, lv_color_hex(0xFF0000), 0);
lv_obj_set_style_line_width(line, 4, 0);
for (int i = 0; i < 20000; i++) {
    lv_line_set_points(line, new int[] {0, 10, 90, 10, 90, 10 + i % 3}, 3);
    if (i % 2000 == 0) GC.Collect();
}
lv_line_set_points(line, new int[] {0, 40, 30, 40, 60, 40, 90, 40}, 4);   // more points: the storage grows
lvgl_host_run(50);
Console.WriteLine("line moved: " + ((lvgl_host_pixel(45, 40) >> 16) > 0x80) + " old line gone: " + ((lvgl_host_pixel(45, 10) >> 16) < 0x40));

var bm = lv_buttonmatrix_create(scr);
for (int i = 0; i < 10000; i++) {
    lv_buttonmatrix_set_map(bm, new string[] {"A" + (i % 10), "B", ""});
    if (i % 2000 == 0) GC.Collect();
}
lv_buttonmatrix_set_map(bm, new string[] {"Hello", "World", "\n", "Third", ""});
Console.WriteLine("map " + lv_buttonmatrix_get_button_text(bm, 0) + " " + lv_buttonmatrix_get_button_text(bm, 2));

// the storage of a deleted object is freed with it
for (int i = 0; i < 12000; i++) {
    var l2 = lv_line_create(scr);
    lv_line_set_points(l2, new int[] {0, 0, 10, 10, 20, 20, 30, 30}, 4);
    lv_obj_delete(l2);
    if (i % 2000 == 0) GC.Collect();
}
Console.WriteLine("12000 lines created and deleted");

// LVGL frees a timer once its repeat count runs out: using it afterwards must not touch freed memory
int fired = 0;
var once = lv_timer_create(t => { fired++; }, 10, null);
lv_timer_set_repeat_count(once, 1);
lvgl_host_run(60);
try { lv_timer_set_period(once, 20); Console.WriteLine("no exception"); }
catch (ObjectDisposedException e) { Console.WriteLine("finished timer disposed, fired " + fired); }

