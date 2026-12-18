/* Test mixer reconnection without a physical DAC by overriding the ALSA calls. */
#include <alsa/asoundlib.h>
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "alsa_volume.h"
#include "logging.h"

struct _snd_mixer { int generation; };
struct _snd_mixer_elem { int generation; };
static struct _snd_mixer_elem control;
static int generation = 1, opens, closes, writes;
static bool available = true;
static bool removed_element;
static long volume;
static int playback_on = 1;

void Log_info(const char *category, const char *format, ...) {(void)category; (void)format;}
void Log_error(const char *category, const char *format, ...) {(void)category; (void)format;}
int snd_mixer_open(snd_mixer_t **mixer, int mode) {
    (void)mode;
    ++opens;
    removed_element = false;
    *mixer = malloc(sizeof(**mixer));
    (*mixer)->generation = generation;
    return 0;
}
int snd_mixer_close(snd_mixer_t *mixer) { ++closes; free(mixer); return 0; }
int snd_mixer_attach(snd_mixer_t *mixer, const char *name) {
    (void)mixer;
    assert(!strcmp(name, "hw:CARD=Lite"));
    return available ? 0 : -ENODEV;
}
int snd_mixer_selem_register(snd_mixer_t *mixer, struct snd_mixer_selem_regopt *options, snd_mixer_class_t **classp) {
    (void)mixer; (void)options; (void)classp; return 0;
}
int snd_mixer_load(snd_mixer_t *mixer) { (void)mixer; return 0; }
int snd_mixer_handle_events(snd_mixer_t *mixer) {
    removed_element = mixer->generation < generation && generation == 4;
    return mixer->generation < generation && generation != 2 && generation != 4 ? -ENODEV : 0;
}
snd_mixer_elem_t *snd_mixer_first_elem(snd_mixer_t *mixer) {
    if (removed_element) return NULL;
    control.generation = mixer->generation;
    return &control;
}
snd_mixer_elem_t *snd_mixer_elem_next(snd_mixer_elem_t *elem) {(void)elem; return NULL;}
snd_mixer_elem_type_t snd_mixer_elem_get_type(const snd_mixer_elem_t *elem) {(void)elem; return SND_MIXER_ELEM_SIMPLE;}
const char *snd_mixer_selem_get_name(snd_mixer_elem_t *elem) {(void)elem; return "E30 II Lite";}
int snd_mixer_selem_has_playback_volume(snd_mixer_elem_t *elem) {(void)elem; return 1;}
int snd_mixer_selem_has_playback_switch(snd_mixer_elem_t *elem) {(void)elem; return 1;}
int snd_mixer_selem_get_playback_dB_range(snd_mixer_elem_t *elem, long *min, long *max) {
    (void)elem; *min = -12700; *max = 0; return 0;
}
int snd_mixer_selem_set_playback_dB_all(snd_mixer_elem_t *elem, long value, int dir) {
    (void)dir; ++writes;
    if (elem->generation != generation) return -ENODEV;
    volume = value; return 0;
}
int snd_mixer_selem_get_playback_dB(snd_mixer_elem_t *elem, snd_mixer_selem_channel_id_t ch, long *value) {
    (void)ch; assert(elem->generation == generation); *value = volume; return 0;
}
int snd_mixer_selem_get_playback_switch(snd_mixer_elem_t *elem, snd_mixer_selem_channel_id_t ch, int *value) {
    (void)ch; assert(elem->generation == generation); *value = playback_on; return 0;
}
int snd_mixer_selem_set_playback_switch_all(snd_mixer_elem_t *elem, int value) {
    assert(elem->generation == generation); playback_on = value; return 0;
}

int main(void) {
    assert(!gm_alsa_volume_enabled());
    assert(!gm_alsa_volume_init("hw:CARD=Lite,DEV=0", "E30 II Lite"));
    assert(!gm_alsa_volume_set(0.1) && volume == -2000 && opens == 1);

    ++generation;
    assert(!gm_alsa_volume_set(0.01) && volume == -4000);
    assert(opens == 2 && closes == 1 && writes == 3);

    ++generation;
    available = false;
    assert(gm_alsa_mute_set(1) < 0 && gm_alsa_volume_enabled() && playback_on);
    available = true;
    assert(!gm_alsa_mute_set(1) && !playback_on);

    ++generation;
    int muted = 0;
    assert(!gm_alsa_mute_get(&muted) && muted);
    double fraction = 0;
    assert(!gm_alsa_volume_get(&fraction) && fabs(fraction - 0.01) < 1e-8);
    puts("PASS: write ENODEV, absent DAC, later reconnect, removed element and readback");
    return 0;
}
