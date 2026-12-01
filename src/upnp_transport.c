/* upnp_transport.c - UPnP AVTransport routines
 *
 * Copyright (C) 2005-2007   Ivo Clarysse
 *
 * This file is part of GMediaRender.
 *
 * GMediaRender is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * GMediaRender is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Library General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with GMediaRender; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 *
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "upnp_transport.h"

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>

#include <glib.h>

#include <upnp.h>
#include <pthread.h>

#include "output.h"
#include "upnp_service.h"
#include "upnp_device.h"
#include "variable-container.h"
#include "xmlescape.h"

#define TRANSPORT_TYPE "urn:schemas-upnp-org:service:AVTransport:1"
#define TRANSPORT_SERVICE_ID "urn:upnp-org:serviceId:AVTransport"

#define TRANSPORT_SCPD_URL "/upnp/rendertransportSCPD.xml"
#define TRANSPORT_CONTROL_URL "/upnp/control/rendertransport1"
#define TRANSPORT_EVENT_URL "/upnp/event/rendertransport1"

// Namespace, see UPnP-av-AVTransport-v3-Service-20101231.pdf page 15
#define TRANSPORT_EVENT_XML_NS "urn:schemas-upnp-org:metadata-1-0/AVT/"

enum {
	TRANSPORT_CMD_GETCURRENTTRANSPORTACTIONS,
	TRANSPORT_CMD_GETDEVICECAPABILITIES,
	TRANSPORT_CMD_GETMEDIAINFO,
	TRANSPORT_CMD_GETPOSITIONINFO,
	TRANSPORT_CMD_GETTRANSPORTINFO,
	TRANSPORT_CMD_GETTRANSPORTSETTINGS,
	TRANSPORT_CMD_PAUSE,
	TRANSPORT_CMD_PLAY,
	TRANSPORT_CMD_SEEK,
	TRANSPORT_CMD_SETAVTRANSPORTURI,
	TRANSPORT_CMD_STOP,
	TRANSPORT_CMD_SETNEXTAVTRANSPORTURI,

	// Not implemented
	TRANSPORT_CMD_NEXT,
	TRANSPORT_CMD_PREVIOUS,
	TRANSPORT_CMD_SETPLAYMODE,
	//TRANSPORT_CMD_RECORD,
	//TRANSPORT_CMD_SETRECORDQUALITYMODE,

	TRANSPORT_CMD_COUNT
};

enum UPNPTransportError {
	UPNP_TRANSPORT_E_TRANSITION_NA	= 701,
	UPNP_TRANSPORT_E_NO_CONTENTS	= 702,
	UPNP_TRANSPORT_E_READ_ERROR	= 703,
	UPNP_TRANSPORT_E_PLAY_FORMAT_NS	= 704,
	UPNP_TRANSPORT_E_TRANSPORT_LOCKED	= 705,
	UPNP_TRANSPORT_E_WRITE_ERROR	= 706,
	UPNP_TRANSPORT_E_REC_MEDIA_WP	= 707,
	UPNP_TRANSPORT_E_REC_FORMAT_NS	= 708,
	UPNP_TRANSPORT_E_REC_MEDIA_FULL	= 709,
	UPNP_TRANSPORT_E_SEEKMODE_NS	= 710,
	UPNP_TRANSPORT_E_ILL_SEEKTARGET	= 711,
	UPNP_TRANSPORT_E_PLAYMODE_NS	= 712,
	UPNP_TRANSPORT_E_RECQUAL_NS	= 713,
	UPNP_TRANSPORT_E_ILLEGAL_MIME	= 714,
	UPNP_TRANSPORT_E_CONTENT_BUSY	= 715,
	UPNP_TRANSPORT_E_RES_NOT_FOUND	= 716,
	UPNP_TRANSPORT_E_PLAYSPEED_NS	= 717,
	UPNP_TRANSPORT_E_INVALID_IID	= 718,
};

static const char kZeroTime[] = "0:00:00";

enum transport_state {
	TRANSPORT_STOPPED,
	TRANSPORT_PLAYING,
	TRANSPORT_TRANSITIONING,	/* optional */
	TRANSPORT_PAUSED_PLAYBACK,	/* optional */
	TRANSPORT_PAUSED_RECORDING,	/* optional */
	TRANSPORT_RECORDING,	/* optional */
	TRANSPORT_NO_MEDIA_PRESENT	/* optional */
};

static const char *transport_states[] = {
	"STOPPED",
	"PLAYING",
	"TRANSITIONING",
	"PAUSED_PLAYBACK",
	"PAUSED_RECORDING",
	"RECORDING",
	"NO_MEDIA_PRESENT",
	NULL
};
static const char *transport_stati[] = {
	"OK",
	"ERROR_OCCURRED",
	" vendor-defined ",
	NULL
};
static const char *media[] = {
	"UNKNOWN",
	"DV",
	"MINI-DV",
	"VHS",
	"W-VHS",
	"S-VHS",
	"D-VHS",
	"VHSC",
	"VIDEO8",
	"HI8",
	"CD-ROM",
	"CD-DA",
	"CD-R",
	"CD-RW",
	"VIDEO-CD",
	"SACD",
	"MD-AUDIO",
	"MD-PICTURE",
	"DVD-ROM",
	"DVD-VIDEO",
	"DVD-R",
	"DVD+RW",
	"DVD-RW",
	"DVD-RAM",
	"DVD-AUDIO",
	"DAT",
	"LD",
	"HDD",
	"MICRO-MV",
	"NETWORK",
	"NONE",
	"NOT_IMPLEMENTED",
	" vendor-defined ",
	NULL
};

static const char *playmodi[] = {
	"NORMAL",
	NULL
};

static const char *playspeeds[] = {
	"1",
	" vendor-defined ",
	NULL
};

static const char *rec_write_stati[] = {
	"WRITABLE",
	"PROTECTED",
	"NOT_WRITABLE",
	"UNKNOWN",
	"NOT_IMPLEMENTED",
	NULL
};

