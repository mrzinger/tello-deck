#include "tello_app.h"
#include <math.h>
#include <chrono>
#include <thread>
#include <gtk/gtk.h>
#include <gst/gst.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <arpa/inet.h>
#include <glib/gstdio.h>
#include <fontconfig/fontconfig.h>

static const char *DEFAULT_FONT = "B612";
static const char *TEXT_SIZES[] = {"Small", "Medium", "Large"};
static const float TEXT_SCALES[] = {0.85f, 1.0f, 1.2f};
static const gint64 TAKEOFF_HOLD_US = G_USEC_PER_SEC;

TelloApp *TelloApp::instance = nullptr;

TelloApp::TelloApp()
    : infolabel(nullptr), main_window(nullptr), settings_window(nullptr), pid1(0), pid2(0),
      button_amount(0), controller(nullptr), controller_poll_source(0),
      sky(0), have_status(false), have_attitude(false), takeoff_yaw(0), takeoff_pressed(0),
      space_down(false), recording_started(0), menu_open(false), menu_row(0),
      minimal_instruments(false), text_size(1), targetPosition_x(0), targetPosition_y(0),
      targetPosition_z(0), targetDistance(0), save_flight_data(true)
{
    for (int i = 0; i < MAX_BUTTONS; ++i)
        buttons[i] = nullptr;
    targetDirection[0] = 0;
    targetDirection[1] = 1;
    video_out.analysis = &analysis;
    load_settings();
}


void TelloApp::load_settings()
{
    overlay_font = DEFAULT_FONT;
    const char *default_recording_directory = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
    if (default_recording_directory == NULL) default_recording_directory = g_get_home_dir();
    recording_directory = default_recording_directory;

    char *path = g_build_filename(g_get_user_config_dir(), "tello-deck", "settings.ini", NULL);
    GKeyFile *settings = g_key_file_new();
    GError *error = NULL;
    if (g_key_file_load_from_file(settings, path, G_KEY_FILE_NONE, &error)) {
        char *font = g_key_file_get_string(settings, "overlays", "font", NULL);
        // "Hack, 10" was the default before the overlay had its own font.
        if (font != NULL && font[0] != '\0' && strcmp(font, "Hack, 10") != 0)
            overlay_font = font;
        g_free(font);
        char *directory = g_key_file_get_string(settings, "recording", "directory", NULL);
        if (directory != NULL && directory[0] != 0 &&
            g_file_test(directory, G_FILE_TEST_IS_DIR))
            recording_directory = directory;
        g_free(directory);
        minimal_instruments = g_key_file_get_boolean(settings, "overlays", "minimal", NULL);
        if (g_key_file_has_key(settings, "overlays", "text_size", NULL))
            text_size = CLAMP(g_key_file_get_integer(settings, "overlays", "text_size", NULL), 0, 2);
        if (g_key_file_has_key(settings, "recording", "flight_data", NULL))
            save_flight_data = g_key_file_get_boolean(settings, "recording", "flight_data", NULL);
        analysis.configure(settings);
        for (size_t i = 0; i < analysis.count(); ++i)
            if (g_key_file_get_boolean(settings, "analysis", analysis.id(i), NULL))
                analysis.set_enabled(i, true);
    } else if (error != NULL &&
               !g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
        g_warning("Could not load settings from %s: %s", path, error->message);
    }
    g_clear_error(&error);
    g_key_file_unref(settings);
    g_free(path);
}

void TelloApp::save_settings() const
{
    char *directory = g_build_filename(g_get_user_config_dir(), "tello-deck", NULL);
    if (g_mkdir_with_parents(directory, 0700) != 0) {
        g_warning("Could not create settings directory %s", directory);
        g_free(directory);
        return;
    }

    char *path = g_build_filename(directory, "settings.ini", NULL);
    GKeyFile *settings = g_key_file_new();
    // Start from the saved file, to keep settings that are only edited there.
    g_key_file_load_from_file(settings, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    for (size_t i = 0; i < analysis.count(); ++i)
        g_key_file_set_boolean(settings, "analysis", analysis.id(i), analysis.enabled(i));
    g_key_file_set_string(settings, "overlays", "font", overlay_font.c_str());
    g_key_file_set_boolean(settings, "overlays", "minimal", minimal_instruments);
    g_key_file_set_integer(settings, "overlays", "text_size", text_size);
    g_key_file_set_string(settings, "recording", "directory", recording_directory.c_str());
    g_key_file_set_boolean(settings, "recording", "flight_data", save_flight_data);
    gsize length = 0;
    GError *error = NULL;
    char *contents = g_key_file_to_data(settings, &length, &error);
    if (contents != NULL) {
        if (!g_file_set_contents(path, contents, length, &error))
            g_warning("Could not save settings to %s: %s", path, error->message);
        g_free(contents);
    } else if (error != NULL) {
        g_warning("Could not prepare settings for saving: %s", error->message);
    }
    g_clear_error(&error);
    g_key_file_unref(settings);
    g_free(path);
    g_free(directory);
}

void TelloApp::toggle(ButtonId id)
{
    GtkToggleButton *button = GTK_TOGGLE_BUTTON(buttons[id]);
    gtk_toggle_button_set_active(button, !gtk_toggle_button_get_active(button));
}

bool TelloApp::is_airborne() const
{
    // The drone reports takeoff a moment after the command is sent.
    return tello.sky || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[PAN_UP_BUTTON]));
}

