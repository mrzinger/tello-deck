#include "hud.h"
#include "camera.h"
#include <math.h>
#include <pango/pangocairo.h>

static const unsigned INK = 0xF4F8FA;
static const unsigned DARK = 0x0B1216;
static const unsigned AMBER = 0xFFC247;
static const unsigned MINT = 0x63E6E2;
static const unsigned RED = 0xFF5A4F;

static const double LAYOUT_HEIGHT = 720;
static const int LOW_BATTERY = 15;

static double wrap_degrees(double angle)
{
    return angle - 360 * floor((angle + 180) / 360);
}

static void set_color(cairo_t *cr, unsigned color, double alpha = 1)
{
    cairo_set_source_rgba(cr, (color >> 16 & 0xFF) / 255.0, (color >> 8 & 0xFF) / 255.0,
                          (color & 0xFF) / 255.0, alpha);
}

static void rounded_rectangle(cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

static void plate(cairo_t *cr, double x, double y, double w, double h, double r = 4, double alpha = 0.72)
{
    rounded_rectangle(cr, x, y, w, h, r);
    set_color(cr, 0x080E12, alpha);
    cairo_fill(cr);
}

// A light line with a dark edge stays readable on any video.
static void stroke(cairo_t *cr, unsigned color = INK, double line_width = 2.5)
{
    set_color(cr, DARK, 0.6);
    cairo_set_line_width(cr, line_width + 3.5);
    cairo_stroke_preserve(cr);
    set_color(cr, color);
    cairo_set_line_width(cr, line_width);
    cairo_stroke(cr);
}

static void line(cairo_t *cr, double x1, double y1, double x2, double y2)
{
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x2, y2);
}

static std::string format(const char *pattern, double value)
{
    char text[32];
    g_snprintf(text, sizeof(text), pattern, value);
    return text;
}

static std::string clock_text(int seconds)
{
    char text[32];
    g_snprintf(text, sizeof(text), "%02d:%02d", seconds / 60, seconds % 60);
    return text;
}

Hud::~Hud()
{
    clear_tiles();
}

void Hud::clear_tiles()
{
    for (auto &entry : tiles) gst_video_overlay_rectangle_unref(entry.second.rectangle);
    tiles.clear();
}

void Hud::set_state(const HudState &state)
{
    std::lock_guard<std::mutex> lock(mutex);
    next_state = state;
}

void Hud::tile(const std::string &name, const std::string &key, double x, double y,
               double tile_w, double tile_h, const std::function<void(cairo_t*)> &draw)
{
    const int left = CLAMP((int)floor(x * scale), 0, width);
    const int top = CLAMP((int)floor(y * scale), 0, height);
    const int right = CLAMP((int)ceil((x + tile_w) * scale), 0, width);
    const int bottom = CLAMP((int)ceil((y + tile_h) * scale), 0, height);
    if (right <= left || bottom <= top) return;

    auto found = tiles.find(name);
    if (found == tiles.end() || found->second.key != key) {
        const int pixel_w = right - left;
        const int pixel_h = bottom - top;
        const int stride = pixel_w * 4;
        GstBuffer *buffer = gst_buffer_new_allocate(NULL, stride * pixel_h, NULL);
        GstMapInfo map;
        if (buffer == NULL || !gst_buffer_map(buffer, &map, GST_MAP_WRITE)) {
            if (buffer != NULL) gst_buffer_unref(buffer);
            return;
        }
        memset(map.data, 0, map.size);
        cairo_surface_t *surface = cairo_image_surface_create_for_data(
            map.data, CAIRO_FORMAT_ARGB32, pixel_w, pixel_h, stride);
        cairo_t *cr = cairo_create(surface);
        cairo_translate(cr, -left, -top);
        cairo_scale(cr, scale, scale);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        draw(cr);
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        cairo_surface_destroy(surface);
        gst_buffer_unmap(buffer, &map);

        gst_buffer_add_video_meta(buffer, GST_VIDEO_FRAME_FLAG_NONE,
                                  GST_VIDEO_OVERLAY_COMPOSITION_FORMAT_RGB, pixel_w, pixel_h);
        GstVideoOverlayRectangle *rectangle = gst_video_overlay_rectangle_new_raw(
            buffer, left, top, pixel_w, pixel_h, GST_VIDEO_OVERLAY_FORMAT_FLAG_PREMULTIPLIED_ALPHA);
        gst_buffer_unref(buffer);
        if (found != tiles.end()) gst_video_overlay_rectangle_unref(found->second.rectangle);
        tiles[name] = Tile{key, rectangle};
    }

    GstVideoOverlayRectangle *rectangle = tiles[name].rectangle;
    if (composition == nullptr)
        composition = gst_video_overlay_composition_new(rectangle);
    else
        gst_video_overlay_composition_add_rectangle(composition, rectangle);
}

