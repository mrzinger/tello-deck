#ifndef _VIDEO_OUT_H_
#define _VIDEO_OUT_H_

#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#include <gtk/gtk.h>
#include <atomic>
#include "hud.h"

class VideoOut {
public:
    VideoOut();
    ~VideoOut();

    GtkWidget *init_video_screen();
    void start_video();
    void set_hud(const HudState &state) { hud.set_state(state); }
    // Seconds since the last video frame, or a negative value before the first.
    double seconds_since_frame() const;
    // Optional. Receives every decoded frame, before the overlay is drawn on it.
    VideoAnalysis *analysis = nullptr;

private:
    GstElement *pipeline;
    GstElement *video_sink;
    Hud hud;
    std::atomic<gint64> last_frame; // g_get_monotonic_time() of the last frame
    int frame_width;
    int frame_height;

    static void gst_pad_link_elements(GstElement *element, GstPad *pad, gpointer data);
    static void overlay_caps_changed(GstElement *element, GstCaps *caps, guint window_width,
                                     guint window_height, gpointer data);
    static GstVideoOverlayComposition *draw_overlay(GstElement *element, GstSample *sample,
                                                    gpointer data);
    static GstBusSyncReply bus_sync_handler(GstBus *bus, GstMessage *message, gpointer data);
    static void realize_x11_video_widget(GtkWidget *widget, gpointer data);
};

#endif /* _VIDEO_OUT_H_ */