// Landing takes one tap. Takeoff only happens in update_hud(), once the button
// has been held long enough, so that a stray press cannot start the drone.
void TelloApp::takeoff_button_pressed()
{
    if (!is_airborne()) {
        if (takeoff_pressed == 0 && have_status) takeoff_pressed = g_get_monotonic_time();
        return;
    }
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[PAN_UP_BUTTON])))
        toggle(PAN_UP_BUTTON);
    else
        tello.land();
}

void TelloApp::controller_button(SDL_GameControllerButton button)
{
    switch (button) {
    case SDL_CONTROLLER_BUTTON_START:
        takeoff_button_pressed();
        return;
    case SDL_CONTROLLER_BUTTON_BACK:
        toggle(MEDIA_FLOPPY_BUTTON);
        return;
    case SDL_CONTROLLER_BUTTON_A:
        toggle(SPEEDOMETER_BUTTON);
        return;
    case SDL_CONTROLLER_BUTTON_B:
        toggle(VIDEO_DISPLAY_BUTTON);
        return;
    case SDL_CONTROLLER_BUTTON_X:
        targetPosition_x = tello.position_x;
        targetPosition_y = tello.position_y;
        targetPosition_z = tello.position_z;
        return;
    case SDL_CONTROLLER_BUTTON_Y:
        toggle(INPUT_GAMING_BUTTON);
        return;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
        menu_open = !menu_open;
        return;
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
        menu_move(-1);
        return;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        menu_move(1);
        return;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        menu_change(-1);
        return;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        menu_change(1);
        return;
    default:
        return;
    }
}

// The fixed rows, then one switch for each video analysis feature.
static const int FIXED_MENU_ROWS = 6;

int TelloApp::menu_rows() const
{
    return FIXED_MENU_ROWS + analysis.count();
}

void TelloApp::menu_move(int rows)
{
    if (menu_open) menu_row = (menu_row + rows + menu_rows()) % menu_rows();
}

void TelloApp::menu_change(int direction)
{
    if (!menu_open) return;
    if (menu_row >= FIXED_MENU_ROWS) {
        const size_t index = menu_row - FIXED_MENU_ROWS;
        analysis.set_enabled(index, !analysis.enabled(index));
        save_settings();
        return;
    }
    switch (menu_row) {
    case 0: toggle(VIDEO_DISPLAY_BUTTON); return;
    case 1: toggle(SPEEDOMETER_BUTTON); return;
    case 2: toggle(MEDIA_FLOPPY_BUTTON); return;
    case 3: minimal_instruments = !minimal_instruments; break;
    case 4: text_size = CLAMP(text_size + direction, 0, 2); break;
    case 5: show_settings(); return;
    }
    save_settings();
}

