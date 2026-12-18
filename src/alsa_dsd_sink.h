/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef GM_ALSA_DSD_SINK_H
#define GM_ALSA_DSD_SINK_H
#include <gst/gst.h>

/* An alsasink whose caps report every native DSD rate the device accepts
 * (DSD256/DSD512 included). Returns NULL if alsasink is unavailable. */
GstElement *gm_alsa_dsd_sink_new(const char *name);
#endif
