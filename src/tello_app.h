#ifndef TELLO_APP_H
#define TELLO_APP_H

#include "tello.h"
#include "video_out.h"
#include "flight_log.h"
#include <SDL.h>
#include <gtk/gtk.h>
#include <gst/gst.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <string>
#include <thread>
#include "socket_wrapper.h"

class TelloApp {
public:
    TelloApp();
    int run(int argc, char *argv[]);

private:
    static TelloApp *instance;

    enum ButtonId {
        CAMERA_VIDEO_BUTTON,
        MEDIA_FLOPPY_BUTTON,
        VIDEO_DISPLAY_BUTTON,
        SPEEDOMETER_BUTTON,
        PAN_UP_BUTTON,
        INPUT_GAMING_BUTTON,
        MAX_BUTTONS
    };

    // Declared before tello, whose threads write to it.
    FlightRecorder flight_recorder;
    Tello tello;
    VideoAnalysis analysis; // declared before video_out, whose thread uses it
    VideoOut video_out;
    GtkWidget *buttons[MAX_BUTTONS];
    GtkWidget *infolabel;
    GtkWidget *main_window;
    GtkWidget *settings_window;
    pid_t pid1;
    pid_t pid2;
    std::thread recording_finisher;
    int button_amount;
    SDL_GameController *controller;
    guint controller_poll_source;
    Socket camera_socket1;
    Socket camera_socket2;
    struct sockaddr_in camera_address1;
    struct sockaddr_in camera_address2;

    int sky;
    bool have_status;
    bool have_attitude;
    float takeoff_yaw;       // radians, direction the drone faced at takeoff
    gint64 takeoff_pressed;  // monotonic time the takeoff button went down, or 0
    bool space_down;
    gint64 recording_started;
    bool menu_open;
    int menu_row;
    bool minimal_instruments;
    int text_size;
    std::string status_text;
    float targetPosition_x;
    float targetPosition_y;
    float targetPosition_z;
    float targetDirection[2];
    float targetDistance;
    std::string overlay_font;
    std::string recording_directory;
    bool save_flight_data;
    std::string replay_path;

    void controller_button(SDL_GameControllerButton button);
    void takeoff_button_pressed();
    void toggle(ButtonId id);
    bool is_airborne() const;
    int menu_rows() const;
    void menu_move(int rows);
    void menu_change(int direction);
    void update_hud();
    void update_status_text();
    void controller_axis(SDL_GameControllerAxis axis, Sint16 value);
    void close_controller();
    int open_controller(int device_index = -1);
    gboolean poll_controller();
    static gboolean poll_controller_static(gpointer ptr);

    static gboolean key_callback_static(GtkWidget *widget, GdkEventKey *event, gpointer ptr);
    static gboolean key_release_static(GtkWidget *widget, GdkEventKey *event, gpointer ptr);
    gboolean key_callback(GtkWidget *widget, GdkEventKey *event);

    static void button_callback_static(GtkWidget *widget, gpointer ptr);
    void button_callback(GtkWidget *widget, long id);
    void toggle_button(GtkWidget *widget, int value);

    void load_settings();
    void save_settings() const;
    void show_settings();
    static void settings_button_callback_static(GtkWidget *widget, gpointer ptr);
    static void font_changed_static(GtkFontButton *button, gpointer ptr);
    void font_changed(GtkFontButton *button);
    static void recording_directory_changed_static(GtkFileChooserButton *button, gpointer ptr);
    void recording_directory_changed(GtkFileChooserButton *button);
    static void save_flight_data_toggled_static(GtkToggleButton *button, gpointer ptr);
    static void settings_window_destroyed_static(GtkWidget *widget, gpointer ptr);

    static gboolean update_gui_static(gpointer ptr);
    gboolean update_gui(long id);

    static void tello_data_callback_static(int id);
    void tello_data_callback(int id);
    static void tello_camera_callback_static(uint8_t *data, int size);
    void tello_camera_callback(uint8_t *data, int size);

    void start_recording();
    void stop_recording();

    void open_video();
    void replay_thread();
    static void replay_thread_entry(TelloApp *self);
    void connection_thread();
    static void connection_thread_entry(TelloApp *self);

    void create_button(const char *icon, GtkWidget *container, int toggle);
    static void on_activate_static(GtkApplication *app, gpointer user_data);
    void on_activate(GtkApplication *app);
};

#endif // TELLO_APP_H