// Runs on the GTK thread for every controller poll. Copies what the overlay
// needs, so that the video thread never reads the application's own state.
void TelloApp::update_hud()
{
    const gint64 now = g_get_monotonic_time();
    float hold = 0;
    if (takeoff_pressed != 0) {
        hold = (float)(now - takeoff_pressed) / TAKEOFF_HOLD_US;
        if (is_airborne()) {
            takeoff_pressed = 0;
        } else if (hold >= 1) {
            takeoff_pressed = 0;
            toggle(PAN_UP_BUTTON);
        }
    }

    // The drone's axes are forward, right and down. Tello stores them as z, x, y.
    const float w = tello.rotation_w, forward = tello.rotation_z;
    const float right = tello.rotation_x, down = tello.rotation_y;
    const float yaw = atan2f(2 * (forward * right + w * down), 1 - 2 * (right * right + down * down));
    if (have_attitude && !tello.sky) takeoff_yaw = yaw;

    HudState hud;
    hud.connected = have_status;
    hud.airborne = is_airborne();
    const float degrees = 180 / G_PI;
    if (have_attitude) {
        hud.pitch = asinf(CLAMP(2 * (w * right - down * forward), -1, 1)) * degrees;
        hud.roll = atan2f(2 * (w * forward + right * down),
                          1 - 2 * (forward * forward + right * right)) * degrees;
        hud.heading = (yaw - takeoff_yaw) * degrees;
        hud.home_bearing = (atan2f(targetPosition_x - tello.position_x,
                                   targetPosition_z - tello.position_z) - takeoff_yaw) * degrees;
    }
    hud.speed = hypotf(tello.north_speed, tello.east_speed) / 10;
    hud.height = tello.height / 10.0f;
    hud.battery = tello.battery_percentage;
    hud.wifi = tello.wifi_strength;
    hud.fly_seconds = tello.fly_time / 10;
    if (recording_started != 0) hud.record_seconds = (now - recording_started) / G_USEC_PER_SEC;
    hud.fast = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[SPEEDOMETER_BUTTON]));
    hud.wide = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[VIDEO_DISPLAY_BUTTON]));
    hud.returning = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[INPUT_GAMING_BUTTON]));
    hud.takeoff_hold = hold;
    hud.minimal = minimal_instruments;
    hud.text_scale = TEXT_SCALES[text_size];
    PangoFontDescription *font = pango_font_description_from_string(overlay_font.c_str());
    const char *family = pango_font_description_get_family(font);
    hud.font = family != NULL ? family : DEFAULT_FONT;
    pango_font_description_free(font);
    hud.menu_open = menu_open;
    hud.menu_row = menu_row;
    if (menu_open) {
        char *folder = g_path_get_basename(recording_directory.c_str());
        hud.menu = {
            {"Camera view", hud.wide ? "Wide" : "Standard"},
            {"Speed", hud.fast ? "Fast" : "Normal"},
            {"Record flight", recording_started != 0 ? "On" : "Off"},
            {"Instruments", minimal_instruments ? "Minimal" : "Full"},
            {"Text size", TEXT_SIZES[text_size]},
            {"Save flights to", folder},
        };
        g_free(folder);
        for (size_t i = 0; i < analysis.count(); ++i)
            hud.menu.emplace_back(analysis.name(i), analysis.status(i));
    }
    hud.labels = analysis.labels();
    video_out.set_hud(hud);
    update_status_text();
}

// The overlay is part of the video, so it freezes when the video does. This line
// below the video keeps the vital numbers live whenever frames stop arriving.
void TelloApp::update_status_text()
{
    const double age = video_out.seconds_since_frame();
    const bool show = age < 0 || age > 1;
    std::string text;
    if (show && !have_status) {
        text = "Waiting for the drone. Turn it on and join its Wi-Fi network.";
    } else if (show) {
        char numbers[128];
        snprintf(numbers, sizeof(numbers), "No video from the drone.   Battery %d%%   Height %.1f m",
                 tello.battery_percentage, tello.height / 10.0);
        text = numbers;
    }
    if (text == status_text && gtk_widget_get_visible(infolabel) == show) return;
    status_text = text;
    gtk_label_set_text(GTK_LABEL(infolabel), text.c_str());
    gtk_widget_set_visible(infolabel, show);
}

void TelloApp::controller_axis(SDL_GameControllerAxis axis, Sint16 value)
{
    float v = (value + 0.5) / 32767.5;
    if (v > -0.2 && v < 0.2) v = 0;
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[5])) == TRUE) {
        if (v == 0) return;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[5]), FALSE);
    }
    switch (axis) {
        case SDL_CONTROLLER_AXIS_LEFTX: tello.left_x = v; break;
        case SDL_CONTROLLER_AXIS_LEFTY: tello.left_y = -v; break;
        case SDL_CONTROLLER_AXIS_RIGHTX: tello.right_x = v; break;
        case SDL_CONTROLLER_AXIS_RIGHTY: tello.right_y = -v; break;
        default: break;
    }
}

void TelloApp::close_controller()
{
    if (controller == nullptr) return;
    SDL_GameControllerClose(controller);
    controller = nullptr;
    takeoff_pressed = 0;
}