static const char *rec_quality_modi[] = {
	"0:EP",
	"1:LP",
	"2:SP",
	"0:BASIC",
	"1:MEDIUM",
	"2:HIGH",
	"NOT_IMPLEMENTED",
	" vendor-defined ",
	NULL
};

static const char *aat_seekmodi[] = {
	"ABS_TIME",
	"REL_TIME",
	NULL
};

static struct param_range track_range = {
	0,
	4294967295LL,
	1
};

static struct param_range track_nr_range = {
	0,
	4294967295LL,
	0
};

typedef enum {
	TRANSPORT_VAR_TRANSPORT_STATUS,
	TRANSPORT_VAR_NEXT_AV_URI,
	TRANSPORT_VAR_NEXT_AV_URI_META,
	TRANSPORT_VAR_CUR_TRACK_META,
	TRANSPORT_VAR_REL_CTR_POS,
	TRANSPORT_VAR_AAT_INSTANCE_ID,
	TRANSPORT_VAR_AAT_SEEK_TARGET,
	TRANSPORT_VAR_PLAY_MEDIUM,
	TRANSPORT_VAR_REL_TIME_POS,
	TRANSPORT_VAR_REC_MEDIA,
	TRANSPORT_VAR_CUR_PLAY_MODE,
	TRANSPORT_VAR_TRANSPORT_PLAY_SPEED,
	TRANSPORT_VAR_PLAY_MEDIA,
	TRANSPORT_VAR_ABS_TIME_POS,
	TRANSPORT_VAR_CUR_TRACK,
	TRANSPORT_VAR_CUR_TRACK_URI,
	TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS,
	TRANSPORT_VAR_NR_TRACKS,
	TRANSPORT_VAR_AV_URI,
	TRANSPORT_VAR_ABS_CTR_POS,
	TRANSPORT_VAR_CUR_REC_QUAL_MODE,
	TRANSPORT_VAR_CUR_MEDIA_DUR,
	TRANSPORT_VAR_AAT_SEEK_MODE,
	TRANSPORT_VAR_AV_URI_META,
	TRANSPORT_VAR_REC_MEDIUM,
	TRANSPORT_VAR_REC_MEDIUM_WR_STATUS,
	TRANSPORT_VAR_LAST_CHANGE,
	TRANSPORT_VAR_CUR_TRACK_DUR,
	TRANSPORT_VAR_TRANSPORT_STATE,
	TRANSPORT_VAR_POS_REC_QUAL_MODE,
	TRANSPORT_VAR_COUNT
} transport_variable_t;

static struct argument arguments_setavtransporturi[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "CurrentURI", PARAM_DIR_IN, TRANSPORT_VAR_AV_URI },
        { "CurrentURIMetaData", PARAM_DIR_IN, TRANSPORT_VAR_AV_URI_META },
        { NULL }
};

static struct argument arguments_setnextavtransporturi[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "NextURI", PARAM_DIR_IN, TRANSPORT_VAR_NEXT_AV_URI },
        { "NextURIMetaData", PARAM_DIR_IN, TRANSPORT_VAR_NEXT_AV_URI_META },
        { NULL }
};

static struct argument arguments_getmediainfo[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "NrTracks", PARAM_DIR_OUT, TRANSPORT_VAR_NR_TRACKS },
        { "MediaDuration", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_MEDIA_DUR },
        { "CurrentURI", PARAM_DIR_OUT, TRANSPORT_VAR_AV_URI },
        { "CurrentURIMetaData", PARAM_DIR_OUT, TRANSPORT_VAR_AV_URI_META },
        { "NextURI", PARAM_DIR_OUT, TRANSPORT_VAR_NEXT_AV_URI },
        { "NextURIMetaData", PARAM_DIR_OUT, TRANSPORT_VAR_NEXT_AV_URI_META },
        { "PlayMedium", PARAM_DIR_OUT, TRANSPORT_VAR_PLAY_MEDIUM },
        { "RecordMedium", PARAM_DIR_OUT, TRANSPORT_VAR_REC_MEDIUM },
        { "WriteStatus", PARAM_DIR_OUT, TRANSPORT_VAR_REC_MEDIUM_WR_STATUS },
        { NULL }
};

static struct argument arguments_gettransportinfo[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "CurrentTransportState", PARAM_DIR_OUT, TRANSPORT_VAR_TRANSPORT_STATE },
        { "CurrentTransportStatus", PARAM_DIR_OUT, TRANSPORT_VAR_TRANSPORT_STATUS },
        { "CurrentSpeed", PARAM_DIR_OUT, TRANSPORT_VAR_TRANSPORT_PLAY_SPEED },
        { NULL }
};

static struct argument arguments_getpositioninfo[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "Track", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_TRACK },
        { "TrackDuration", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_TRACK_DUR },
        { "TrackMetaData", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_TRACK_META },
        { "TrackURI", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_TRACK_URI },
        { "RelTime", PARAM_DIR_OUT, TRANSPORT_VAR_REL_TIME_POS },
        { "AbsTime", PARAM_DIR_OUT, TRANSPORT_VAR_ABS_TIME_POS },
        { "RelCount", PARAM_DIR_OUT, TRANSPORT_VAR_REL_CTR_POS },
        { "AbsCount", PARAM_DIR_OUT, TRANSPORT_VAR_ABS_CTR_POS },
        { NULL }
};

static struct argument arguments_getdevicecapabilities[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "PlayMedia", PARAM_DIR_OUT, TRANSPORT_VAR_PLAY_MEDIA },
        { "RecMedia", PARAM_DIR_OUT, TRANSPORT_VAR_REC_MEDIA },
        { "RecQualityModes", PARAM_DIR_OUT, TRANSPORT_VAR_POS_REC_QUAL_MODE },
	{ NULL }
};

static struct argument arguments_gettransportsettings[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "PlayMode", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_PLAY_MODE },
        { "RecQualityMode", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_REC_QUAL_MODE },
	{ NULL }
};

