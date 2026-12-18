/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../src/dsd_output.h"
#include <gst/app/gstappsink.h>
#include <stdlib.h>
#include <string.h>

static int dsd_fs = 2822400;  /* DSD64 */

static void test_dff(const char *uri, gboolean dop) {
    GstElement *player = gst_element_factory_make("playbin",NULL);
    GstElement *sink = gst_element_factory_make("appsink",NULL);
    g_assert_nonnull(player); g_assert_nonnull(sink);
    /* DSD bit rate per channel: bytes/s = fs/8; DoP frames/s = fs/16. */
    gchar *description = dop ?
        g_strdup_printf("audio/x-raw,format=S32LE,layout=interleaved,rate=%d,channels=2", dsd_fs / 16) :
        g_strdup_printf("audio/x-dsd,format=DSDU32BE,layout=interleaved,reversed-bytes=false,rate=%d,channels=2", dsd_fs / 8);
    GstCaps *caps = gst_caps_from_string(description);
    g_free(description);
    gst_app_sink_set_caps(GST_APP_SINK(sink),caps);
    gst_caps_unref(caps);
    g_object_set(sink,"sync",FALSE,NULL);
    GstElement *bin = gm_dsd_sink_new(sink,dop);
    g_assert_nonnull(bin);
    gst_object_ref_sink(bin);
    g_object_set(player,"flags",0x02 | 0x20,"audio-sink",bin,"uri",uri,NULL);
    gst_object_unref(bin);
    g_assert_cmpint(gst_element_set_state(player,GST_STATE_PLAYING),!=,GST_STATE_CHANGE_FAILURE);
    GByteArray *audio = g_byte_array_new();
    const gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    while (g_get_monotonic_time() < deadline) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_SECOND / 4);
        if (!sample) {
            if (gst_app_sink_is_eos(GST_APP_SINK(sink))) break;
            continue;
        }
        GstMapInfo map;
        GstBuffer *buffer = gst_sample_get_buffer(sample);
        g_assert_true(gst_buffer_map(buffer, &map, GST_MAP_READ));
        g_byte_array_append(audio, map.data, map.size);
        gst_buffer_unmap(buffer, &map);
        gst_sample_unref(sample);
    }
    if (!gst_app_sink_is_eos(GST_APP_SINK(sink))) {
        GstBus *bus = gst_element_get_bus(player);
        GstMessage *msg = gst_bus_pop_filtered(bus,GST_MESSAGE_ERROR);
        if (msg) {
            GError *error = NULL; gchar *debug = NULL;
            gst_message_parse_error(msg,&error,&debug);
            g_printerr("DFF pipeline: %s (%s)\n",error->message,debug ? debug : "");
            g_error_free(error); g_free(debug); gst_message_unref(msg);
        }
        gst_object_unref(bus);
        g_error("DFF did not play to the end (%u output bytes)", audio->len);
    }
    const guint8 be[] = {0x10,0x11,0x12,0x13,0x20,0x21,0x22,0x23};
    const guint8 dp[] = {0,0x11,0x10,0x05,0,0x21,0x20,0x05,0,0x13,0x12,0xfa,0,0x23,0x22,0xfa};
    const guint8 *expected = dop ? dp : be;
    gsize count = dop ? sizeof(dp) : sizeof(be);
    const guint8 be_tail[] = {0x10,0x69,0x69,0x69,0x20,0x69,0x69,0x69};
    const guint8 dp_tail[] = {0,0x69,0x10,0x05,0,0x69,0x20,0x05};
    const gsize payload = 8820 * count;
    g_assert_cmpuint(audio->len, ==, payload + sizeof(be_tail));
    for (gsize offset = 0; offset < payload; offset += count)
        g_assert_cmpmem(audio->data + offset, count, expected, count);
    g_assert_cmpmem(audio->data + payload, sizeof(be_tail), dop ? dp_tail : be_tail, sizeof(be_tail));
    g_byte_array_unref(audio);
    gst_element_set_state(player,GST_STATE_NULL);
    gst_object_unref(player);
}
int main(int argc,char **argv) {
    gst_init(&argc,&argv);
    g_assert_true(argc == 2 || argc == 3);
    if (argc == 3) dsd_fs = atoi(argv[2]);  /* e.g. 22579200 for DSD512 */
    GstElementFactory *parser = gst_element_factory_find("dffparse");
    g_assert_nonnull(parser);
    gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(parser),GST_RANK_PRIMARY+100);
    gst_object_unref(parser);
    test_dff(argv[1],FALSE);
    test_dff(argv[1],TRUE);
    g_print("PASS: DFF via playbin into native DSD and DoP simulated sinks\n");
    return 0;
}