int TelloApp::open_controller(int device_index)
{
    if (controller != nullptr && SDL_GameControllerGetAttached(controller))
        return 0;

    close_controller();
    int first = device_index >= 0 ? device_index : 0;
    int last = device_index >= 0 ? device_index + 1 : SDL_NumJoysticks();
    for (int i = first; i < last; ++i) {
        if (!SDL_IsGameController(i)) continue;
        controller = SDL_GameControllerOpen(i);
        if (controller != nullptr) {
            printf("Controller: %s\n", SDL_GameControllerName(controller));
            return 0;
        }
    }
    fprintf(stderr, "No game controller found: %s\n", SDL_GetError());
    return -1;
}

gboolean TelloApp::poll_controller()
{
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
        case SDL_CONTROLLERDEVICEADDED:
            if (controller == nullptr) open_controller(event.cdevice.which);
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (controller != nullptr &&
                SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller)) ==
                    event.cdevice.which) {
                close_controller();
                open_controller();
            }
            break;
        case SDL_CONTROLLERBUTTONDOWN:
            if (controller != nullptr &&
                SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller)) ==
                    event.cbutton.which)
                controller_button(static_cast<SDL_GameControllerButton>(event.cbutton.button));
            break;
        case SDL_CONTROLLERBUTTONUP:
            if (event.cbutton.button == SDL_CONTROLLER_BUTTON_START) takeoff_pressed = 0;
            break;
        case SDL_CONTROLLERAXISMOTION:
            if (controller != nullptr &&
                SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller)) ==
                    event.caxis.which)
                controller_axis(static_cast<SDL_GameControllerAxis>(event.caxis.axis),
                                event.caxis.value);
            break;
        }
    }
    update_hud();
    return G_SOURCE_CONTINUE;
}

gboolean TelloApp::poll_controller_static(gpointer ptr)
{
    return static_cast<TelloApp*>(ptr)->poll_controller();
}

gboolean TelloApp::key_callback(GtkWidget *widget, GdkEventKey *event)
{
    switch (event->keyval) {
    case GDK_KEY_space:
        // Holding the key repeats it, and a repeat after takeoff would land.
        if (!space_down) takeoff_button_pressed();
        space_down = true;
        return TRUE;
    case GDK_KEY_Tab:
        menu_open = !menu_open;
        return TRUE;
    case GDK_KEY_Up:
        menu_move(-1);
        return TRUE;
    case GDK_KEY_Down:
        menu_move(1);
        return TRUE;
    case GDK_KEY_Left:
        menu_change(-1);
        return TRUE;
    case GDK_KEY_Right:
        menu_change(1);
        return TRUE;
    case GDK_KEY_Return:
        open_controller();
        return TRUE;
    case GDK_KEY_F11:
        if (gdk_window_get_state(gtk_widget_get_window(main_window)) &
            GDK_WINDOW_STATE_FULLSCREEN)
            gtk_window_unfullscreen(GTK_WINDOW(main_window));
        else
            gtk_window_fullscreen(GTK_WINDOW(main_window));
        return TRUE;
    }
    return FALSE;
}

gboolean TelloApp::key_release_static(GtkWidget *widget, GdkEventKey *event, gpointer ptr)
{
    if (event->keyval != GDK_KEY_space) return FALSE;
    TelloApp *self = static_cast<TelloApp*>(ptr);
    self->takeoff_pressed = 0;
    self->space_down = false;
    return TRUE;
}

gboolean TelloApp::key_callback_static(GtkWidget *widget, GdkEventKey *event, gpointer ptr)
{
    TelloApp *self = static_cast<TelloApp*>(ptr);
    return self->key_callback(widget, event);
}

void TelloApp::button_callback(GtkWidget *widget, long id)
{
    switch (id) {
    case 0:
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) == FALSE) {
            if (pid1 <= 0) return;
            kill(pid1, SIGTERM);
            pid1 = 0;
        } else {
            if (pid1 > 0) return;
            pid1 = fork();
            if(pid1 == 0) {
                exit(EXIT_SUCCESS);
            }
        }
        return;
    case 1:
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) == FALSE) {
            stop_recording();
        } else {
            start_recording();
        }
        return;
    case 2:
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) == FALSE)
            tello.camera_mode(0);
        else
            tello.camera_mode(1);
        return;
    case 3:
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) == FALSE)
            tello.speed_mode = 0;
        else
            tello.speed_mode = 1;
        return;
    case 4:
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) == FALSE)
            tello.land();
        else
            tello.takeoff();
        return;
    }
}