static struct argument arguments_stop[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
	{ NULL }
};
static struct argument arguments_play[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "Speed", PARAM_DIR_IN, TRANSPORT_VAR_TRANSPORT_PLAY_SPEED },
	{ NULL }
};
static struct argument arguments_pause[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
	{ NULL }
};
//static struct argument arguments_record[] = {
//        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
//	{ NULL }
//};

static struct argument arguments_seek[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "Unit", PARAM_DIR_IN, TRANSPORT_VAR_AAT_SEEK_MODE },
        { "Target", PARAM_DIR_IN, TRANSPORT_VAR_AAT_SEEK_TARGET },
	{ NULL }
};
static struct argument arguments_setplaymode[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "NewPlayMode", PARAM_DIR_IN, TRANSPORT_VAR_CUR_PLAY_MODE },
	{ NULL }
};
//static struct argument arguments_setrecordqualitymode[] = {
//        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
//        { "NewRecordQualityMode", PARAM_DIR_IN, TRANSPORT_VAR_CUR_REC_QUAL_MODE },
//	{ NULL }
//};
static struct argument arguments_getcurrenttransportactions[] = {
        { "InstanceID", PARAM_DIR_IN, TRANSPORT_VAR_AAT_INSTANCE_ID },
        { "Actions", PARAM_DIR_OUT, TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS },
	{ NULL }
};


static struct argument *argument_list[] = {
	[TRANSPORT_CMD_GETCURRENTTRANSPORTACTIONS] = arguments_getcurrenttransportactions,
	[TRANSPORT_CMD_GETDEVICECAPABILITIES] =     arguments_getdevicecapabilities,
	[TRANSPORT_CMD_GETMEDIAINFO] =              arguments_getmediainfo,
	[TRANSPORT_CMD_GETPOSITIONINFO] =           arguments_getpositioninfo,
	[TRANSPORT_CMD_GETTRANSPORTINFO] =          arguments_gettransportinfo,
	[TRANSPORT_CMD_GETTRANSPORTSETTINGS] =      arguments_gettransportsettings,
	[TRANSPORT_CMD_PAUSE] =                     arguments_pause,
	[TRANSPORT_CMD_PLAY] =                      arguments_play,
	[TRANSPORT_CMD_SEEK] =                      arguments_seek,
	[TRANSPORT_CMD_SETAVTRANSPORTURI] =         arguments_setavtransporturi,
	[TRANSPORT_CMD_STOP] =                      arguments_stop,

	[TRANSPORT_CMD_SETNEXTAVTRANSPORTURI] =     arguments_setnextavtransporturi,

	//[TRANSPORT_CMD_RECORD] =                    arguments_record,
	[TRANSPORT_CMD_NEXT] =                      arguments_stop,
	[TRANSPORT_CMD_PREVIOUS] =                  arguments_stop,
	[TRANSPORT_CMD_SETPLAYMODE] =               arguments_setplaymode,
	//[TRANSPORT_CMD_SETRECORDQUALITYMODE] =      arguments_setrecordqualitymode,
	[TRANSPORT_CMD_COUNT] =	NULL
};


// Our 'instance' variables.
static enum transport_state transport_state_ = TRANSPORT_STOPPED;
static variable_container_t *state_variables_ = NULL;

/* protects transport_values, and service-specific state */

static pthread_mutex_t transport_mutex;

static void service_lock(void)
{
	pthread_mutex_lock(&transport_mutex);

	struct upnp_last_change_collector *
		collector = upnp_transport_get_service()->last_change;
	if (collector) {
		UPnPLastChangeCollector_start(collector);
	}
}

static void service_unlock(void)
{
	struct upnp_last_change_collector *
		collector = upnp_transport_get_service()->last_change;
	if (collector) {
		UPnPLastChangeCollector_finish(collector);
	}
	pthread_mutex_unlock(&transport_mutex);
}

static char has_instance_id(struct action_event *event)
{
	const char *const value = upnp_get_string(event, "InstanceID");
	if (value == NULL) {
		upnp_set_error(event, UPNP_SOAP_E_INVALID_ARGS,
			       "Missing InstanceID");
	}
	if (value == NULL) return 0;
	if (strcmp(value, "0") != 0) {
		upnp_set_error(event, UPNP_TRANSPORT_E_INVALID_IID, "Invalid InstanceID");
		return 0;
	}
	return 1;
}

static int get_media_info(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	pthread_mutex_lock(&transport_mutex);
	upnp_add_response(event, "NrTracks", VariableContainer_get(state_variables_, TRANSPORT_VAR_NR_TRACKS, NULL));
	upnp_add_response(event, "MediaDuration", VariableContainer_get(state_variables_, TRANSPORT_VAR_CUR_MEDIA_DUR, NULL));
	upnp_add_response(event, "CurrentURI", VariableContainer_get(state_variables_, TRANSPORT_VAR_AV_URI, NULL));
	upnp_add_response(event, "CurrentURIMetaData", VariableContainer_get(state_variables_, TRANSPORT_VAR_AV_URI_META, NULL));
	upnp_add_response(event, "NextURI", VariableContainer_get(state_variables_, TRANSPORT_VAR_NEXT_AV_URI, NULL));
	upnp_add_response(event, "NextURIMetaData", VariableContainer_get(state_variables_, TRANSPORT_VAR_NEXT_AV_URI_META, NULL));
	upnp_add_response(event, "PlayMedium", VariableContainer_get(state_variables_, TRANSPORT_VAR_PLAY_MEDIUM, NULL));
	upnp_add_response(event, "RecordMedium", VariableContainer_get(state_variables_, TRANSPORT_VAR_REC_MEDIUM, NULL));
	upnp_add_response(event, "WriteStatus", VariableContainer_get(state_variables_, TRANSPORT_VAR_REC_MEDIUM_WR_STATUS, NULL));
	pthread_mutex_unlock(&transport_mutex);
	return event->status;
}

// Replace given variable without sending an state-change event.
static int replace_var(transport_variable_t varnum, const char *new_value) {
	return VariableContainer_change(state_variables_, varnum, new_value);
}

static const char *get_var(transport_variable_t varnum) {
	return VariableContainer_get(state_variables_, varnum, NULL);
}