GstVideoOverlayComposition *Hud::compose(int frame_width, int frame_height)
{
    const std::string old_font = state.font;
    const float old_scale = state.text_scale;
    {
        std::lock_guard<std::mutex> lock(mutex);
        state = next_state;
    }
    if (frame_width != width || frame_height != height || state.font != old_font ||
        state.text_scale != old_scale)
        clear_tiles();
    width = frame_width;
    height = frame_height;
    scale = height / LAYOUT_HEIGHT * state.text_scale;
    w = width / scale;
    h = height / scale;
    composition = nullptr;

    if (!state.connected || width <= 0 || height <= 0) return nullptr;

    if (state.airborne) {
        const bool narrow_menu = state.menu_open && w < 1200;
        draw_horizon();
        if (!narrow_menu) draw_tape("speed", "Speed", "m/s", state.speed, true);
        draw_tape("height", "Height", "m", state.height, false);
    }
    draw_labels();
    draw_status();
    draw_heading();
    if (!state.minimal) draw_hints();
    if (state.airborne && state.battery <= LOW_BATTERY)
        draw_banner("Battery low: land now", "to land here", "menu", AMBER);
    else if (state.airborne && state.returning)
        draw_banner("Flying back", "Keeps this height. Move any stick to take over.", "", MINT);
    if (state.menu_open) draw_menu();
    else if (!state.airborne) draw_takeoff();
    return composition;
}