void TelloApp::start_recording()
{
    if (pid2 > 0) return;

    // The video and the flight log share one name so that they stay together.
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    char filename[96];
    snprintf(filename, sizeof(filename), "tello%ld.%09ld", ts.tv_sec, ts.tv_nsec);
    char *base = g_build_filename(recording_directory.c_str(), filename, NULL);
    const std::string video_path = std::string(base) + ".mp4";
    const std::string log_path = std::string(base) + ".tellorec";
    g_free(base);

    pid2 = fork();
    if (pid2 == 0) {
        execlp("ffmpeg", "ffmpeg", "-n", "-use_wallclock_as_timestamps", "1",
               "-framerate", "30", "-i", "udp://0.0.0.0:11112", "-c", "copy",
               video_path.c_str(), NULL);
        _exit(EXIT_FAILURE);
    }

    recording_started = g_get_monotonic_time();

    // A replayed flight is already saved, so only live flights are logged.
    if (save_flight_data && replay_path.empty()) {
        if (!flight_recorder.start(log_path.c_str()))
            g_warning("Could not save flight data to %s", log_path.c_str());
        else
            tello.request_iframe(); // so that the replayed video can start at once
    }
}

void TelloApp::stop_recording()
{
    flight_recorder.stop();
    recording_started = 0;
    if (pid2 <= 0) return;
    const pid_t ffmpeg = pid2;
    pid2 = 0;
    kill(ffmpeg, SIGTERM);

    // ffmpeg only notices the signal when a packet arrives, which never happens
    // once the drone is gone. Send empty H.264 delimiters until it has finished
    // the file, on another thread so that the sticks keep responding.
    if (recording_finisher.joinable()) recording_finisher.join();
    recording_finisher = std::thread([ffmpeg] {
        const uint8_t delimiter[] = {0, 0, 0, 1, 9, 0xF0};
        struct sockaddr_in address;
        memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_port = htons(11112);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Socket wake(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP));
        for (int i = 0; i < 100; ++i) {
            if (waitpid(ffmpeg, NULL, WNOHANG) != 0) return;
            sendto(wake, delimiter, sizeof(delimiter), 0, (struct sockaddr *)&address, sizeof(address));
            usleep(20000);
        }
        kill(ffmpeg, SIGKILL);
        waitpid(ffmpeg, NULL, 0);
    });
}

void TelloApp::button_callback_static(GtkWidget *widget, gpointer ptr)
{
    if (instance) instance->button_callback(widget, (long)ptr);
}

void TelloApp::toggle_button(GtkWidget *widget, int value)
{
    // Match on the function alone. The handler data is the button number, and a
    // handler left unblocked here would send takeoff or land to the drone.
    gpointer callback = (gpointer)TelloApp::button_callback_static;
    g_signal_handlers_block_matched(widget, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, callback, NULL);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), value);
    g_signal_handlers_unblock_matched(widget, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, callback, NULL);
}


void TelloApp::settings_button_callback_static(GtkWidget *widget, gpointer ptr)
{
    static_cast<TelloApp*>(ptr)->show_settings();
}

void TelloApp::font_changed_static(GtkFontButton *button, gpointer ptr)
{
    static_cast<TelloApp*>(ptr)->font_changed(button);
}

void TelloApp::font_changed(GtkFontButton *button)
{
    char *font = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(button));
    if (font == NULL || font[0] == '\0') return;
    overlay_font = font;
    g_free(font);
    save_settings();
}

void TelloApp::recording_directory_changed_static(GtkFileChooserButton *button, gpointer ptr)
{
    static_cast<TelloApp*>(ptr)->recording_directory_changed(button);
}

void TelloApp::recording_directory_changed(GtkFileChooserButton *button)
{
    char *directory = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(button));
    if (directory == NULL) return;
    recording_directory = directory;
    g_free(directory);
    save_settings();
}

void TelloApp::save_flight_data_toggled_static(GtkToggleButton *button, gpointer ptr)
{
    TelloApp *self = static_cast<TelloApp*>(ptr);
    self->save_flight_data = gtk_toggle_button_get_active(button);
    self->save_settings();
}

void TelloApp::settings_window_destroyed_static(GtkWidget *widget, gpointer ptr)
{
    TelloApp *self = static_cast<TelloApp*>(ptr);
    if (self != NULL) self->settings_window = nullptr;
}

