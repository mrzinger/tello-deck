#include "decoder_choice.h"
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(EXIT_FAILURE); \
        } \
    } while (0)

// Stand-ins for real decoders, so that the test does not depend on installed plugins.
static void describe(gpointer element_class, const char *kind, const char *caps_name)
{
    GstElementClass *element = GST_ELEMENT_CLASS(element_class);
    gst_element_class_set_metadata(element, "Fake decoder", kind, "For tests", "Tello Deck");
    GstCaps *caps = gst_caps_new_empty_simple(caps_name);
    gst_element_class_add_pad_template(element,
        gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, caps));
    gst_caps_unref(caps);
}

static void hardware_class(gpointer c, gpointer) { describe(c, "Codec/Decoder/Video/Hardware", "video/x-h264"); }
static void software_class(gpointer c, gpointer) { describe(c, "Codec/Decoder/Video", "video/x-h264"); }
static void other_class(gpointer c, gpointer) { describe(c, "Codec/Decoder/Video/Hardware", "video/x-vp9"); }

static GstPluginFeature *add(const char *name, GClassInitFunc class_init, guint rank)
{
    const GType type = g_type_register_static_simple(GST_TYPE_ELEMENT, name, sizeof(GstElementClass),
                                                     class_init, sizeof(GstElement), NULL,
                                                     (GTypeFlags)0);
    CHECK(gst_element_register(NULL, name, rank, type));
    GstPluginFeature *feature = gst_registry_lookup_feature(gst_registry_get(), name);
    CHECK(feature != NULL);
    return feature;
}

int main()
{
    g_unsetenv("GST_PLUGIN_FEATURE_RANK");
    gst_init(NULL, NULL);
    // The ranks that vah264dec and openh264dec have in GStreamer.
    GstPluginFeature *hardware = add("fakehardwaredec", hardware_class, GST_RANK_PRIMARY + 1);
    GstPluginFeature *software = add("fakesoftwaredec", software_class, GST_RANK_MARGINAL);
    GstPluginFeature *other = add("fakeotherdec", other_class, GST_RANK_PRIMARY + 1);

    g_setenv("GST_PLUGIN_FEATURE_RANK", "fakehardwaredec:MAX", TRUE);
    prefer_software_h264_decoders();
    CHECK(gst_plugin_feature_get_rank(hardware) == GST_RANK_PRIMARY + 1);

    g_unsetenv("GST_PLUGIN_FEATURE_RANK");
    prefer_software_h264_decoders();
    CHECK(gst_plugin_feature_get_rank(software) > gst_plugin_feature_get_rank(hardware));
    // decodebin ignores decoders below this rank, and the fallback must stay.
    CHECK(gst_plugin_feature_get_rank(hardware) >= GST_RANK_MARGINAL);
    CHECK(gst_plugin_feature_get_rank(other) == GST_RANK_PRIMARY + 1);

    gst_object_unref(hardware);
    gst_object_unref(software);
    gst_object_unref(other);
    printf("decoder choice: ok\n");
    return 0;
}