static PangoLayout *create_layout(cairo_t *cr, const std::string &font, const std::string &value,
                                  double size, bool bold)
{
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *description = pango_font_description_new();
    pango_font_description_set_family(description, font.c_str());
    pango_font_description_set_absolute_size(description, size * PANGO_SCALE);
    pango_font_description_set_weight(description, bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
    pango_layout_set_font_description(layout, description);
    pango_font_description_free(description);
    pango_layout_set_text(layout, value.c_str(), -1);
    return layout;
}

double Hud::text_width(cairo_t *cr, const std::string &value, double size, bool bold) const
{
    PangoLayout *layout = create_layout(cr, state.font, value, size, bold);
    PangoRectangle extents;
    pango_layout_get_extents(layout, NULL, &extents);
    g_object_unref(layout);
    return (double)extents.width / PANGO_SCALE;
}

double Hud::text(cairo_t *cr, const std::string &value, double size, bool bold, double x,
                 double center_y, Align align, unsigned color, bool outline) const
{
    PangoLayout *layout = create_layout(cr, state.font, value, size, bold);
    PangoRectangle extents;
    pango_layout_get_extents(layout, NULL, &extents);
    const double text_w = (double)extents.width / PANGO_SCALE;
    const double text_h = (double)extents.height / PANGO_SCALE;
    if (align == CENTER) x -= text_w / 2;
    else if (align == RIGHT) x -= text_w;
    cairo_move_to(cr, x, center_y - text_h / 2);
    if (outline) {
        pango_cairo_layout_path(cr, layout);
        set_color(cr, DARK, 0.85);
        cairo_set_line_width(cr, 4);
        cairo_stroke_preserve(cr);
        set_color(cr, color);
        cairo_fill(cr);
    } else {
        set_color(cr, color);
        pango_cairo_show_layout(cr, layout);
    }
    g_object_unref(layout);
    return text_w;
}

double Hud::glyph(cairo_t *cr, const std::string &name, double x, double center_y,
                  double size, unsigned color) const
{
    const double top = center_y - size / 2;
    const bool pill = name == "menu" || name == "view" || name == "L1";
    const double glyph_w = pill ? size * 1.35 : size;
    const double center_x = x + glyph_w / 2;
    set_color(cr, color);
    if (name == "dpad") {
        const double arm = size * 0.34;
        cairo_rectangle(cr, center_x - arm / 2, top, arm, size);
        cairo_rectangle(cr, x, center_y - arm / 2, size, arm);
        cairo_fill(cr);
        return glyph_w;
    }
    rounded_rectangle(cr, x, top, glyph_w, size, name == "L1" ? size * 0.25 : size / 2);
    cairo_fill(cr);

    set_color(cr, DARK);
    cairo_set_line_width(cr, size * 0.075);
    if (name == "menu") {
        for (int i = -1; i <= 1; ++i)
            line(cr, center_x - size * 0.22, center_y + i * size * 0.18,
                 center_x + size * 0.22, center_y + i * size * 0.18);
        cairo_stroke(cr);
    } else if (name == "view") {
        cairo_rectangle(cr, center_x - size * 0.26, center_y - size * 0.24, size * 0.34, size * 0.27);
        cairo_stroke(cr);
        cairo_move_to(cr, center_x - size * 0.08, center_y + size * 0.23);
        cairo_line_to(cr, center_x + size * 0.27, center_y + size * 0.23);
        cairo_line_to(cr, center_x + size * 0.27, center_y - size * 0.03);
        cairo_stroke(cr);
    } else {
        text(cr, name, size * 0.55, true, center_x, center_y, CENTER, DARK);
    }
    return glyph_w;
}

void Hud::draw_status()
{
    const bool low = state.battery <= LOW_BATTERY;
    const unsigned color = low ? AMBER : INK;
    const std::string percent = std::to_string(state.battery) + "%";
    const std::string time = clock_text(state.fly_seconds);
    tile("battery", percent + time, 40, 20, 200, 44, [&](cairo_t *cr) {
        plate(cr, 40, 20, 200, 44);
        rounded_rectangle(cr, 55.5, 33.5, 31, 17, 3);
        set_color(cr, color);
        cairo_set_line_width(cr, 2.5);
        cairo_stroke(cr);
        line(cr, 90, 39, 90, 45);
        cairo_stroke(cr);
        cairo_rectangle(cr, 59, 37, 24 * CLAMP(state.battery, 0, 100) / 100.0, 10);
        cairo_fill(cr);
        text(cr, percent, 22, true, 102, 42, LEFT, color);
        text(cr, time, 18, false, 226, 42, RIGHT, color);
    });

    const bool recording = state.record_seconds >= 0;
    const std::string signal = std::to_string(state.wifi) + "%";
    const std::string record = recording ? "REC " + clock_text(state.record_seconds) : "";
    const double plate_w = recording ? 252 : 122;
    const double left = w - 40 - plate_w;
    tile("signal", signal + record, left, 20, plate_w, 44, [&](cairo_t *cr) {
        plate(cr, left, 20, plate_w, 44);
        text(cr, signal, 22, true, w - 54, 42, RIGHT, INK);
        for (int i = 0; i < 4; ++i) {
            cairo_rectangle(cr, w - 148 + i * 8, 47 - i * 5, 5, 5 + i * 5);
            set_color(cr, INK, state.wifi > i * 25 ? 1 : 0.35);
            cairo_fill(cr);
        }
        if (recording) {
            cairo_arc(cr, left + 21, 42, 6.5, 0, 2 * M_PI);
            set_color(cr, RED);
            cairo_fill(cr);
            text(cr, record, 18, false, left + 36, 42, LEFT, INK);
        }
    });
}

void Hud::draw_heading()
{
    const double half = MIN(230, w / 2 - 320);
    if (half < 60) return;
    const double center = w / 2;
    const int heading = (int)lrint(wrap_degrees(state.heading));
    const int home = (int)lrint(wrap_degrees(state.home_bearing));
    const std::string key = std::to_string(heading) + "/" + std::to_string(home) +
        (state.minimal ? "m" : "");
    tile("heading", key, center - half - 40, 10, 2 * half + 80, 84, [&](cairo_t *cr) {
        const double spacing = 9;
        if (!state.minimal) {
            for (int angle = heading - 40; angle <= heading + 40; ++angle) {
                if (angle % 5 != 0) continue;
                const double x = center + (angle - heading) * spacing;
                if (fabs(x - center) > half) continue;
                line(cr, x, 58, x, angle % 15 == 0 ? 44 : 51);
            }
            line(cr, center - half, 58, center + half, 58);
            stroke(cr);
            for (int angle = heading - 40; angle <= heading + 40; ++angle) {
                const double x = center + (angle - heading) * spacing;
                if (angle % 15 != 0 || fabs(x - center) < 62 || fabs(x - center) > half - 10) continue;
                text(cr, std::to_string((int)wrap_degrees(angle)) + "°", 18, false, x, 30,
                     CENTER, INK, true);
            }
        }
        rounded_rectangle(cr, center - 40, 14, 80, 32, 4);
        set_color(cr, DARK);
        cairo_fill(cr);
        text(cr, std::to_string(heading) + "°", 20, true, center, 30, CENTER, INK);

        const double offset = wrap_degrees(home - heading) * spacing;
        const double x = center + CLAMP(offset, -half, half);
        cairo_move_to(cr, x, 64);
        cairo_line_to(cr, x + 13, 75);
        cairo_line_to(cr, x + 9, 75);
        cairo_line_to(cr, x + 9, 87);
        cairo_line_to(cr, x - 9, 87);
        cairo_line_to(cr, x - 9, 75);
        cairo_line_to(cr, x - 13, 75);
        cairo_close_path(cr);
        set_color(cr, DARK, 0.6);
        cairo_set_line_width(cr, 3);
        cairo_stroke_preserve(cr);
        set_color(cr, MINT);
        cairo_fill(cr);
        if (fabs(offset) > half) {
            const double side = offset > 0 ? 1 : -1;
            cairo_move_to(cr, x + side * 22, 68);
            cairo_line_to(cr, x + side * 30, 77);
            cairo_line_to(cr, x + side * 22, 86);
            stroke(cr, MINT);
        }
    });
}

void Hud::draw_horizon()
{
    const double center_x = w / 2;
    const double center_y = h / 2;
    const bool banner = state.returning || state.battery <= LOW_BATTERY;
    // Quarter-degree steps are below what the eye can follow at this size.
    const double pitch = lrint(state.pitch * 4) / 4.0;
    const double roll = lrint(state.roll * 4) / 4.0;
    const double focal = CAMERA_FOCAL_LENGTH * h;

    struct Mark { double y, inner, outer; bool dashed; };
    std::vector<Mark> marks;
    const int nearest = (int)lrint(pitch / 10) * 10;
    for (int angle = nearest - 10; angle <= nearest + 10; angle += 10) {
        if (state.minimal && angle != 0) continue;
        const double y = tan((pitch - angle) * M_PI / 180) * focal;
        if (fabs(y) > h * 0.3) continue;
        if (banner && y < -h * 0.2) continue;
        if (angle == 0) marks.push_back({y, 90, MIN(340, w / 2 - 180), false});
        else marks.push_back({y, 40, 100, angle < 0});
    }

    // Each side of each mark is its own tile, so the clear middle costs nothing.
    int index = 0;
    const double angle = -roll * M_PI / 180;
    for (const Mark &mark : marks) {
        for (int side = -1; side <= 1; side += 2, ++index) {
            // When the menu covers the left side, keep the horizon out of it.
            double outer = mark.outer;
            if (state.menu_open && side < 0) outer = MIN(outer, center_x - 390);
            if (outer <= mark.inner) continue;
            auto place = [&](double x, double &px, double &py) {
                px = center_x + x * cos(angle) - mark.y * sin(angle);
                py = center_y + x * sin(angle) + mark.y * cos(angle);
            };
            double x1, y1, x2, y2;
            place(side * mark.inner, x1, y1);
            place(side * outer, x2, y2);
            const std::string key = format("%.2f/", pitch) + format("%.2f/", roll) + format("%.0f", outer);
            tile("horizon" + std::to_string(index), key, MIN(x1, x2) - 4, MIN(y1, y2) - 4,
                 fabs(x2 - x1) + 8, fabs(y2 - y1) + 8, [&](cairo_t *cr) {
                line(cr, x1, y1, x2, y2);
                const double dashes[] = {10, 9};
                if (mark.dashed) cairo_set_dash(cr, dashes, 2, 0);
                stroke(cr);
            });
        }
    }

    tile("aim", "aim", center_x - 42, center_y - 6, 84, 26, [&](cairo_t *cr) {
        cairo_move_to(cr, center_x - 36, center_y);
        cairo_line_to(cr, center_x - 14, center_y);
        cairo_line_to(cr, center_x, center_y + 12);
        cairo_line_to(cr, center_x + 14, center_y);
        cairo_line_to(cr, center_x + 36, center_y);
        stroke(cr);
    });
}

void Hud::draw_tape(const char *name, const char *label, const char *unit, double value, bool left)
{
    const double inset = left && state.menu_open ? 410 : 56;
    const double x = left ? inset : w - inset;
    const double side = left ? 1 : -1;
    const double middle = h / 2;
    const double shown = lrint(value * 10) / 10.0;
    const std::string number = format("%.1f", shown);
    const std::string key = number + format("/%.0f", inset) + (state.minimal ? "m" : "");
    tile(name, key, left ? x - 4 : x - 134, middle - 190, 138, 346, [&](cairo_t *cr) {
        const double spacing = 64; // per whole unit
        if (!state.minimal) {
            const int first = (int)floor((shown - 150 / spacing) * 2);
            const int last = (int)ceil((shown + 150 / spacing) * 2);
            line(cr, x, middle - 150, x, middle + 150);
            for (int i = first; i <= last; ++i) {
                const double y = middle - (i / 2.0 - shown) * spacing;
                if (fabs(y - middle) > 150 || fabs(y - middle) < 30) continue;
                if (left && i < 0) continue;
                line(cr, x, y, x + side * (i % 2 == 0 ? 16 : 8), y);
            }
            stroke(cr);
            for (int i = first; i <= last; ++i) {
                const double y = middle - (i / 2.0 - shown) * spacing;
                if (i % 2 != 0 || fabs(y - middle) > 145 || fabs(y - middle) < 36) continue;
                if (left && i < 0) continue;
                text(cr, std::to_string(i / 2), 18, false, x + side * 24, y,
                     left ? LEFT : RIGHT, INK, true);
            }
        }
        const double label_w = text_width(cr, label, 18, false) + 16;
        const double label_y = middle - (state.minimal ? 58 : 188);
        plate(cr, left ? x : x - label_w, label_y, label_w, 28);
        text(cr, label, 18, false, left ? x + 8 : x - 8, label_y + 14, left ? LEFT : RIGHT, INK);

        const double number_w = text_width(cr, number, 28, true);
        const double box_w = number_w + text_width(cr, unit, 18, false) + 36;
        const double box_x = left ? x : x - box_w;
        rounded_rectangle(cr, box_x + 1, middle - 25, box_w - 2, 50, 4);
        set_color(cr, DARK);
        cairo_fill_preserve(cr);
        set_color(cr, INK);
        cairo_set_line_width(cr, 2);
        cairo_stroke(cr);
        text(cr, number, 28, true, box_x + 14, middle, LEFT, INK);
        text(cr, unit, 18, false, box_x + 22 + number_w, middle + 3, LEFT, INK);
    });
}

void Hud::draw_labels()
{
    for (size_t i = 0; i < state.labels.size(); ++i) {
        const AnalysisLabel &label = state.labels[i];
        const double label_w = 40 + 14 * g_utf8_strlen(label.text.c_str(), -1);
        const double center = label.x * w;
        double middle = label.y * h + 48;
        // Keep clear of the takeoff panel, which covers the middle of the frame.
        const bool panel = !state.airborne && !state.menu_open;
        if (panel && fabs(center - w / 2) < 200 + label_w / 2 && fabs(middle - h / 2) < 170)
            middle = h / 2 + 170;
        const std::string key = label.text + format("/%.0f", center) + format("/%.0f", middle);
        tile("label" + std::to_string(i), key, center - label_w / 2, middle - 20, label_w, 40,
             [&](cairo_t *cr) {
            plate(cr, center - label_w / 2, middle - 20, label_w, 40);
            text(cr, label.text, 24, true, center, middle, CENTER, INK);
        });
    }
}

double Hud::hints_width(cairo_t *cr, const std::vector<Hint> &hints) const
{
    double total = -10;
    for (const Hint &hint : hints) {
        const bool pill = hint.glyph == "menu" || hint.glyph == "view" || hint.glyph == "L1";
        total += 9 + (pill ? 28 * 1.35 : 28) + 9 + text_width(cr, hint.label, 18, false) + 13 + 10;
    }
    return total;
}

void Hud::draw_hints()
{
    const bool recording = state.record_seconds >= 0;
    std::vector<Hint> hints = {
        {"L1", state.menu_open ? "Close" : "Menu", state.menu_open},
        {"A", state.fast ? "Fast" : "Normal", false},
        {"B", state.wide ? "Wide" : "Standard", false},
        {"view", recording ? "Stop" : "Record", false},
    };
    if (state.airborne) {
        hints.push_back({"X", "Save point", false});
        hints.push_back({"Y", state.returning ? "Cancel" : "Return", state.returning});
        hints.push_back({"menu", "Land", state.battery <= LOW_BATTERY});
    } else {
        hints.push_back({"menu", "Hold to take off", true});
    }
    std::string key;
    for (const Hint &hint : hints) key += hint.glyph + hint.label + (hint.active ? "*" : "|");

    tile("hints", key, 0, h - 60, w, 46, [&](cairo_t *cr) {
        const double total = hints_width(cr, hints);
        const double fit = MIN(1, (w - 32) / total);
        cairo_translate(cr, w / 2, h - 37);
        cairo_scale(cr, fit, fit);
        double x = -total / 2;
        for (const Hint &hint : hints) {
            const unsigned color = hint.active ? AMBER : INK;
            const bool pill = hint.glyph == "menu" || hint.glyph == "view" || hint.glyph == "L1";
            const double glyph_w = pill ? 28 * 1.35 : 28;
            const double chip_w = 9 + glyph_w + 9 + text_width(cr, hint.label, 18, false) + 13;
            plate(cr, x, -22, chip_w, 44, 22);
            if (hint.active) {
                rounded_rectangle(cr, x + 1, -21, chip_w - 2, 42, 21);
                set_color(cr, AMBER);
                cairo_set_line_width(cr, 2);
                cairo_stroke(cr);
            }
            glyph(cr, hint.glyph, x + 9, 0, 28, color);
            text(cr, hint.label, 18, false, x + 18 + glyph_w, 0, LEFT, color);
            x += chip_w + 10;
        }
    });
}

void Hud::draw_banner(const std::string &title, const std::string &detail,
                      const std::string &detail_glyph, unsigned color)
{
    const double left = w / 2 - 250;
    tile("banner", title, left, 106, 500, 82, [&](cairo_t *cr) {
        plate(cr, left, 106, 500, 82, 6, 0.86);
        rounded_rectangle(cr, left + 1, 107, 498, 80, 5);
        set_color(cr, color);
        cairo_set_line_width(cr, 2);
        cairo_stroke(cr);
        text(cr, title, 24, true, w / 2, 133, CENTER, color);
        if (detail_glyph.empty()) {
            text(cr, detail, 18, false, w / 2, 164, CENTER, INK);
            return;
        }
        const double tap_w = text_width(cr, "Tap", 18, false);
        const double total = tap_w + 8 + 26 * 1.35 + 8 + text_width(cr, detail, 18, false);
        double x = w / 2 - total / 2;
        x += text(cr, "Tap", 18, false, x, 164, LEFT, INK) + 8;
        x += glyph(cr, detail_glyph, x, 164, 26, INK) + 8;
        text(cr, detail, 18, false, x, 164, LEFT, INK);
    });
}

void Hud::draw_takeoff()
{
    const double left = w / 2 - 200;
    const double top = h / 2 - 150;
    const int percent = (int)lrint(CLAMP(state.takeoff_hold, 0, 1) * 100);
    tile("takeoff", std::to_string(percent), left, top, 400, 288, [&](cairo_t *cr) {
        plate(cr, left, top, 400, 288, 8, 0.84);
        const double ring_y = top + 88;
        cairo_set_line_width(cr, 9);
        cairo_arc(cr, w / 2, ring_y, 52, 0, 2 * M_PI);
        set_color(cr, 0x3A464D);
        cairo_stroke(cr);
        if (percent > 0) {
            cairo_arc(cr, w / 2, ring_y, 52, -M_PI / 2, -M_PI / 2 + 2 * M_PI * percent / 100);
            set_color(cr, INK);
            cairo_stroke(cr);
        }
        glyph(cr, "menu", w / 2 - 44 * 1.35 / 2, ring_y, 44, INK);
        text(cr, "Hold to take off", 28, true, w / 2, top + 182, CENTER, INK);
        text(cr, "Let go to cancel. Clear the space", 18, false, w / 2, top + 224, CENTER, INK);
        text(cr, "around the drone first.", 18, false, w / 2, top + 248, CENTER, INK);
    });
}

void Hud::draw_menu()
{
    const double row_h = 54;
    const double left = 40;
    const double menu_w = MIN(330, w * 0.38);
    const double rows_h = row_h * state.menu.size();
    const double total_h = 56 + rows_h + 54;
    const double top = (h - total_h) / 2;
    std::string key = std::to_string(state.menu_row);
    for (const auto &item : state.menu) key += "|" + item.first + ":" + item.second;
    tile("menu", key, left, top, menu_w, total_h, [&](cairo_t *cr) {
        plate(cr, left, top, menu_w, total_h, 6, 0.84);
        text(cr, "Menu", 24, true, left + 16, top + 30, LEFT, INK);
        for (size_t i = 0; i < state.menu.size(); ++i) {
            const bool selected = (int)i == state.menu_row;
            const double y = top + 56 + i * row_h;
            if (selected) {
                cairo_rectangle(cr, left, y, menu_w, row_h);
                set_color(cr, INK);
                cairo_fill(cr);
            }
            const unsigned color = selected ? DARK : INK;
            const std::string value = selected ? "‹ " + state.menu[i].second + " ›" : state.menu[i].second;
            text(cr, state.menu[i].first, 20, selected, left + 16, y + row_h / 2, LEFT, color);
            text(cr, value, 20, selected, left + menu_w - 16, y + row_h / 2, RIGHT, color);
        }
        const double foot = top + 56 + rows_h + 27;
        glyph(cr, "dpad", left + 16, foot, 28, INK);
        text(cr, "Sticks still fly the drone", 18, false, left + 54, foot, LEFT, INK);
    });
}
