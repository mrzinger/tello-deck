#include "decoder_choice.h"
#include <gst/gst.h>

void prefer_software_h264_decoders()
{
    if (g_getenv("GST_PLUGIN_FEATURE_RANK") != NULL) return;

    GstCaps *h264 = gst_caps_new_empty_simple("video/x-h264");
    GList *all = gst_element_factory_list_get_elements(
        GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO, GST_RANK_MARGINAL);
    GList *decoders = gst_element_factory_list_filter(all, h264, GST_PAD_SINK, FALSE);
    for (GList *item = decoders; item != NULL; item = item->next) {
        GstPluginFeature *decoder = GST_PLUGIN_FEATURE(item->data);
        const guint rank = gst_plugin_feature_get_rank(decoder);
        if (gst_element_factory_list_is_type(GST_ELEMENT_FACTORY(decoder),
                                             GST_ELEMENT_FACTORY_TYPE_HARDWARE))
            gst_plugin_feature_set_rank(decoder, GST_RANK_MARGINAL);
        else if (rank < GST_RANK_SECONDARY) // OpenH264, the one in the Flatpak runtime
            gst_plugin_feature_set_rank(decoder, GST_RANK_SECONDARY);
    }
    gst_plugin_feature_list_free(decoders);
    gst_plugin_feature_list_free(all);
    gst_caps_unref(h264);
}
