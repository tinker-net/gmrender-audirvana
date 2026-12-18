/* SPDX-License-Identifier: GPL-2.0-or-later */
/* alsasink with corrected native-DSD rate negotiation.
 *
 * GStreamer's ALSA probing (gst_alsa_detect_dsd_rates, 1.24-1.26) compares
 * and tests DSD *byte* rates against ALSA's rate range, which ALSA expresses
 * in *words* (DSDU32 = 4 bytes). A DAC limited to 768 kHz words therefore
 * only advertises DSD64/DSD128, although it accepts DSD512 as
 * DSD_U32_BE at 705.6 kHz. Configuring the device is already correct:
 * alsasink divides the caps rate by the word size before setting hw params.
 *
 * This subclass only replaces the DSD rates that get_caps() reports, using
 * rates probed with the word size taken into account. Buffers, hw params
 * and the audio data path are alsasink's own and remain untouched.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "alsa_dsd_sink.h"

#include <alsa/asoundlib.h>
#include <gst/base/gstbasesink.h>

#include "logging.h"

static const struct {
	snd_pcm_format_t alsa;
	const char *name;
	guint width;
} kDsdFormats[] = {
	{ SND_PCM_FORMAT_DSD_U8,     "DSDU8",    1 },
	{ SND_PCM_FORMAT_DSD_U16_LE, "DSDU16LE", 2 },
	{ SND_PCM_FORMAT_DSD_U16_BE, "DSDU16BE", 2 },
	{ SND_PCM_FORMAT_DSD_U32_LE, "DSDU32LE", 4 },
	{ SND_PCM_FORMAT_DSD_U32_BE, "DSDU32BE", 4 },
};
#define N_DSD_FORMATS G_N_ELEMENTS(kDsdFormats)

/* Probed DSD byte rates per format; a NULL entry means unsupported.
 * Only one renderer sink exists, so global state is sufficient. */
static GMutex probe_lock;
static gboolean probed = FALSE;
static GArray *probed_rates[N_DSD_FORMATS];

static GstElementClass *parent_element_class = NULL;
static GstBaseSinkClass *parent_basesink_class = NULL;

