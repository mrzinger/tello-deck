#ifndef DECODER_CHOICE_H
#define DECODER_CHOICE_H

// Makes decodebin try H.264 decoders that run on the processor before those that use
// the graphics chip. Call after gst_init(). Hardware decoders stay available as a
// fallback. Does nothing if GST_PLUGIN_FEATURE_RANK is set, so that a decoder can
// still be chosen by hand.
void prefer_software_h264_decoders();

#endif // DECODER_CHOICE_H