void TelloApp::show_settings()
{
    if (settings_window != nullptr) {
        gtk_window_present(GTK_WINDOW(settings_window));
        return;
    }

    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    settings_window = window;
    gtk_window_set_title(GTK_WINDOW(window), "Settings");
    gtk_window_set_transient_for(GTK_WINDOW(window), GTK_WINDOW(main_window));
    gtk_window_set_modal(GTK_WINDOW(window), TRUE);
    g_signal_connect(window, "destroy", G_CALLBACK(TelloApp::settings_window_destroyed_static), this);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(content), 18);
    gtk_container_add(GTK_CONTAINER(window), content);

    GtkWidget *description = gtk_label_new("Font used in the flight overlay.");
    gtk_label_set_xalign(GTK_LABEL(description), 0);
    gtk_box_pack_start(GTK_BOX(content), description, FALSE, FALSE, 0);

    GtkWidget *font_button = gtk_font_button_new_with_font(overlay_font.c_str());
    gtk_font_chooser_set_level(GTK_FONT_CHOOSER(font_button), GTK_FONT_CHOOSER_LEVEL_FAMILY);
    gtk_font_button_set_title(GTK_FONT_BUTTON(font_button), "Overlay font");
    gtk_widget_set_hexpand(font_button, TRUE);
    g_signal_connect(font_button, "font-set", G_CALLBACK(TelloApp::font_changed_static), this);
    gtk_box_pack_start(GTK_BOX(content), font_button, FALSE, FALSE, 0);

    GtkWidget *recording_label = gtk_label_new("Folder where video recordings are saved.");
    gtk_label_set_xalign(GTK_LABEL(recording_label), 0);
    gtk_box_pack_start(GTK_BOX(content), recording_label, FALSE, FALSE, 0);

    GtkWidget *recording_directory_button = gtk_file_chooser_button_new(
        "Recording location", GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
    gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(recording_directory_button),
                                  recording_directory.c_str());
    gtk_widget_set_hexpand(recording_directory_button, TRUE);
    g_signal_connect(recording_directory_button, "file-set",
                     G_CALLBACK(TelloApp::recording_directory_changed_static), this);
    gtk_box_pack_start(GTK_BOX(content), recording_directory_button, FALSE, FALSE, 0);

    GtkWidget *flight_data_button = gtk_check_button_new_with_label(
        "Save flight data with each video, for replay");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(flight_data_button), save_flight_data);
    g_signal_connect(flight_data_button, "toggled",
                     G_CALLBACK(TelloApp::save_flight_data_toggled_static), this);
    gtk_box_pack_start(GTK_BOX(content), flight_data_button, FALSE, FALSE, 0);

    gtk_widget_show_all(window);
}

gboolean TelloApp::update_gui(long id)
{
    if (id == 86) {
        have_status = true;
        if (sky != tello.sky) {
            sky = tello.sky;
            toggle_button(buttons[PAN_UP_BUTTON], sky);
        }
    } else if (id == 2048) {
        have_attitude = true;
    }
    return FALSE;
}

gboolean TelloApp::update_gui_static(gpointer ptr)
{
    if(instance) return instance->update_gui((long)ptr);
    return FALSE;
}

void TelloApp::tello_data_callback(int id)
{
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[5])) == TRUE) {
        if (id == 29) {
            targetDirection[0] = targetPosition_x - tello.position_x;
            targetDirection[1] = targetPosition_z - tello.position_z;
            targetDistance = hypot(targetDirection[0], targetDirection[1]);
            float l = 1 / sqrt(targetDirection[0] * targetDirection[0] + targetDirection[1] * targetDirection[1]);
            targetDirection[0] *= l; targetDirection[1] *= l;
        }
        if (id == 2048) {
            tello.left_y = 0;
            tello.right_x = 0;
            if (targetDistance > 2) {
                float q[] = {tello.rotation_x, tello.rotation_y, tello.rotation_z, tello.rotation_w};
                float v[] = {2 * (q[0]*q[2] + q[3]*q[1]), 1 - 2 * (q[0]*q[0] + q[1]*q[1])};
                float l = 1 / sqrt(v[0] * v[0] + v[1] * v[1]);
                v[0] *= l; v[1] *= l;
                float a = atan2(v[0]*targetDirection[1]-v[1]*targetDirection[0], v[0]*targetDirection[0]+v[1]*targetDirection[1]);
                if (a < -1) a = -1; else if (a > 1) a = 1;
                tello.left_x = -a;
                if (a > -0.2 && a < 0.2) tello.right_y = 0.4; else tello.right_y = 0;
            } else {
                tello.left_x = 0;
                tello.right_y = 0;
            }
        }
    }
    g_idle_add(TelloApp::update_gui_static, (void*)(long)id);
}