// Transport uri always comes in uri/meta pairs. Set these and also the related
// track uri/meta variables.
// Returns 1, if this meta-data likely needs to be updated while the stream
// is playing (e.g. radio broadcast).
static int replace_transport_uri_and_meta(const char *uri, const char *meta) {
	replace_var(TRANSPORT_VAR_AV_URI, uri);
	replace_var(TRANSPORT_VAR_AV_URI_META, meta);

	// This influences as well the tracks. If there is a non-empty URI,
	// we have exactly one track.
	const char *tracks = (uri != NULL && strlen(uri) > 0) ? "1" : "0";
	replace_var(TRANSPORT_VAR_NR_TRACKS, tracks);
	replace_var(TRANSPORT_VAR_PLAY_MEDIUM, *uri ? "NETWORK" : "NONE");

	// We only really want to send back meta data if we didn't get anything
	// useful or if this is an audio item.
	const int requires_stream_meta_callback = (strlen(meta) == 0)
		|| strstr(meta, "object.item.audioItem");
	return requires_stream_meta_callback;
}

// Similar to replace_transport_uri_and_meta() above, but current values.
static void replace_current_uri_and_meta(const char *uri, const char *meta){
	const char *tracks = (uri != NULL && strlen(uri) > 0) ? "1" : "0";
	replace_var(TRANSPORT_VAR_CUR_TRACK, tracks);
	replace_var(TRANSPORT_VAR_CUR_TRACK_URI, uri);
	replace_var(TRANSPORT_VAR_CUR_TRACK_META, meta);
}

static void reset_track_time(void) {
	replace_var(TRANSPORT_VAR_CUR_TRACK_DUR, kZeroTime);
	replace_var(TRANSPORT_VAR_CUR_MEDIA_DUR, kZeroTime);
	replace_var(TRANSPORT_VAR_REL_TIME_POS, kZeroTime);
}

static void change_transport_state(enum transport_state new_state) {
	transport_state_ = new_state;
	assert(new_state >= TRANSPORT_STOPPED
	       && new_state < TRANSPORT_NO_MEDIA_PRESENT);
	/* Available actions may change even while the transport state stays STOPPED. */
	replace_var(TRANSPORT_VAR_TRANSPORT_STATE, transport_states[new_state]);
	const char *available_actions = NULL;
	switch (new_state) {
	case TRANSPORT_STOPPED:
		if (strlen(get_var(TRANSPORT_VAR_AV_URI)) == 0) {
			available_actions = "";
		} else {
			available_actions = "Play,Seek";
		}
		break;
	case TRANSPORT_PLAYING:
		available_actions = "Pause,Stop,Seek";
		break;
	case TRANSPORT_PAUSED_PLAYBACK:
		available_actions = "Play,Stop,Seek";
		break;
	case TRANSPORT_TRANSITIONING:
	case TRANSPORT_PAUSED_RECORDING:
	case TRANSPORT_RECORDING:
	case TRANSPORT_NO_MEDIA_PRESENT:
		// We should not switch to this state.
		break;
	}
	if (available_actions) {
		if (*get_var(TRANSPORT_VAR_NEXT_AV_URI) &&
		    (new_state == TRANSPORT_STOPPED || new_state == TRANSPORT_PLAYING)) {
			char actions[64];
			snprintf(actions, sizeof(actions), "%s%sNext", available_actions,
			         *available_actions ? "," : "");
			replace_var(TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS, actions);
		} else {
			replace_var(TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS, available_actions);
		}
	}
}

// Callback from our output if the song meta data changed.
static void update_meta_from_stream(const struct SongMetaData *meta) {
	if (meta->title == NULL || strlen(meta->title) == 0) {
		return;
	}
	service_lock();
	const char *original_xml = get_var(TRANSPORT_VAR_AV_URI_META);
	char *didl = SongMetaData_to_DIDL(meta, original_xml);
	replace_var(TRANSPORT_VAR_AV_URI_META, didl);
	replace_var(TRANSPORT_VAR_CUR_TRACK_META, didl);
	service_unlock();
	free(didl);
}

/* UPnP action handlers */

static int set_avtransport_uri(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}
	const char *uri = upnp_get_string(event, "CurrentURI");
	if (uri == NULL) {
		return -1;
	}

	service_lock();
	const char *meta = upnp_get_string(event, "CurrentURIMetaData");
	if (meta == NULL) {
		service_unlock();
		return -1;
	}
	/* Audirvana explicitly resets the transport with an empty URI. */
	if (*uri == '\0') {
		if (output_stop() != 0) {
			upnp_set_error(event, UPNP_TRANSPORT_E_READ_ERROR, "Unable to reset transport");
			service_unlock();
			return -1;
		}
		output_set_next_uri("", "");
		output_set_uri("", NULL);
		replace_transport_uri_and_meta("", "");
		replace_current_uri_and_meta("", "");
		replace_var(TRANSPORT_VAR_NEXT_AV_URI, "");
		replace_var(TRANSPORT_VAR_NEXT_AV_URI_META, "");
		reset_track_time();
		replace_var(TRANSPORT_VAR_TRANSPORT_STATUS, "OK");
		change_transport_state(TRANSPORT_STOPPED);
		service_unlock();
		return 0;
	}
	// Transport URI/Meta set now, current URI/Meta when it starts playing.
	replace_var(TRANSPORT_VAR_TRANSPORT_STATUS, "OK");
	int requires_meta_update = replace_transport_uri_and_meta(uri, meta);

	if (transport_state_ == TRANSPORT_PLAYING) {
		// Uh, wrong state.
		// Usually, this should not be called while we are PLAYING, only
		// STOPPED or PAUSED. But if actually some controller sets this
		// while playing, probably the best is to update the current
		// current URI/Meta as well to reflect the state best.
		replace_current_uri_and_meta(uri, meta);
		reset_track_time();
	}

	if (output_set_uri(uri, requires_meta_update ? update_meta_from_stream : NULL) != 0) {
		replace_var(TRANSPORT_VAR_TRANSPORT_STATUS, "ERROR_OCCURRED");
		change_transport_state(TRANSPORT_STOPPED);
		upnp_set_error(event, UPNP_TRANSPORT_E_READ_ERROR, "Unable to load transport URI");
		service_unlock();
		return -1;
	}
	change_transport_state(transport_state_);
	service_unlock();

	return 0;
}