/* Returns 0 on success. Opens the device only while it is closed. */
static int probe_dsd_rates(const char *device) {
	snd_pcm_t *pcm = NULL;
	int err = snd_pcm_open(&pcm, device, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
	if (err < 0) {
		Log_info("alsa-dsd", "Cannot probe %s (%s); keeping previous DSD rates",
		         device, snd_strerror(err));
		return -1;
	}
	snd_pcm_hw_params_t *any, *params;
	snd_pcm_hw_params_alloca(&any);
	snd_pcm_hw_params_alloca(&params);
	if ((err = snd_pcm_hw_params_any(pcm, any)) < 0) {
		snd_pcm_close(pcm);
		return -1;
	}
	GArray *found[N_DSD_FORMATS] = { NULL };
	for (guint f = 0; f < N_DSD_FORMATS; ++f) {
		snd_pcm_hw_params_copy(params, any);
		if (snd_pcm_hw_params_set_format(pcm, params, kDsdFormats[f].alsa) < 0)
			continue;
		GString *names = g_string_new(NULL);
		for (guint mult = 64; mult <= 1024; mult *= 2) {
			const guint bases[] = { 44100, 48000 };
			for (guint b = 0; b < G_N_ELEMENTS(bases); ++b) {
				const guint byte_rate = bases[b] * mult / 8;
				const guint word_rate = byte_rate / kDsdFormats[f].width;
				if (snd_pcm_hw_params_test_rate(pcm, params, word_rate, 0) != 0)
					continue;
				if (!found[f]) found[f] = g_array_new(FALSE, FALSE, sizeof(gint));
				gint value = (gint)byte_rate;
				g_array_append_val(found[f], value);
				g_string_append_printf(names, " DSD%u%s", mult, b ? "-48x" : "");
			}
		}
		if (found[f])
			Log_info("alsa-dsd", "%s on %s:%s", kDsdFormats[f].name, device, names->str);
		g_string_free(names, TRUE);
	}
	snd_pcm_close(pcm);

	g_mutex_lock(&probe_lock);
	for (guint f = 0; f < N_DSD_FORMATS; ++f) {
		if (probed_rates[f]) g_array_unref(probed_rates[f]);
		probed_rates[f] = found[f];
	}
	probed = TRUE;
	g_mutex_unlock(&probe_lock);
	return 0;
}

static gboolean format_matches(const GValue *value, const char *name) {
	if (value == NULL) return TRUE;
	if (G_VALUE_HOLDS_STRING(value))
		return g_strcmp0(g_value_get_string(value), name) == 0;
	if (GST_VALUE_HOLDS_LIST(value)) {
		for (guint i = 0; i < gst_value_list_get_size(value); ++i)
			if (format_matches(gst_value_list_get_value(value, i), name))
				return TRUE;
	}
	return FALSE;
}

/* Replace the DSD structures of the caps alsasink probed. */
static GstCaps *correct_dsd_caps(GstCaps *caps) {
	g_mutex_lock(&probe_lock);
	if (!probed) {
		g_mutex_unlock(&probe_lock);
		return caps;
	}
	GstCaps *result = gst_caps_new_empty();
	for (guint i = 0; i < gst_caps_get_size(caps); ++i) {
		const GstStructure *s = gst_caps_get_structure(caps, i);
		if (!gst_structure_has_name(s, "audio/x-dsd")) {
			gst_caps_append_structure_full(result, gst_structure_copy(s),
				gst_caps_features_copy(gst_caps_get_features(caps, i)));
			continue;
		}
		const GValue *formats = gst_structure_get_value(s, "format");
		for (guint f = 0; f < N_DSD_FORMATS; ++f) {
			if (!probed_rates[f] || !format_matches(formats, kDsdFormats[f].name))
				continue;
			GstStructure *fixed = gst_structure_copy(s);
			gst_structure_set(fixed, "format", G_TYPE_STRING, kDsdFormats[f].name, NULL);
			GValue list = G_VALUE_INIT;
			g_value_init(&list, GST_TYPE_LIST);
			for (guint r = 0; r < probed_rates[f]->len; ++r) {
				GValue rate = G_VALUE_INIT;
				g_value_init(&rate, G_TYPE_INT);
				g_value_set_int(&rate, g_array_index(probed_rates[f], gint, r));
				gst_value_list_append_and_take_value(&list, &rate);
			}
			gst_structure_take_value(fixed, "rate", &list);
			gst_caps_append_structure(result, fixed);
		}
	}
	g_mutex_unlock(&probe_lock);
	gst_caps_unref(caps);
	return result;
}

static GstCaps *gm_alsa_dsd_sink_get_caps(GstBaseSink *sink, GstCaps *filter) {
	GstCaps *caps = parent_basesink_class->get_caps(sink, NULL);
	if (caps == NULL) return NULL;  /* device closed: template caps */
	caps = correct_dsd_caps(caps);
	if (filter) {
		GstCaps *intersection = gst_caps_intersect_full(filter, caps, GST_CAPS_INTERSECT_FIRST);
		gst_caps_unref(caps);
		caps = intersection;
	}
	return caps;
}

static GstStateChangeReturn gm_alsa_dsd_sink_change_state(GstElement *element,
                                                          GstStateChange transition) {
	if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
		/* alsasink opens the device in this transition; probe just before. */
		gchar *device = NULL;
		g_object_get(element, "device", &device, NULL);
		if (device) probe_dsd_rates(device);
		g_free(device);
	}
	return parent_element_class->change_state(element, transition);
}

static void gm_alsa_dsd_sink_class_init(gpointer klass, gpointer data) {
	(void)data;
	parent_element_class = GST_ELEMENT_CLASS(g_type_class_peek_parent(klass));
	parent_basesink_class = GST_BASE_SINK_CLASS(g_type_class_peek_parent(klass));
	GST_ELEMENT_CLASS(klass)->change_state = gm_alsa_dsd_sink_change_state;
	GST_BASE_SINK_CLASS(klass)->get_caps = gm_alsa_dsd_sink_get_caps;
}

static GType gm_alsa_dsd_sink_get_type(void) {
	static gsize type = 0;
	if (g_once_init_enter(&type)) {
		GType result = 0;
		GstElementFactory *factory = gst_element_factory_find("alsasink");
		if (factory) {
			GstPluginFeature *loaded = gst_plugin_feature_load(GST_PLUGIN_FEATURE(factory));
			GType parent = loaded ? gst_element_factory_get_element_type(
				GST_ELEMENT_FACTORY(loaded)) : 0;
			if (parent) {
				GTypeQuery query;
				g_type_query(parent, &query);
				const GTypeInfo info = {
					.class_size = query.class_size,
					.class_init = gm_alsa_dsd_sink_class_init,
					.instance_size = query.instance_size,
				};
				result = g_type_register_static(parent, "GmAlsaDsdSink", &info, 0);
			}
			if (loaded) gst_object_unref(loaded);
			gst_object_unref(factory);
		}
		g_once_init_leave(&type, result);
	}
	return (GType)type;
}

GstElement *gm_alsa_dsd_sink_new(const char *name) {
	GType type = gm_alsa_dsd_sink_get_type();
	if (!type) return NULL;
	return GST_ELEMENT(g_object_new(type, "name", name, NULL));
}