void TelloApp::tello_data_callback_static(int id)
{
    if(instance) instance->tello_data_callback(id);
}

void TelloApp::tello_camera_callback(uint8_t *data, int size)
{
    if ((data[0] % 32) == 0 && data[1] == 0)
        tello.request_iframe();
    sendto(camera_socket1, &data[2], size-2, 0, (struct sockaddr *)&camera_address1, sizeof(camera_address1));
    sendto(camera_socket2, &data[2], size-2, 0, (struct sockaddr *)&camera_address2, sizeof(camera_address2));
}

void TelloApp::tello_camera_callback_static(uint8_t *data, int size)
{
    if(instance) instance->tello_camera_callback(data, size);
}

void TelloApp::connection_thread()
{
    while (tello.connect(6038, 2) < 0) printf("Connection Failed\n");
    printf("Connected\n");
    open_video();
}

void TelloApp::open_video()
{
    camera_socket1.reset(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP));
    camera_socket2.reset(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP));

    memset(&camera_address1, 0, sizeof(camera_address1));
    camera_address1.sin_family = AF_INET;
    camera_address1.sin_port = htons(11111);
    inet_pton(AF_INET, "0.0.0.0", &(camera_address1.sin_addr));

    memset(&camera_address2, 0, sizeof(camera_address2));
    camera_address2.sin_family = AF_INET;
    camera_address2.sin_port = htons(11112);
    inet_pton(AF_INET, "0.0.0.0", &(camera_address2.sin_addr));

    tello.data_callback = &TelloApp::tello_data_callback_static;
    tello.camera_callback = &TelloApp::tello_camera_callback_static;
    video_out.start_video();
}

void TelloApp::connection_thread_entry(TelloApp *self)
{
    self->connection_thread();
}

// Feeds a saved flight through the same code as a live one. The drone sockets
// stay closed, so nothing is ever sent to a drone during a replay.
void TelloApp::replay_thread()
{
    FlightLogReader reader;
    if (!reader.open(replay_path.c_str())) {
        g_printerr("Could not open flight log %s\n", replay_path.c_str());
        return;
    }
    open_video();

    const auto start = std::chrono::steady_clock::now();
    FlightRecord record;
    uint8_t package[2048];
    while (reader.next(record)) {
        const int size = record.payload.size();
        if (record.type == RECORD_COMMAND || size == 0 || size > 1460) continue;
        std::this_thread::sleep_until(start + std::chrono::microseconds(record.time_us));
        memset(package, 0, sizeof(package));
        memcpy(package, record.payload.data(), size);
        if (record.type == RECORD_TELEMETRY)
            tello.handle_data_packet(package, size);
        else if (record.type == RECORD_CAMERA)
            tello.handle_camera_packet(package, size);
    }
    printf("Replay finished\n");
}

void TelloApp::replay_thread_entry(TelloApp *self)
{
    self->replay_thread();
}

void TelloApp::create_button(const char *icon, GtkWidget *container, int toggle)
{
    static const char *descriptions[MAX_BUTTONS] = {
        "Video", "Record", "Camera", "Speed",
        "Take off or land", "Return"
    };
    GtkWidget *button;
    if (toggle == 0) {
        button = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
        g_signal_connect(button, "clicked", G_CALLBACK(TelloApp::button_callback_static), (gpointer)(long)button_amount);
    } else {
        button = gtk_toggle_button_new();
        GtkWidget *image = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
        gtk_button_set_image(GTK_BUTTON(button), image);
        g_signal_connect(button, "toggled", G_CALLBACK(TelloApp::button_callback_static), (gpointer)(long)button_amount);
    }
    gtk_widget_set_tooltip_text(button, descriptions[button_amount]);
    atk_object_set_name(gtk_widget_get_accessible(button), descriptions[button_amount]);
    gtk_widget_set_size_request(button, 56, 56);
    gtk_action_bar_pack_start(GTK_ACTION_BAR(container), button);
    buttons[button_amount] = button;
    button_amount++;
}

// The overlay font ships with the app, next to an installed binary or in the
// source tree. Without it the overlay falls back to the system's default font.
static void load_bundled_font()
{
    char *binary = g_file_read_link("/proc/self/exe", NULL);
    if (binary == NULL) return;
    char *directory = g_path_get_dirname(binary);
    const char *places[] = {"../share/tello-deck/fonts", "data/fonts"};
    for (const char *place : places) {
        char *path = g_build_filename(directory, place, NULL);
        if (g_file_test(path, G_FILE_TEST_IS_DIR))
            FcConfigAppFontAddDir(NULL, reinterpret_cast<const FcChar8*>(path));
        g_free(path);
    }
    g_free(directory);
    g_free(binary);
}