static int set_next_avtransport_uri(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	const char *next_uri = upnp_get_string(event, "NextURI");
	if (next_uri == NULL) {
		return -1;
	}

	const char *next_uri_meta = upnp_get_string(event, "NextURIMetaData");
	if (next_uri_meta == NULL) return -1;
	service_lock();
	output_set_next_uri(next_uri, next_uri_meta);
	replace_var(TRANSPORT_VAR_NEXT_AV_URI, next_uri);
	replace_var(TRANSPORT_VAR_NEXT_AV_URI_META, *next_uri ? next_uri_meta : "");
	change_transport_state(transport_state_);
	service_unlock();
	return 0;
}

static int get_transport_info(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	pthread_mutex_lock(&transport_mutex);
	upnp_add_response(event, "CurrentTransportState", VariableContainer_get(state_variables_, TRANSPORT_VAR_TRANSPORT_STATE, NULL));
	upnp_add_response(event, "CurrentTransportStatus", VariableContainer_get(state_variables_, TRANSPORT_VAR_TRANSPORT_STATUS, NULL));
	upnp_add_response(event, "CurrentSpeed", VariableContainer_get(state_variables_, TRANSPORT_VAR_TRANSPORT_PLAY_SPEED, NULL));
	pthread_mutex_unlock(&transport_mutex);
	return event->status;
}

static int get_current_transportactions(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	upnp_append_variable(event, TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS,
			     "Actions");
	return 0;
}

static int get_transport_settings(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}
	upnp_append_variable(event, TRANSPORT_VAR_CUR_PLAY_MODE, "PlayMode");
	upnp_append_variable(event, TRANSPORT_VAR_CUR_REC_QUAL_MODE, "RecQualityMode");
	return event->status;
}

static int set_play_mode(struct action_event *event) {
	if (!has_instance_id(event)) return -1;
	const char *mode = upnp_get_string(event, "NewPlayMode");
	if (mode == NULL) return -1;
	/* The control point owns the playback queue. */
	if (strcmp(mode, "NORMAL") != 0) {
		upnp_set_error(event, UPNP_TRANSPORT_E_PLAYMODE_NS,
		               "Unsupported play mode: %s", mode);
		return -1;
	}
	service_lock();
	replace_var(TRANSPORT_VAR_CUR_PLAY_MODE, mode);
	service_unlock();
	return 0;
}

// Print UPnP formatted time into given buffer. time given in nanoseconds.
static int divide_leave_remainder(gint64 *val, gint64 divisor) {
	int result = *val / divisor;
	*val %= divisor;
	return result;
}
static void print_upnp_time(char *result, size_t size, gint64 t) {
	const gint64 one_sec = 1000000000LL;  // units are in nanoseconds.
	const int hour = divide_leave_remainder(&t, 3600LL * one_sec);
	const int minute = divide_leave_remainder(&t, 60LL * one_sec);
	const int second = divide_leave_remainder(&t, one_sec);
	snprintf(result, size, "%d:%02d:%02d", hour, minute, second);
}

static gboolean parse_upnp_time(const char *value, gint64 *time) {
	if (!value) return FALSE;
	guint64 hours = 0;
	int minutes = 0, seconds = 0, used = 0;
	if (sscanf(value, "%" G_GUINT64_FORMAT ":%2d:%2d%n", &hours, &minutes, &seconds, &used) != 3 ||
	    used == 0 || minutes < 0 || minutes > 59 || seconds < 0 || seconds > 59 ||
	    hours > (G_MAXINT64 / G_GINT64_CONSTANT(1000000000) - 3599) / 3600 ||
	    value[0] == '-') return FALSE;
	gint64 nanos = (gint64)(hours * 3600 + minutes * 60 + seconds) * G_GINT64_CONSTANT(1000000000);
	if (value[used] == '.') {
		int digits = 0;
		gint64 scale = 100000000;
		while (value[++used] >= '0' && value[used] <= '9') {
			if (++digits > 9) return FALSE;
			nanos += (value[used] - '0') * scale;
			scale /= 10;
		}
		if (!digits) return FALSE;
	}
	if (value[used] != '\0') return FALSE;
	*time = nanos;
	return TRUE;
}

// We constantly update the track time to event about it to our clients.
static void *thread_update_track_time(void *userdata) {
	(void)userdata;
	char tbuf[32];
	for (;;) {
		usleep(500000);  // 500ms
		service_lock();
		gint64 duration, position;
		const int pos_result = output_get_position(&duration, &position);
		if (pos_result == 0 && transport_state_ != TRANSPORT_STOPPED && strlen(get_var(TRANSPORT_VAR_AV_URI)) > 0) {
			print_upnp_time(tbuf, sizeof(tbuf), duration);
			replace_var(TRANSPORT_VAR_CUR_TRACK_DUR, tbuf);
			replace_var(TRANSPORT_VAR_CUR_MEDIA_DUR, tbuf);
			print_upnp_time(tbuf, sizeof(tbuf), position);
			replace_var(TRANSPORT_VAR_REL_TIME_POS, tbuf);
		}
		service_unlock();
	}
	return NULL;  // not reached.
}

