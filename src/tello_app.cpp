#include "tello_app.h"
#include <math.h>
#include <chrono>
#include <thread>
#include <gtk/gtk.h>
#include <gst/gst.h>
#include <unistd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <arpa/inet.h>
#include <glib/gstdio.h>

TelloApp *TelloApp::instance = nullptr;

TelloApp::TelloApp()
    : infolabel(nullptr), main_window(nullptr), settings_window(nullptr), pid1(0), pid2(0),
      button_amount(0), controller(nullptr), controller_poll_source(0),
      sky(0), battery_percentage(0), wifi_strength(0), height(0),
      fly_speed(0), fly_time(0), targetPosition_x(0), targetPosition_y(0),
      targetPosition_z(0), targetDistance(0), save_flight_data(true)
{
    for (int i = 0; i < MAX_BUTTONS; ++i)
        buttons[i] = nullptr;
    targetDirection[0] = 0;
    targetDirection[1] = 1;
    load_settings();
}


void TelloApp::load_settings()
{
    overlay_font = "Hack, 10";
    const char *default_recording_directory = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
    if (default_recording_directory == NULL) default_recording_directory = g_get_home_dir();
    recording_directory = default_recording_directory;

    char *path = g_build_filename(g_get_user_config_dir(), "tello-deck", "settings.ini", NULL);
    GKeyFile *settings = g_key_file_new();
    GError *error = NULL;
    if (g_key_file_load_from_file(settings, path, G_KEY_FILE_NONE, &error)) {
        char *font = g_key_file_get_string(settings, "overlays", "font", NULL);
        if (font != NULL && font[0] != '\0') overlay_font = font;
        g_free(font);
        char *directory = g_key_file_get_string(settings, "recording", "directory", NULL);
        if (directory != NULL && directory[0] != 0 &&
            g_file_test(directory, G_FILE_TEST_IS_DIR))
            recording_directory = directory;
        g_free(directory);
        if (g_key_file_has_key(settings, "recording", "flight_data", NULL))
            save_flight_data = g_key_file_get_boolean(settings, "recording", "flight_data", NULL);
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
    g_key_file_set_string(settings, "overlays", "font", overlay_font.c_str());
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

void TelloApp::controller_button(SDL_GameControllerButton button)
{
    switch (button) {
    case SDL_CONTROLLER_BUTTON_START:
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[4]),
            !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[4])));
        return;
    case SDL_CONTROLLER_BUTTON_BACK:
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[1]),
            !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[1])));
        return;
    case SDL_CONTROLLER_BUTTON_A:
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[3]),
            !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[3])));
        return;
    case SDL_CONTROLLER_BUTTON_B:
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[2]),
            !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[2])));
        return;
    case SDL_CONTROLLER_BUTTON_X:
        targetPosition_x = tello.position_x;
        targetPosition_y = tello.position_y;
        targetPosition_z = tello.position_z;
        return;
    case SDL_CONTROLLER_BUTTON_Y:
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[5]),
            !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[5])));
        return;
    default:
        return;
    }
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
        case SDL_CONTROLLERAXISMOTION:
            if (controller != nullptr &&
                SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller)) ==
                    event.caxis.which)
                controller_axis(static_cast<SDL_GameControllerAxis>(event.caxis.axis),
                                event.caxis.value);
            break;
        }
    }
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
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[4]),
            !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[4])));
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
    if (pid2 <= 0) return;
    kill(pid2, SIGTERM);
    pid2 = 0;
}

void TelloApp::button_callback_static(GtkWidget *widget, gpointer ptr)
{
    if (instance) instance->button_callback(widget, (long)ptr);
}

void TelloApp::toggle_button(GtkWidget *widget, int value)
{
    g_signal_handlers_block_by_func(widget, (gpointer)TelloApp::button_callback_static, NULL);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), value);
    g_signal_handlers_unblock_by_func(widget, (gpointer)TelloApp::button_callback_static, NULL);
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
    video_out.set_font(overlay_font.c_str());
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

    GtkWidget *description = gtk_label_new("Font used for the altitude, battery, and Wi-Fi overlays.");
    gtk_label_set_xalign(GTK_LABEL(description), 0);
    gtk_box_pack_start(GTK_BOX(content), description, FALSE, FALSE, 0);

    GtkWidget *font_button = gtk_font_button_new_with_font(overlay_font.c_str());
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
    char label[64];
    switch (id) {
    case 26:
        if(wifi_strength != tello.wifi_strength) {
            wifi_strength = tello.wifi_strength;
            sprintf(label, "%d%%", wifi_strength);
            video_out.set_label(WIFI_LBL, label);
        }
        break;
    case 86:
        if (sky != tello.sky) {
            sky = tello.sky;
            toggle_button(buttons[4], sky);
        }
        if(battery_percentage != tello.battery_percentage) {
            battery_percentage = tello.battery_percentage;
            sprintf(label, "%d%%", battery_percentage);
            video_out.set_label(BAT_LBL, label);
        }
        if(height != tello.height) {
            height = tello.height;
            sprintf(label, "%.1fm", height/10.0);
            video_out.set_label(ALT_LBL, label);
        }
        int new_fly_speed = sqrt(tello.north_speed*tello.north_speed + tello.east_speed*tello.east_speed);
        if(fly_speed != new_fly_speed || fly_time != tello.fly_time) {
            fly_speed = new_fly_speed;
            fly_time = tello.fly_time;
            sprintf(label, "%.1fm/s  %.2d:%.2d", fly_speed/10.0, fly_time/600, (fly_time/10)%60);
            gtk_label_set_text(GTK_LABEL(infolabel), label);
        }
        break;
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
    camera_socket1.reset(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    camera_socket2.reset(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));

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

void TelloApp::on_activate(GtkApplication *app)
{
    GtkWidget *window = gtk_application_window_new(app);
    main_window = window;
    gtk_window_set_title(GTK_WINDOW(window), replay_path.empty() ? "Tello" : "Tello (replay)");
    gtk_window_set_icon_name(GTK_WINDOW(window), "io.github.mrzinger.TelloDeck");
    gtk_window_set_default_size(GTK_WINDOW(window), 1200, 800);
    g_signal_connect(window, "key_press_event", G_CALLBACK(TelloApp::key_callback_static), this);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window), vbox);

    GtkWidget *video_screen = video_out.init_video_screen();
    gtk_widget_set_vexpand(video_screen, TRUE);
    gtk_widget_set_hexpand(video_screen, TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), video_screen, TRUE, TRUE, 0);
    video_out.set_font(overlay_font.c_str());

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_set_homogeneous(GTK_BOX(box), TRUE);
    gtk_widget_set_vexpand(box, FALSE);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_widget_set_valign(box, GTK_ALIGN_END);
    gtk_box_pack_start(GTK_BOX(vbox), box, FALSE, TRUE, 0);

    GtkWidget *actionbar = gtk_action_bar_new();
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
    gtk_action_bar_pack_end(GTK_ACTION_BAR(actionbar), infolabel);

    gtk_widget_show_all(window);
    gtk_widget_hide(buttons[0]);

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
    if (controller_poll_source != 0) {
        g_source_remove(controller_poll_source);
        controller_poll_source = 0;
    }
    close_controller();
    SDL_QuitSubSystem(controller_subsystems);
    return status;
}