void TelloApp::on_activate(GtkApplication *app)
{
    load_bundled_font();
    GtkWidget *window = gtk_application_window_new(app);
    main_window = window;
    gtk_window_set_title(GTK_WINDOW(window), replay_path.empty() ? "Tello" : "Tello (replay)");
    gtk_window_set_icon_name(GTK_WINDOW(window), "io.github.mrzinger.TelloDeck");
    gtk_window_set_default_size(GTK_WINDOW(window), 1200, 800);
    g_signal_connect(window, "key_press_event", G_CALLBACK(TelloApp::key_callback_static), this);
    g_signal_connect(window, "key_release_event", G_CALLBACK(TelloApp::key_release_static), this);

    gtk_widget_set_name(window, "flight-window");
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css,
        "#flight-window { background: #0B1216; color: #F4F8FA; font-size: 18px; }", -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window), vbox);

    GtkWidget *video_screen = video_out.init_video_screen();
    gtk_widget_set_vexpand(video_screen, TRUE);
    gtk_widget_set_hexpand(video_screen, TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), video_screen, TRUE, TRUE, 0);

    // Everything is drawn over the video. The buttons stay as hidden switches.
    GtkWidget *actionbar = gtk_action_bar_new();
    gtk_widget_set_no_show_all(actionbar, TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), actionbar, FALSE, TRUE, 0);

    create_button("camera-video-symbolic", actionbar, 1);
    create_button("media-record-symbolic", actionbar, 1);
    create_button("video-display-symbolic", actionbar, 1);
    create_button("speedometer-symbolic", actionbar, 1);
    create_button("pan-up-symbolic", actionbar, 1);
    create_button("input-gaming-symbolic", actionbar, 1);
    GtkWidget *settings_button = gtk_button_new_from_icon_name("emblem-system-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(settings_button, "Settings");
    atk_object_set_name(gtk_widget_get_accessible(settings_button), "Settings");
    g_signal_connect(settings_button, "clicked", G_CALLBACK(TelloApp::settings_button_callback_static), this);
    gtk_action_bar_pack_end(GTK_ACTION_BAR(actionbar), settings_button);

    infolabel = gtk_label_new("");
    gtk_widget_set_margin_top(infolabel, 12);
    gtk_widget_set_margin_bottom(infolabel, 12);
    gtk_box_pack_start(GTK_BOX(vbox), infolabel, FALSE, TRUE, 0);

    gtk_widget_show_all(window);

    if (g_getenv("SteamGameId") != nullptr || g_getenv("SteamAppId") != nullptr) {
        gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
        gtk_window_fullscreen(GTK_WINDOW(window));
    }

    open_controller();
    if (controller_poll_source == 0)
        controller_poll_source = g_timeout_add(16, poll_controller_static, this);

    if (replay_path.empty())
        std::thread(&TelloApp::connection_thread_entry, this).detach();
    else
        std::thread(&TelloApp::replay_thread_entry, this).detach();
}

void TelloApp::on_activate_static(GtkApplication *app, gpointer user_data)
{
    TelloApp *self = static_cast<TelloApp*>(user_data);
    self->on_activate(app);
}

int TelloApp::run(int argc, char *argv[])
{
    if (argc > 1 && strcmp(argv[1], "--replay") == 0) {
        FlightLogReader reader;
        if (argc != 3 || !reader.open(argv[2])) {
            fprintf(stderr, "Usage: %s --replay FLIGHT.tellorec\n", argv[0]);
            return EXIT_FAILURE;
        }
        replay_path = argv[2];
        argc = 1;
    }
    tello.recorder = &flight_recorder;

    const Uint32 controller_subsystems = SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS;

    instance = this;
    tello.camera_callback = NULL;
    tello.data_callback = NULL;

    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_InitSubSystem(controller_subsystems) < 0)
        fprintf(stderr, "Could not initialize controller support: %s\n", SDL_GetError());

    GtkApplication *app = gtk_application_new("io.github.mrzinger.TelloDeck", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(TelloApp::on_activate_static), this);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);

    tello.disconnect();
    stop_recording();
    if (recording_finisher.joinable()) recording_finisher.join();
    if (controller_poll_source != 0) {
        g_source_remove(controller_poll_source);
        controller_poll_source = 0;
    }
    close_controller();
    SDL_QuitSubSystem(controller_subsystems);
    return status;
}