static int get_position_info(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	pthread_mutex_lock(&transport_mutex);
	upnp_add_response(event, "Track", VariableContainer_get(state_variables_, TRANSPORT_VAR_CUR_TRACK, NULL));
	upnp_add_response(event, "TrackDuration", VariableContainer_get(state_variables_, TRANSPORT_VAR_CUR_TRACK_DUR, NULL));
	upnp_add_response(event, "TrackMetaData", VariableContainer_get(state_variables_, TRANSPORT_VAR_CUR_TRACK_META, NULL));
	upnp_add_response(event, "TrackURI", VariableContainer_get(state_variables_, TRANSPORT_VAR_CUR_TRACK_URI, NULL));
	upnp_add_response(event, "RelTime", VariableContainer_get(state_variables_, TRANSPORT_VAR_REL_TIME_POS, NULL));
	upnp_add_response(event, "AbsTime", VariableContainer_get(state_variables_, TRANSPORT_VAR_ABS_TIME_POS, NULL));
	upnp_add_response(event, "RelCount", VariableContainer_get(state_variables_, TRANSPORT_VAR_REL_CTR_POS, NULL));
	upnp_add_response(event, "AbsCount", VariableContainer_get(state_variables_, TRANSPORT_VAR_ABS_CTR_POS, NULL));

	pthread_mutex_unlock(&transport_mutex);
	return event->status;
}

static int get_device_caps(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}
	upnp_append_variable(event, TRANSPORT_VAR_PLAY_MEDIA, "PlayMedia");
	upnp_append_variable(event, TRANSPORT_VAR_REC_MEDIA, "RecMedia");
	upnp_append_variable(event, TRANSPORT_VAR_POS_REC_QUAL_MODE, "RecQualityModes");
	return event->status;
}

static int stop(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	service_lock();
	switch (transport_state_) {
	case TRANSPORT_STOPPED:
		// nothing to change.
		break;
	case TRANSPORT_PLAYING:
	case TRANSPORT_TRANSITIONING:
	case TRANSPORT_PAUSED_RECORDING:
	case TRANSPORT_RECORDING:
	case TRANSPORT_PAUSED_PLAYBACK:
		if (output_stop() != 0) {
			upnp_set_error(event, UPNP_TRANSPORT_E_READ_ERROR, "Stop failed");
			break;
		}
		change_transport_state(TRANSPORT_STOPPED);
		break;

	case TRANSPORT_NO_MEDIA_PRESENT:
		/* action not allowed in these states - error 701 */
		upnp_set_error(event, UPNP_TRANSPORT_E_TRANSITION_NA,
			       "Transition to STOP not allowed; allowed=%s",
			       get_var(TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS));

		break;
	}
	service_unlock();

	return 0;
}

static void inform_play_transition_from_output(enum PlayFeedback fb, const char *uri, const char *meta) {
	service_lock();
	switch (fb) {
	case PLAY_FAILED:
		if (transport_state_ != TRANSPORT_STOPPED) {
			replace_var(TRANSPORT_VAR_TRANSPORT_STATUS, "ERROR_OCCURRED");
			change_transport_state(TRANSPORT_STOPPED);
		}
		break;
	case PLAY_STOPPED:
		if (transport_state_ == TRANSPORT_STOPPED) break;
		/* Preserve the completed resource until the controller explicitly
		 * resets it. End-of-track polling must still identify that track. */
		{
			gint64 duration, position;
			if (output_get_position(&duration, &position) == 0) {
				char timebuf[32];
				print_upnp_time(timebuf, sizeof(timebuf), position);
				replace_var(TRANSPORT_VAR_REL_TIME_POS, timebuf);
			}
		}
		replace_var(TRANSPORT_VAR_NEXT_AV_URI, "");
		replace_var(TRANSPORT_VAR_NEXT_AV_URI_META, "");
		change_transport_state(TRANSPORT_STOPPED);
		break;

	case PLAY_STARTED_NEXT_STREAM: {
		if (!uri || transport_state_ == TRANSPORT_STOPPED) break;
		replace_transport_uri_and_meta(uri, meta ? meta : "");
		replace_current_uri_and_meta(uri, meta ? meta : "");
		reset_track_time();
		/* Keep a newer queued item if the controller updated NextURI
		 * between prefetch and actual playback. */
		if (strcmp(uri, get_var(TRANSPORT_VAR_NEXT_AV_URI)) == 0) {
			replace_var(TRANSPORT_VAR_NEXT_AV_URI, "");
			replace_var(TRANSPORT_VAR_NEXT_AV_URI_META, "");
		}
		change_transport_state(transport_state_);
		break;
	}
	}
	service_unlock();
}

static int play(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	int rc = 0;
	service_lock();
	switch (transport_state_) {
	case TRANSPORT_PLAYING:
		// Nothing to change.
		break;

	case TRANSPORT_STOPPED:
		// A new playback must not report timing from the previous stream.
		reset_track_time();

		/* >>> fall through */

	case TRANSPORT_PAUSED_PLAYBACK:
		if (output_play(&inform_play_transition_from_output)) {
			replace_var(TRANSPORT_VAR_TRANSPORT_STATUS, "ERROR_OCCURRED");
			upnp_set_error(event, 704, "Playing failed");
			rc = -1;
		} else {
			replace_var(TRANSPORT_VAR_TRANSPORT_STATUS, "OK");
			change_transport_state(TRANSPORT_PLAYING);
			const char *av_uri = get_var(TRANSPORT_VAR_AV_URI);
			const char *av_meta = get_var(TRANSPORT_VAR_AV_URI_META);
			replace_current_uri_and_meta(av_uri, av_meta);
		}
		break;

	case TRANSPORT_NO_MEDIA_PRESENT:
	case TRANSPORT_TRANSITIONING:
	case TRANSPORT_PAUSED_RECORDING:
	case TRANSPORT_RECORDING:
		/* action not allowed in these states - error 701 */
		upnp_set_error(event, UPNP_TRANSPORT_E_TRANSITION_NA,
			       "Transition to PLAY not allowed; allowed=%s",
			       get_var(TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS));
		rc = -1;
		break;
	}
	service_unlock();

	return rc;
}

static int pause_stream(struct action_event *event)
{
	if (!has_instance_id(event)) {
		return -1;
	}

	int rc = 0;
	service_lock();
	switch (transport_state_) {
        case TRANSPORT_PAUSED_PLAYBACK:
		// Nothing to change.
		break;

	case TRANSPORT_PLAYING:
		if (output_pause()) {
			upnp_set_error(event, 704, "Pause failed");
			rc = -1;
		} else {
			change_transport_state(TRANSPORT_PAUSED_PLAYBACK);
		}
		break;

        default:
		/* action not allowed in these states - error 701 */
		upnp_set_error(event, UPNP_TRANSPORT_E_TRANSITION_NA,
			       "Transition to PAUSE not allowed; allowed=%s",
			       get_var(TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS));
		rc = -1;
        }
	service_unlock();

	return rc;
}

