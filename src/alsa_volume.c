/* ALSA USB mixer control. Audio samples are never changed by this module.
 * The USB device may implement its mixer in hardware or firmware; this
 * interface does not by itself guarantee that output is bit-perfect.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "alsa_volume.h"
#include "logging.h"

static snd_mixer_t *mixer_;
static char *card_;
static char *control_name_;

int gm_alsa_volume_enabled(void) {
    return card_ != NULL;
}

static snd_mixer_elem_t *find_control(snd_mixer_t *handle, const char *name) {
    for (snd_mixer_elem_t *e = snd_mixer_first_elem(handle); e; e = snd_mixer_elem_next(e)) {
        if (snd_mixer_elem_get_type(e) == SND_MIXER_ELEM_SIMPLE &&
            !strcmp(snd_mixer_selem_get_name(e), name))
            return e;
    }
    return NULL;
}

static int open_mixer(const char *card, const char *control_name) {
    snd_mixer_t *handle = NULL;
    int rc = snd_mixer_open(&handle, 0);
    if (rc >= 0) rc = snd_mixer_attach(handle, card);
    if (rc >= 0) rc = snd_mixer_selem_register(handle, NULL, NULL);
    if (rc >= 0) rc = snd_mixer_load(handle);
    if (rc < 0) {
        Log_error("alsa-volume", "Cannot open mixer on %s: %s", card, snd_strerror(rc));
        if (handle) snd_mixer_close(handle);
        return -1;
    }

    snd_mixer_elem_t *elem = find_control(handle, control_name);
    long min_db, max_db;
    if (!elem || !snd_mixer_selem_has_playback_volume(elem) ||
        snd_mixer_selem_get_playback_dB_range(elem, &min_db, &max_db) < 0 ||
        min_db >= max_db) {
        Log_error("alsa-volume", "ALSA control '%s' not found or has no dB volume range on %s",
                  control_name, card);
        snd_mixer_close(handle);
        return -1;
    }

    /* A separate switch is required to implement UPnP SetMute reliably. */
    if (!snd_mixer_selem_has_playback_switch(elem)) {
        Log_error("alsa-volume", "ALSA control '%s' lacks a playback mute switch", control_name);
        snd_mixer_close(handle);
        return -1;
    }

    mixer_ = handle;
    Log_info("alsa-volume", "Using mixer '%s' on %s (%.2f .. %.2f dB)",
             control_name, card, min_db / 100.0, max_db / 100.0);
    return 0;
}

int gm_alsa_volume_init(const char *pcm_device, const char *control_name) {
    if (!pcm_device || strncmp(pcm_device, "hw:", 3) || !control_name || !*control_name)
        return -1;

    /* The PCM device contains ,DEV=0; a simple mixer needs only the card. */
    char *card = strdup(pcm_device);
    char *name = strdup(control_name);
    if (!card || !name) {
        free(card);
        free(name);
        return -1;
    }
    char *suffix = strchr(card, ',');
    if (suffix) *suffix = '\0';
    if (open_mixer(card, name) < 0) {
        free(card);
        free(name);
        return -1;
    }
    card_ = card;
    control_name_ = name;
    return 0;
}

typedef int (*mixer_operation)(snd_mixer_elem_t *, void *);

static int use_mixer(mixer_operation operation, void *value) {
    if (!gm_alsa_volume_enabled()) return -1;

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!mixer_ && open_mixer(card_, control_name_) < 0) return -1;
        int rc = snd_mixer_handle_events(mixer_);
        if (rc >= 0) {
            /* ALSA may have removed the element while processing events. */
            snd_mixer_elem_t *elem = find_control(mixer_, control_name_);
            rc = elem ? operation(elem, value) : -ENODEV;
        }
        if (rc != -ENODEV && rc != -ENXIO) {
            if (rc < 0) Log_error("alsa-volume", "Mixer operation failed: %s", snd_strerror(rc));
            return rc < 0 ? -1 : 0;
        }
        Log_info("alsa-volume", "Mixer connection lost on %s: %s", card_, snd_strerror(rc));
        snd_mixer_close(mixer_);
        mixer_ = NULL;
    }
    return -1;
}

static int read_volume(snd_mixer_elem_t *elem, void *value) {
    long db;
    int rc = snd_mixer_selem_get_playback_dB(elem, SND_MIXER_SCHN_FRONT_LEFT, &db);
    if (rc >= 0) *(double *)value = pow(10.0, db / 2000.0);
    return rc;
}

static int write_volume(snd_mixer_elem_t *elem, void *value) {
    long min_db, max_db;
    int rc = snd_mixer_selem_get_playback_dB_range(elem, &min_db, &max_db);
    if (rc < 0) return rc;

    /* ALSA dB values use hundredths of dB, UPnP/GStreamer use other units. */
    double fraction = *(const double *)value;
    long requested = fraction <= 0 ? min_db : lround(2000.0 * log10(fraction));
    if (requested < min_db) requested = min_db;
    if (requested > max_db) requested = max_db;
    return snd_mixer_selem_set_playback_dB_all(elem, requested, 0);
}

static int read_mute(snd_mixer_elem_t *elem, void *value) {
    int on;
    int rc = snd_mixer_selem_get_playback_switch(elem, SND_MIXER_SCHN_FRONT_LEFT, &on);
    if (rc >= 0) *(int *)value = !on;
    return rc;
}

static int write_mute(snd_mixer_elem_t *elem, void *value) {
    return snd_mixer_selem_set_playback_switch_all(elem, *(const int *)value ? 0 : 1);
}

int gm_alsa_volume_get(double *fraction) {
    return fraction ? use_mixer(read_volume, fraction) : -1;
}

int gm_alsa_volume_set(double fraction) {
    if (!isfinite(fraction) || fraction < 0.0 || fraction > 1.000001) return -1;
    return use_mixer(write_volume, &fraction);
}

int gm_alsa_mute_get(int *muted) {
    return muted ? use_mixer(read_mute, muted) : -1;
}

int gm_alsa_mute_set(int muted) {
    return use_mixer(write_mute, &muted);
}
