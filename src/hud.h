#ifndef HUD_H
#define HUD_H

#include <cairo.h>
#include <gst/video/video-overlay-composition.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "video_analysis.h"

// Everything the overlay shows. Angles are in degrees.
struct HudState {
    bool connected = false; // flight status has been received
    bool airborne = false;
    float pitch = 0;        // positive when the nose is up
    float roll = 0;         // positive when the right side is down
    float heading = 0;      // clockwise from the takeoff direction
    float home_bearing = 0; // direction of the return point, same reference
    float speed = 0;        // m/s
    float height = 0;       // m
    int battery = 0;
    int wifi = 0;
    int fly_seconds = 0;
    int record_seconds = -1; // negative when not recording
    bool fast = false;
    bool wide = false;
    bool returning = false;
    float takeoff_hold = 0; // 0 to 1 while the takeoff button is held
    bool menu_open = false;
    int menu_row = 0;
    std::vector<std::pair<std::string, std::string>> menu;
    std::vector<AnalysisLabel> labels; // drawn just below their positions
    bool minimal = false;
    float text_scale = 1;
    std::string font;
};

// Draws the flight overlay as small tiles on top of each video frame. A tile is
// only drawn again when what it shows changes, which keeps the cost per frame low.
class Hud {
public:
    Hud() {}
    ~Hud();
    Hud(const Hud&) = delete;
    Hud& operator=(const Hud&) = delete;

    void set_state(const HudState &state);
    // Called on the video thread for each frame of width x height pixels.
    GstVideoOverlayComposition *compose(int width, int height);

private:
    enum Align { LEFT, CENTER, RIGHT };
    struct Tile {
        std::string key;
        GstVideoOverlayRectangle *rectangle;
    };
    struct Hint {
        std::string glyph;
        std::string label;
        bool active;
    };

    std::mutex mutex;
    HudState next_state;

    // The members below are used on the video thread only.
    HudState state;
    std::map<std::string, Tile> tiles;
    GstVideoOverlayComposition *composition = nullptr;
    int width = 0;
    int height = 0;
    double scale = 1; // pixels per layout unit
    double w = 0;     // frame size in layout units
    double h = 0;

    void clear_tiles();
    void tile(const std::string &name, const std::string &key, double x, double y,
              double tile_w, double tile_h, const std::function<void(cairo_t*)> &draw);

    double text(cairo_t *cr, const std::string &value, double size, bool bold, double x,
                double center_y, Align align, unsigned color, bool outline = false) const;
    double text_width(cairo_t *cr, const std::string &value, double size, bool bold) const;
    double glyph(cairo_t *cr, const std::string &name, double x, double center_y,
                 double size, unsigned color) const;
    double hints_width(cairo_t *cr, const std::vector<Hint> &hints) const;

    void draw_status();
    void draw_heading();
    void draw_horizon();
    void draw_tape(const char *name, const char *label, const char *unit, double value, bool left);
    void draw_labels();
    void draw_hints();
    void draw_banner(const std::string &title, const std::string &detail,
                     const std::string &detail_glyph, unsigned color);
    void draw_takeoff();
    void draw_menu();
};

#endif // HUD_H