static int seek(struct action_event *event) {
	if (!has_instance_id(event)) return -1;
	const char *unit = upnp_get_string(event, "Unit");
	const char *target = upnp_get_string(event, "Target");
	if (!unit || !target) return -1;
	if (strcmp(unit, "REL_TIME") && strcmp(unit, "ABS_TIME")) {
		upnp_set_error(event, UPNP_TRANSPORT_E_SEEKMODE_NS, "Unsupported seek mode");
		return -1;
	}
	gint64 nanos;
	if (!parse_upnp_time(target,&nanos)) {
		upnp_set_error(event, UPNP_TRANSPORT_E_ILL_SEEKTARGET, "Invalid seek time");
		return -1;
	}
	service_lock();
	if (output_seek(nanos) != 0) {
		upnp_set_error(event, UPNP_TRANSPORT_E_ILL_SEEKTARGET, "Seek unavailable");
		service_unlock();
		return -1;
	}
	replace_var(TRANSPORT_VAR_REL_TIME_POS, target);
	service_unlock();
	return 0;
}

static int step_track(struct action_event *event, gboolean forward) {
	if (!has_instance_id(event)) return -1;

	service_lock();
	int result = -1;
	const char *uri = get_var(TRANSPORT_VAR_NEXT_AV_URI);
	if (transport_state_ != TRANSPORT_STOPPED && transport_state_ != TRANSPORT_PLAYING) {
		upnp_set_error(event, UPNP_TRANSPORT_E_TRANSITION_NA, "Track change unavailable");
	} else if (!forward || !*uri) {
		/* Each AVTransport URI contains one track. There is no previous
		 * track within that media; the controller owns its history. */
		upnp_set_error(event, UPNP_TRANSPORT_E_ILL_SEEKTARGET, "No track in that direction");
	} else {
		const char *meta = get_var(TRANSPORT_VAR_NEXT_AV_URI_META);
		int update_meta = replace_transport_uri_and_meta(uri, meta);
		replace_current_uri_and_meta(uri, meta);
		output_set_next_uri("", "");
		result = output_set_uri(uri, update_meta ? update_meta_from_stream : NULL);
		replace_var(TRANSPORT_VAR_NEXT_AV_URI, "");
		replace_var(TRANSPORT_VAR_NEXT_AV_URI_META, "");
		reset_track_time();
		replace_var(TRANSPORT_VAR_TRANSPORT_STATUS, result ? "ERROR_OCCURRED" : "OK");
		change_transport_state(result ? TRANSPORT_STOPPED : transport_state_);
		if (result)
			upnp_set_error(event, UPNP_TRANSPORT_E_READ_ERROR, "Unable to load next track");
	}
	service_unlock();
	return result;
}

static int next_track(struct action_event *event) {
	return step_track(event, TRUE);
}

static int previous_track(struct action_event *event) {
	return step_track(event, FALSE);
}

static struct action transport_actions[] = {
	[TRANSPORT_CMD_GETCURRENTTRANSPORTACTIONS] = {"GetCurrentTransportActions", get_current_transportactions},
	[TRANSPORT_CMD_GETDEVICECAPABILITIES] =     {"GetDeviceCapabilities", get_device_caps},
	[TRANSPORT_CMD_GETMEDIAINFO] =              {"GetMediaInfo", get_media_info},
	[TRANSPORT_CMD_GETPOSITIONINFO] =           {"GetPositionInfo", get_position_info},
	[TRANSPORT_CMD_GETTRANSPORTINFO] =          {"GetTransportInfo", get_transport_info},
	[TRANSPORT_CMD_GETTRANSPORTSETTINGS] =      {"GetTransportSettings", get_transport_settings},
	[TRANSPORT_CMD_PAUSE] =                     {"Pause", pause_stream},
	[TRANSPORT_CMD_PLAY] =                      {"Play", play},
	[TRANSPORT_CMD_SEEK] =                      {"Seek", seek},
	[TRANSPORT_CMD_NEXT] =                      {"Next", next_track},
	[TRANSPORT_CMD_PREVIOUS] =                  {"Previous", previous_track},
	[TRANSPORT_CMD_SETAVTRANSPORTURI] =         {"SetAVTransportURI", set_avtransport_uri},	/* RC9800i */
	[TRANSPORT_CMD_STOP] =                      {"Stop", stop},
	[TRANSPORT_CMD_SETNEXTAVTRANSPORTURI] =     {"SetNextAVTransportURI", set_next_avtransport_uri},

	//[TRANSPORT_CMD_RECORD] =                    {"Record", NULL},	/* optional */
	//[TRANSPORT_CMD_NEXT] =                      {"Next", next},
	//[TRANSPORT_CMD_PREVIOUS] =                  {"Previous", previous},
	[TRANSPORT_CMD_SETPLAYMODE] =               {"SetPlayMode", set_play_mode},
	//[TRANSPORT_CMD_SETRECORDQUALITYMODE] =      {"SetRecordQualityMode", NULL},	/* optional */

	[TRANSPORT_CMD_COUNT] =                  {NULL, NULL}
};

struct service *upnp_transport_get_service(void) {
	static struct service transport_service_ = {
		.service_mutex =        &transport_mutex,
		.service_id =           TRANSPORT_SERVICE_ID,
		.service_type =         TRANSPORT_TYPE,
		.scpd_url =		TRANSPORT_SCPD_URL,
		.control_url =		TRANSPORT_CONTROL_URL,
		.event_url =		TRANSPORT_EVENT_URL,
		.event_xml_ns =         TRANSPORT_EVENT_XML_NS,
		.actions =              transport_actions,
		.action_arguments =     argument_list,
		.variable_container =   NULL, // set later.
		.last_change =          NULL,
		.command_count =        TRANSPORT_CMD_COUNT,
	};

