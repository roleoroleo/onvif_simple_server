/*
 * Copyright (c) 2026 roleo.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef ONVIF_SIMPLE_SERVER_H
#define ONVIF_SIMPLE_SERVER_H

#define DAEMON_NO_CHDIR          01 /* Don't chdir ("/") */
#define DAEMON_NO_CLOSE_FILES    02 /* Don't close all open files */
#define DAEMON_NO_REOPEN_STD_FDS 04 /* Don't reopen stdin, stdout, and stderr to /dev/null */
#define DAEMON_NO_UMASK0        010 /* Don't do a umask(0) */
#define DAEMON_MAX_CLOSE       8192 /* Max file descriptors to close if sysconf(_SC_OPEN_MAX) is indeterminate */

typedef struct {
    int enable;
    const char *username;
    const char *password;
    const char *nonce;
    const char *created;
    int  type;
} username_token_t;

typedef enum {
    VIDEO_NONE,
    JPEG,
    MPEG4,
    H264,
    H265
} stream_type;

typedef enum {
    AUDIO_NONE,
    G711,
    G726,
    AAC
} audio_type;

typedef enum {
    IDLE_STATE_CLOSE,
    IDLE_STATE_OPEN
} idle_state;

typedef struct {
    char *name;
    int  width;
    int  height;
    char *url;
    char *snapurl;
    int  type;
    int  bitrate;       /* kbps, 0 = unknown */
    int  framerate;     /* fps, 0 = unknown */
    int  audio_encoder;
    int  audio_decoder;
    int  metadata;      /* carries a metadata track (Profile M) */
} stream_profile_t;

typedef struct {
    int idle_state;
    char *close;
    char *open;
} relay_output_t;

typedef struct {
    int enable;
    int zoom_enable;
    double min_step_x;
    double max_step_x;
    double min_step_y;
    double max_step_y;
    double min_step_z;
    double max_step_z;
    char *get_position;
    char *is_moving;
    char *move_left;
    char *move_right;
    char *move_up;
    char *move_down;
    char *move_in;
    char *move_out;
    char *move_stop;
    char *move_preset;
    char *goto_home_position;
    char *set_preset;
    char *set_home_position;
    char *remove_preset;
    char *jump_to_abs;
    char *jump_to_rel;
    char *get_presets;
} ptz_node_t;

#define MAX_EVENT_SOURCES 4

typedef struct {
    char *name;
    char *type;
    char *value;
} event_source_t;

typedef struct {
    char *topic;
    char *source_name;
    char *source_type;
    char *source_value;
    char *input_file;
    // Described event: data_name and data_type set, the value is the content of input_file
    event_source_t extra_sources[MAX_EVENT_SOURCES - 1];
    int extra_sources_num;
    char *data_name;
    char *data_type;
    int non_property;   // only for described events
    int too_many_sources;
} event_t;

#define EVENT_IS_DESCRIBED(e) ((e)->data_name != NULL)
#define EVENT_IS_PROPERTY(e) (!EVENT_IS_DESCRIBED(e) || !(e)->non_property)

// Item names and types of an event message; NULL source_type means tt:ReferenceToken
void get_event_description(const event_t *e, const char **source_type,
        const char **data_name, const char **data_type);
// Returns 0 if the event is usable, else logs why and returns -1
int event_check(const event_t *e);

typedef struct {
    int   port;
    char *user;
    char *password;

    // Device Information
    char *manufacturer;
    char *model;
    char *firmware_ver;
    char *serial_num;
    char *hardware_id;

    char device_uuid[37];   /* stable MAC-based UUID v5 */
    char address[46];       /* resolved local IP (plain, no scope ID) */
    char address_url[48];   /* URL-safe: IPv6 wrapped in [...] */
    char base_url[256];     /* "scheme://host[:port]" for addresses in replies */

    char *ifs;

    // Advanced options
    int adv_enable_media2;
    int adv_enable_imaging;          /* advertise the Imaging service */
    int adv_enable_analytics;        /* Profile M: metadata and Analytics service, needs Media2 */
    char *analytics_file;            /* analytics description file written by the pipeline */
    int adv_empty_if_unknown;
    int adv_fault_if_unknown;
    int adv_fault_if_set;
    int adv_synology_nvr;
    int adv_disable_reboot;          /* refuse SystemReboot */
    char h264_profile[16];           /* advertised for the first H.264 profile */

    char *factory_default_command;   /* SetSystemFactoryDefault hook; NULL = op not supported */
    char *sync_point_command;        /* SetSynchronizationPoint hook; NULL = request only acknowledged */

    // Media service
    stream_profile_t *profiles;
    int profiles_num;

    char **scopes;
    int scopes_num;

    // Relay service
    relay_output_t *relay_outputs;
    int relay_outputs_num;

    // PZZ service
    ptz_node_t ptz_node;

    // Event service
    event_t *events;
    int events_enable;
    int events_num;

    // Imaging service
    char *imaging_set_command;       /* SetImagingSettings hook; NULL = op not supported */
    char *imaging_focus_command;     /* Move/Stop focus hook; NULL = no focus control */
    char *imaging_status_command;    /* prints "<position> <IDLE|MOVING|UNKNOWN>"; NULL = UNKNOWN */
    int imaging_focus_auto;          /* AutoFocusMode reported by GetImagingSettings */
    double imaging_brightness;       /* current values reported by GetImagingSettings, 0.0 .. 1.0 */
    double imaging_contrast;
    double imaging_saturation;
    double imaging_sharpness;
    int imaging_ircut_on;
    int imaging_wb_auto;
    int imaging_exposure_auto;
    int imaging_wdr_on;

} service_context_t;

// returns 0 on success -1 on error
int daemonize(int flags);

#endif //ONVIF_SIMPLE_SERVER_H