	static struct var_meta transport_var_meta[] = {
		{TRANSPORT_VAR_TRANSPORT_STATE, "TransportState", "STOPPED",
		 EV_NO, DATATYPE_STRING, transport_states, NULL },
		{TRANSPORT_VAR_TRANSPORT_STATUS, "TransportStatus", "OK",
		 EV_NO, DATATYPE_STRING, transport_stati, NULL },
		{TRANSPORT_VAR_PLAY_MEDIUM, "PlaybackStorageMedium", "NONE",
		 EV_NO, DATATYPE_STRING, media, NULL },
		{TRANSPORT_VAR_REC_MEDIUM, "RecordStorageMedium", "NOT_IMPLEMENTED",
		 EV_NO, DATATYPE_STRING, media, NULL },
		{TRANSPORT_VAR_PLAY_MEDIA, "PossiblePlaybackStorageMedia", "NETWORK,UNKNOWN",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_REC_MEDIA, "PossibleRecordStorageMedia","NOT_IMPLEMENTED",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_CUR_PLAY_MODE, "CurrentPlayMode", "NORMAL",
		 EV_NO, DATATYPE_STRING, playmodi, NULL},
		{TRANSPORT_VAR_TRANSPORT_PLAY_SPEED, "TransportPlaySpeed", "1",
		 EV_NO, DATATYPE_STRING, playspeeds, NULL },
		{TRANSPORT_VAR_REC_MEDIUM_WR_STATUS, "RecordMediumWriteStatus", "NOT_IMPLEMENTED",
		 EV_NO, DATATYPE_STRING, rec_write_stati, NULL },
		{TRANSPORT_VAR_CUR_REC_QUAL_MODE, "CurrentRecordQualityMode","NOT_IMPLEMENTED",
		 EV_NO, DATATYPE_STRING, rec_quality_modi, NULL },
		{TRANSPORT_VAR_POS_REC_QUAL_MODE, "PossibleRecordQualityModes", "NOT_IMPLEMENTED",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_NR_TRACKS, "NumberOfTracks", "0",
		 EV_NO, DATATYPE_UI4, NULL, &track_nr_range }, /* no step */
		{TRANSPORT_VAR_CUR_TRACK, "CurrentTrack", "0",
		 EV_NO, DATATYPE_UI4, NULL, &track_range },
		{TRANSPORT_VAR_CUR_TRACK_DUR, "CurrentTrackDuration", kZeroTime,
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_CUR_MEDIA_DUR, "CurrentMediaDuration", kZeroTime,
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_CUR_TRACK_META, "CurrentTrackMetaData", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_CUR_TRACK_URI, "CurrentTrackURI", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_AV_URI, "AVTransportURI", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_AV_URI_META, "AVTransportURIMetaData", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_NEXT_AV_URI, "NextAVTransportURI", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_NEXT_AV_URI_META, "NextAVTransportURIMetaData", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_REL_TIME_POS, "RelativeTimePosition", kZeroTime,
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_ABS_TIME_POS, "AbsoluteTimePosition", "NOT_IMPLEMENTED",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_REL_CTR_POS, "RelativeCounterPosition", "2147483647",
		 EV_NO, DATATYPE_I4, NULL, NULL },
		{TRANSPORT_VAR_ABS_CTR_POS, "AbsoluteCounterPosition", "2147483647",
		 EV_NO, DATATYPE_I4, NULL, NULL },
		{TRANSPORT_VAR_LAST_CHANGE, "LastChange", "<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVT/\"/>",
		 EV_YES, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_AAT_SEEK_MODE, "A_ARG_TYPE_SeekMode", "REL_TIME",
		 EV_NO, DATATYPE_STRING, aat_seekmodi, NULL },
		{TRANSPORT_VAR_AAT_SEEK_TARGET, "A_ARG_TYPE_SeekTarget", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },
		{TRANSPORT_VAR_AAT_INSTANCE_ID, "A_ARG_TYPE_InstanceID", "0",
		 EV_NO, DATATYPE_UI4, NULL, NULL },
		{TRANSPORT_VAR_CUR_TRANSPORT_ACTIONS, "CurrentTransportActions", "",
		 EV_NO, DATATYPE_STRING, NULL, NULL },

		{TRANSPORT_VAR_COUNT, NULL, NULL, EV_NO, DATATYPE_UNKNOWN, NULL, NULL }
	};

	if (transport_service_.variable_container == NULL) {
		state_variables_ = VariableContainer_new(TRANSPORT_VAR_COUNT,
							 transport_var_meta);
		transport_service_.variable_container = state_variables_;
	}
	return &transport_service_;
}

void upnp_transport_init(struct upnp_device *device) {
	struct service *service = upnp_transport_get_service();
	pthread_mutex_lock(&transport_mutex);
	assert(service->last_change == NULL);
	service->last_change =
		UPnPLastChangeCollector_new(service->variable_container,
					    TRANSPORT_EVENT_XML_NS,
					    device, TRANSPORT_SERVICE_ID);
	// Times and counters should not be evented. We only change REL_TIME
	// right now anyway (AVTransport-v1 document, 2.3.1 Event Model)
	UPnPLastChangeCollector_add_ignore(service->last_change,
					   TRANSPORT_VAR_REL_TIME_POS);
	UPnPLastChangeCollector_add_ignore(service->last_change,
					   TRANSPORT_VAR_ABS_TIME_POS);
	UPnPLastChangeCollector_add_ignore(service->last_change,
					   TRANSPORT_VAR_REL_CTR_POS);
	UPnPLastChangeCollector_add_ignore(service->last_change,
					   TRANSPORT_VAR_ABS_CTR_POS);
	pthread_mutex_unlock(&transport_mutex);

	pthread_t thread;
	pthread_create(&thread, NULL, thread_update_track_time, NULL);
}

void upnp_transport_register_variable_listener(variable_change_listener_t cb,
					       void *userdata) {
	VariableContainer_register_callback(state_variables_, cb, userdata);
}
