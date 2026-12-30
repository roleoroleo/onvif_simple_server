/*
 * Copyright (c) 2024 roleo.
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media_service.h"
#include "conf.h"
#include "fault.h"
#include "utils.h"
#include "log.h"
#include "ezxml_wrapper.h"
#include "onvif_simple_server.h"
#include "ptz_service.h"

extern service_context_t service_ctx;

/*
 * The ONVIF VideoSource models the physical sensor, which is independent of any
 * single encoder profile. Report it from the profile with the largest frame area
 * so a low resolution sub stream never shrinks the advertised source dimensions.
 */
static int get_video_source_index()
{
    int i, idx = 0;
    long best = -1;

    for (i = 0; i < service_ctx.profiles_num; i++) {
        long area = (long) service_ctx.profiles[i].width * service_ctx.profiles[i].height;
        if (area > best) {
            best = area;
            idx = i;
        }
    }

    return idx;
}

int media_get_service_capabilities()
{
    long size = cat(NULL, "media_service_files/GetServiceCapabilities.xml", 0);

    output_http_headers(size);

    return cat("stdout", "media_service_files/GetServiceCapabilities.xml", 0);
}

int media_get_video_sources()
{
    // Get the video source from the profile with the largest frame area
    char stmp_w[16], stmp_h[16], stmp_fps[8];
    int vsrc = get_video_source_index();

    snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[vsrc].width);
    snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[vsrc].height);
    snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[vsrc].framerate);
    long size = cat(NULL, "media_service_files/GetVideoSources.xml", 6,
            "%WIDTH%", stmp_w,
            "%HEIGHT%", stmp_h,
            "%FRAMERATE%", stmp_fps);

    output_http_headers(size);

    return cat("stdout", "media_service_files/GetVideoSources.xml", 6,
            "%WIDTH%", stmp_w,
            "%HEIGHT%", stmp_h,
            "%FRAMERATE%", stmp_fps);
}

int media_get_video_source_configurations()
{
    char profiles_num[2], stmp_w[16], stmp_h[16];
    int vsrc = get_video_source_index();

    snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);
    snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[vsrc].width);
    snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[vsrc].height);
    long size = cat(NULL, "media_service_files/GetVideoSourceConfigurations.xml", 6,
            "%PROFILES_NUM%", profiles_num,
            "%WIDTH%", stmp_w,
            "%HEIGHT%", stmp_h);

    output_http_headers(size);

    return cat("stdout", "media_service_files/GetVideoSourceConfigurations.xml", 6,
            "%PROFILES_NUM%", profiles_num,
            "%WIDTH%", stmp_w,
            "%HEIGHT%", stmp_h);
}

int media_get_video_source_configuration()
{
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    char profiles_num[2], stmp_w[16], stmp_h[16];

    if (configuration_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -1;
    }

    if (strncasecmp("VideoSourceConfigToken", configuration_token, 22) == 0) {

        int vsrc = get_video_source_index();
        snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);
        snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[vsrc].width);
        snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[vsrc].height);
        long size = cat(NULL, "media_service_files/GetVideoSourceConfiguration.xml", 6,
                "%PROFILES_NUM%", profiles_num,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetVideoSourceConfiguration.xml", 6,
                "%PROFILES_NUM%", profiles_num,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h);

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -2;
    }
}

int media_get_compatible_video_source_configurations()
{
    // Get the video source configuration from the 1st profile
    // Ignore the requested token
    char profiles_num[2];
    char stmp_w[16], stmp_h[16];
    int vsrc = get_video_source_index();

    snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);
    snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[vsrc].width);
    snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[vsrc].height);
    long size = cat(NULL, "media_service_files/GetCompatibleVideoSourceConfigurations.xml", 8,
            "%PROFILES_NUM%", profiles_num,
            "%WIDTH%", stmp_w,
            "%HEIGHT%", stmp_h,
            "%PROFILE_TYPE", service_ctx.h264_profile);

    output_http_headers(size);

    return cat("stdout", "media_service_files/GetCompatibleVideoSourceConfigurations.xml", 8,
            "%PROFILES_NUM%", profiles_num,
            "%WIDTH%", stmp_w,
            "%HEIGHT%", stmp_h,
            "%PROFILE_TYPE", service_ctx.h264_profile);
}

int media_get_video_source_configuration_options()
{
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    const char *profile_token = get_element("ProfileToken", "Body");
    const char *token;
    char stmp_w[16], stmp_h[16];

    if (profile_token != NULL) {
        token = profile_token;
    } else if (configuration_token != NULL) {
        token = configuration_token;
    } else {
        token = service_ctx.profiles[0].name;
    }

    if ((strcasecmp(service_ctx.profiles[0].name, token) == 0) ||
            ((service_ctx.profiles_num == 2) && (strcasecmp(service_ctx.profiles[1].name, token) == 0)) ||
            (strcasecmp("VideoSourceConfigToken", token) == 0)) {

        int vsrc = get_video_source_index();
        snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[vsrc].width);
        snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[vsrc].height);
        long size = cat(NULL, "media_service_files/GetVideoSourceConfigurationOptions.xml", 4,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetVideoSourceConfigurationOptions.xml", 4,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h);

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -1;
    }
}

int media_get_profiles()
{
    char profiles_num[2];
    char stmp_vsc_w[16], stmp_vsc_h[16];
    char stmp_w[16], stmp_h[16], stmp_br[16], stmp_fps[16];
    char audio_enc_h[16], audio_enc_l[16];
    char video_enc_h[16], video_enc_l[16];
    long size;
    int c;
    char dest_a[] = "stdout";
    char *dest;
    char min_x[256], max_x[256], min_y[256], max_y[256], min_z[256], max_z[256];
    int vsrc = get_video_source_index();

    audio_enc_h[0] = '\0';
    audio_enc_l[0] = '\0';
    snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);
    snprintf(min_x, sizeof(min_x), "%.1f", service_ctx.ptz_node.min_step_x);
    snprintf(max_x, sizeof(max_x), "%.1f", service_ctx.ptz_node.max_step_x);
    snprintf(min_y, sizeof(min_y), "%.1f", service_ctx.ptz_node.min_step_y);
    snprintf(max_y, sizeof(max_y), "%.1f", service_ctx.ptz_node.max_step_y);
    snprintf(min_z, sizeof(min_z), "%.1f", service_ctx.ptz_node.min_step_z);
    snprintf(max_z, sizeof(max_z), "%.1f", service_ctx.ptz_node.max_step_z);

    if (service_ctx.profiles_num == 1) {

        // We need 1st step to evaluate content length
        for (c = 0; c < 2; c++) {
            if (c == 0) {
                dest = NULL;
            } else {
                dest = dest_a;
                output_http_headers(size);
            }

            size = cat(dest, "media_service_files/GetProfiles_header.xml", 2,
                    "%PROFILE0%", service_ctx.profiles[0].name);

            // Get the video source configuration from the 1st profile
            snprintf(stmp_vsc_w, sizeof(stmp_vsc_w), "%d", service_ctx.profiles[vsrc].width);
            snprintf(stmp_vsc_h, sizeof(stmp_vsc_h), "%d", service_ctx.profiles[vsrc].height);
            size += cat(dest, "media_service_files/GetProfile_VSC.xml", 6,
                    "%PROFILES_NUM%", profiles_num,
                    "%VSC_WIDTH%", stmp_vsc_w,
                    "%VSC_HEIGHT%", stmp_vsc_h);

            if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {
                size += cat(dest, "media_service_files/GetProfile_ASC.xml", 2,
                        "%PROFILES_NUM%", profiles_num);
            }

            snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[0].width);
            snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[0].height);
            snprintf(stmp_br, sizeof(stmp_br), "%d", service_ctx.profiles[0].bitrate > 0 ? service_ctx.profiles[0].bitrate : 5000);
            snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[0].framerate > 0 ? service_ctx.profiles[0].framerate : 30);
            set_video_codec(video_enc_h, 16, service_ctx.profiles[0].type, 1);
            size += cat(dest, "media_service_files/GetProfile_VEC.xml", 14,
                    "%PROFILE%", service_ctx.profiles[0].name,
                    "%WIDTH%", stmp_w,
                    "%HEIGHT%", stmp_h,
                    "%H264PROFILE%", service_ctx.h264_profile,
                    "%BITRATE%", stmp_br,
                    "%FRAMERATE%", stmp_fps,
                    "%ENCODING%", video_enc_h);

            if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {
                set_audio_codec(audio_enc_h, 16, service_ctx.profiles[0].audio_encoder, 1);
                size += cat(dest, "media_service_files/GetProfile_AEC.xml", 4,
                        "%PROFILE%", service_ctx.profiles[0].name,
                        "%AUDIO_ENCODING%", audio_enc_h);
            }

            if (service_ctx.ptz_node.enable == 1) {
                size += cat(dest, ptz_supports_zoom() ? "media_service_files/GetProfile_PTZ.xml" : "media_service_files/GetProfile_PTZ_nozoom.xml", 12,
                        "%MIN_X%", min_x,
                        "%MAX_X%", max_x,
                        "%MIN_Y%", min_y,
                        "%MAX_Y%", max_y,
                        "%MIN_Z%", min_z,
                        "%MAX_Z%", max_z);
            }

            size += cat(dest, "media_service_files/GetProfiles_footer.xml", 0);
        }

    } else if (service_ctx.profiles_num == 2) {

        // We need 1st step to evaluate content length
        for (c = 0; c < 2; c++) {
            if (c == 0) {
                dest = NULL;
            } else {
                dest = dest_a;
                output_http_headers(size);
            }

            size = cat(dest, "media_service_files/GetProfiles_header.xml", 2,
                    "%PROFILE0%", service_ctx.profiles[0].name);

            // Get the video source configuration from the 1st profile
            snprintf(stmp_vsc_w, sizeof(stmp_vsc_w), "%d", service_ctx.profiles[vsrc].width);
            snprintf(stmp_vsc_h, sizeof(stmp_vsc_h), "%d", service_ctx.profiles[vsrc].height);
            size += cat(dest, "media_service_files/GetProfile_VSC.xml", 6,
                    "%PROFILES_NUM%", profiles_num,
                    "%VSC_WIDTH%", stmp_vsc_w,
                    "%VSC_HEIGHT%", stmp_vsc_h);

            if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {
                size += cat(dest, "media_service_files/GetProfile_ASC.xml", 2,
                        "%PROFILES_NUM%", profiles_num);
            }

            snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[0].width);
            snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[0].height);
            snprintf(stmp_br, sizeof(stmp_br), "%d", service_ctx.profiles[0].bitrate > 0 ? service_ctx.profiles[0].bitrate : 5000);
            snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[0].framerate > 0 ? service_ctx.profiles[0].framerate : 30);
            set_video_codec(video_enc_h, 16, service_ctx.profiles[0].type, 1);
            size += cat(dest, "media_service_files/GetProfile_VEC.xml", 14,
                    "%PROFILE%", service_ctx.profiles[0].name,
                    "%WIDTH%", stmp_w,
                    "%HEIGHT%", stmp_h,
                    "%H264PROFILE%", service_ctx.h264_profile,
                    "%BITRATE%", stmp_br,
                    "%FRAMERATE%", stmp_fps,
                    "%ENCODING%", video_enc_h);

            if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {

                set_audio_codec(audio_enc_h, 16, service_ctx.profiles[0].audio_encoder, 1);
                size += cat(dest, "media_service_files/GetProfile_AEC.xml", 4,
                        "%PROFILE%", service_ctx.profiles[0].name,
                        "%AUDIO_ENCODING%", audio_enc_h);
            }

            if (service_ctx.ptz_node.enable == 1) {
                size += cat(dest, ptz_supports_zoom() ? "media_service_files/GetProfile_PTZ.xml" : "media_service_files/GetProfile_PTZ_nozoom.xml", 12,
                        "%MIN_X%", min_x,
                        "%MAX_X%", max_x,
                        "%MIN_Y%", min_y,
                        "%MAX_Y%", max_y,
                        "%MIN_Z%", min_z,
                        "%MAX_Z%", max_z);
            }

            size += cat(dest, "media_service_files/GetProfiles_middle.xml", 2,
                    "%PROFILE1%", service_ctx.profiles[1].name);

            // Get the video source configuration from the 1st profile
            snprintf(stmp_vsc_w, sizeof(stmp_vsc_w), "%d", service_ctx.profiles[vsrc].width);
            snprintf(stmp_vsc_h, sizeof(stmp_vsc_h), "%d", service_ctx.profiles[vsrc].height);
            size += cat(dest, "media_service_files/GetProfile_VSC.xml", 6,
                    "%PROFILES_NUM%", profiles_num,
                    "%VSC_WIDTH%", stmp_vsc_w,
                    "%VSC_HEIGHT%", stmp_vsc_h);

            if (service_ctx.profiles[1].audio_encoder != AUDIO_NONE) {
                size += cat(dest, "media_service_files/GetProfile_ASC.xml", 4,
                        "%USE_COUNT%", "2",
                        "%PROFILES_NUM%", profiles_num);
            }

            snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[1].width);
            snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[1].height);
            snprintf(stmp_br, sizeof(stmp_br), "%d", service_ctx.profiles[1].bitrate > 0 ? service_ctx.profiles[1].bitrate : 5000);
            snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[1].framerate > 0 ? service_ctx.profiles[1].framerate : 30);
            set_video_codec(video_enc_l, 16, service_ctx.profiles[1].type, 1);
            size += cat(dest, "media_service_files/GetProfile_VEC.xml", 14,
                    "%PROFILE%", service_ctx.profiles[1].name,
                    "%WIDTH%", stmp_w,
                    "%HEIGHT%", stmp_h,
                    "%H264PROFILE%", "Main",
                    "%BITRATE%", stmp_br,
                    "%FRAMERATE%", stmp_fps,
                    "%ENCODING%", video_enc_l);

            if (service_ctx.profiles[1].audio_encoder != AUDIO_NONE) {

                set_audio_codec(audio_enc_l, 16, service_ctx.profiles[1].audio_encoder, 1);
                size += cat(dest, "media_service_files/GetProfile_AEC.xml", 4,
                        "%PROFILE%", service_ctx.profiles[1].name,
                        "%AUDIO_ENCODING%", audio_enc_l);
            }

            if (service_ctx.ptz_node.enable == 1) {
                size += cat(dest, ptz_supports_zoom() ? "media_service_files/GetProfile_PTZ.xml" : "media_service_files/GetProfile_PTZ_nozoom.xml", 12,
                        "%MIN_X%", min_x,
                        "%MAX_X%", max_x,
                        "%MIN_Y%", min_y,
                        "%MAX_Y%", max_y,
                        "%MIN_Z%", min_z,
                        "%MAX_Z%", max_z);
            }

            size += cat(dest, "media_service_files/GetProfiles_footer.xml", 0);
        }

    } else {
        long size = cat(NULL, "media_service_files/GetProfiles_none.xml", 0);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetProfiles_none.xml", 0);
    }
}

int media_get_profile()
{
    char profiles_num[2];
    char stmp_vsc_w[16], stmp_vsc_h[16];
    char stmp_w[16], stmp_h[16], stmp_br[16], stmp_fps[16];
    const char *profile_token = get_element("ProfileToken", "Body");
    char audio_enc_h[16], audio_enc_l[16];
    char video_enc_h[16], video_enc_l[16];
    long size;
    int c;
    char dest_a[] = "stdout";
    char *dest;
    char min_x[256], max_x[256], min_y[256], max_y[256], min_z[256], max_z[256];
    int vsrc = get_video_source_index();

    if (profile_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile token does not exist");
        return -1;
    }

    snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);
    snprintf(min_x, sizeof(min_x), "%.1f", service_ctx.ptz_node.min_step_x);
    snprintf(max_x, sizeof(max_x), "%.1f", service_ctx.ptz_node.max_step_x);
    snprintf(min_y, sizeof(min_y), "%.1f", service_ctx.ptz_node.min_step_y);
    snprintf(max_y, sizeof(max_y), "%.1f", service_ctx.ptz_node.max_step_y);
    snprintf(min_z, sizeof(min_z), "%.1f", service_ctx.ptz_node.min_step_z);
    snprintf(max_z, sizeof(max_z), "%.1f", service_ctx.ptz_node.max_step_z);

    if ((service_ctx.profiles_num > 0) &&
            (strcasecmp(service_ctx.profiles[0].name, profile_token) == 0)) {

        // We need 1st step to evaluate content length
        for (c = 0; c < 2; c++) {
            if (c == 0) {
                dest = NULL;
            } else {
                dest = dest_a;
                output_http_headers(size);
            }

            size = cat(dest, "media_service_files/GetProfile_header.xml", 2,
                    "%PROFILE%", profile_token);

            // Get the video source configuration from the 1st profile
            snprintf(stmp_vsc_w, sizeof(stmp_vsc_w), "%d", service_ctx.profiles[vsrc].width);
            snprintf(stmp_vsc_h, sizeof(stmp_vsc_h), "%d", service_ctx.profiles[vsrc].height);
            size += cat(dest, "media_service_files/GetProfile_VSC.xml", 6,
                    "%PROFILES_NUM%", profiles_num,
                    "%VSC_WIDTH%", stmp_vsc_w,
                    "%VSC_HEIGHT%", stmp_vsc_h);

            if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {
                size += cat(dest, "media_service_files/GetProfile_ASC.xml", 2,
                        "%PROFILES_NUM%", profiles_num);
            }

            snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[0].width);
            snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[0].height);
            snprintf(stmp_br, sizeof(stmp_br), "%d", service_ctx.profiles[0].bitrate > 0 ? service_ctx.profiles[0].bitrate : 5000);
            snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[0].framerate > 0 ? service_ctx.profiles[0].framerate : 30);
            set_video_codec(video_enc_h, 16, service_ctx.profiles[0].type, 1);
            size += cat(dest, "media_service_files/GetProfile_VEC.xml", 14,
                    "%PROFILE%", profile_token,
                    "%WIDTH%", stmp_w,
                    "%HEIGHT%", stmp_h,
                    "%H264PROFILE%", service_ctx.h264_profile,
                    "%BITRATE%", stmp_br,
                    "%FRAMERATE%", stmp_fps,
                    "%ENCODING%", video_enc_h);

            if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {

                set_audio_codec(audio_enc_h, 16, service_ctx.profiles[0].audio_encoder, 1);
                size += cat(dest, "media_service_files/GetProfile_AEC.xml", 4,
                        "%PROFILE%", service_ctx.profiles[0].name,
                        "%AUDIO_ENCODING%", audio_enc_h);
            }

            if (service_ctx.ptz_node.enable == 1) {
                size += cat(dest, ptz_supports_zoom() ? "media_service_files/GetProfile_PTZ.xml" : "media_service_files/GetProfile_PTZ_nozoom.xml", 12,
                        "%MIN_X%", min_x,
                        "%MAX_X%", max_x,
                        "%MIN_Y%", min_y,
                        "%MAX_Y%", max_y,
                        "%MIN_Z%", min_z,
                        "%MAX_Z%", max_z);
            }

            size += cat(dest, "media_service_files/GetProfile_footer.xml", 0);
        }

    } else if ((service_ctx.profiles_num == 2) &&
            (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0)) {

        // We need 1st step to evaluate content length
        for (c = 0; c < 2; c++) {
            if (c == 0) {
                dest = NULL;
            } else {
                dest = dest_a;
                output_http_headers(size);
            }

            size = cat(dest, "media_service_files/GetProfile_header.xml", 2,
                    "%PROFILE%", profile_token);

            // Get the video source configuration from the 1st profile
            snprintf(stmp_vsc_w, sizeof(stmp_vsc_w), "%d", service_ctx.profiles[vsrc].width);
            snprintf(stmp_vsc_h, sizeof(stmp_vsc_h), "%d", service_ctx.profiles[vsrc].height);
            size += cat(dest, "media_service_files/GetProfile_VSC.xml", 6,
                    "%PROFILES_NUM%", profiles_num,
                    "%VSC_WIDTH%", stmp_vsc_w,
                    "%VSC_HEIGHT%", stmp_vsc_h);

            if (service_ctx.profiles[1].audio_encoder != AUDIO_NONE) {
                size += cat(dest, "media_service_files/GetProfile_ASC.xml", 2,
                        "%PROFILES_NUM%", profiles_num);
            }

            snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[1].width);
            snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[1].height);
            snprintf(stmp_br, sizeof(stmp_br), "%d", service_ctx.profiles[1].bitrate > 0 ? service_ctx.profiles[1].bitrate : 5000);
            snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[1].framerate > 0 ? service_ctx.profiles[1].framerate : 30);
            set_video_codec(video_enc_l, 16, service_ctx.profiles[1].type, 1);
            size += cat(dest, "media_service_files/GetProfile_VEC.xml", 14,
                    "%PROFILE%", profile_token,
                    "%WIDTH%", stmp_w,
                    "%HEIGHT%", stmp_h,
                    "%H264PROFILE%", "Main",
                    "%BITRATE%", stmp_br,
                    "%FRAMERATE%", stmp_fps,
                    "%ENCODING%", video_enc_l);

            if (service_ctx.profiles[1].audio_encoder != AUDIO_NONE) {

                set_audio_codec(audio_enc_h, 16, service_ctx.profiles[1].audio_encoder, 1);
                size += cat(dest, "media_service_files/GetProfile_AEC.xml", 4,
                        "%PROFILE%", service_ctx.profiles[1].name,
                        "%AUDIO_ENCODING%", audio_enc_h);
            }

            if (service_ctx.ptz_node.enable == 1) {
                size += cat(dest, ptz_supports_zoom() ? "media_service_files/GetProfile_PTZ.xml" : "media_service_files/GetProfile_PTZ_nozoom.xml", 12,
                        "%MIN_X%", min_x,
                        "%MAX_X%", max_x,
                        "%MIN_Y%", min_y,
                        "%MAX_Y%", max_y,
                        "%MIN_Z%", min_z,
                        "%MAX_Z%", max_z);
            }

            size += cat(dest, "media_service_files/GetProfile_footer.xml", 0);
        }

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile token does not exist");
        return -2;
    }
}

int media_create_profile()
{

    if (service_ctx.adv_fault_if_unknown == 1)
        send_action_failed_fault("media_service", -1);
    else
        send_fault("media_service", "Receiver", "ter:Action", "ter:MaxNVTProfiles", "Max profile number reached", "The maximum number of supported profiles supported by the device has been reached");

    return -1;
}

int media_get_video_encoder_configurations()
{
    char stmp_w_l[16], stmp_h_l[16];
    char stmp_w_h[16], stmp_h_h[16];
    char stmp_br_h[16], stmp_br_l[16];
    char stmp_fps_h[16], stmp_fps_l[16];

    if (service_ctx.profiles_num == 1) {
        snprintf(stmp_w_h, sizeof(stmp_w_h), "%d", service_ctx.profiles[0].width);
        snprintf(stmp_h_h, sizeof(stmp_h_h), "%d", service_ctx.profiles[0].height);
        snprintf(stmp_br_h, sizeof(stmp_br_h), "%d", service_ctx.profiles[0].bitrate > 0 ? service_ctx.profiles[0].bitrate : 5000);
        snprintf(stmp_fps_h, sizeof(stmp_fps_h), "%d", service_ctx.profiles[0].framerate > 0 ? service_ctx.profiles[0].framerate : 30);
        char enc_h[16];
        set_video_codec(enc_h, 16, service_ctx.profiles[0].type, 1);
        char *tmpl = "media_service_files/GetVideoEncoderConfigurations_high.xml";
        long size = cat(NULL, tmpl, 14,
                "%H264PROFILE%", service_ctx.h264_profile,
                "%PROFILE0%", service_ctx.profiles[0].name,
                "%WIDTH_HIGH%", stmp_w_h,
                "%HEIGHT_HIGH%", stmp_h_h,
                "%BITRATE%", stmp_br_h,
                "%FRAMERATE%", stmp_fps_h,
                "%ENCODING%", enc_h);

        output_http_headers(size);

        return cat("stdout", tmpl, 14,
                "%H264PROFILE%", service_ctx.h264_profile,
                "%PROFILE0%", service_ctx.profiles[0].name,
                "%WIDTH_HIGH%", stmp_w_h,
                "%HEIGHT_HIGH%", stmp_h_h,
                "%BITRATE%", stmp_br_h,
                "%FRAMERATE%", stmp_fps_h,
                "%ENCODING%", enc_h);

    } else if (service_ctx.profiles_num == 2) {
        snprintf(stmp_w_h, sizeof(stmp_w_h), "%d", service_ctx.profiles[0].width);
        snprintf(stmp_h_h, sizeof(stmp_h_h), "%d", service_ctx.profiles[0].height);
        snprintf(stmp_w_l, sizeof(stmp_w_l), "%d", service_ctx.profiles[1].width);
        snprintf(stmp_h_l, sizeof(stmp_h_l), "%d", service_ctx.profiles[1].height);
        snprintf(stmp_br_h, sizeof(stmp_br_h), "%d", service_ctx.profiles[0].bitrate > 0 ? service_ctx.profiles[0].bitrate : 5000);
        snprintf(stmp_br_l, sizeof(stmp_br_l), "%d", service_ctx.profiles[1].bitrate > 0 ? service_ctx.profiles[1].bitrate : 5000);
        snprintf(stmp_fps_h, sizeof(stmp_fps_h), "%d", service_ctx.profiles[0].framerate > 0 ? service_ctx.profiles[0].framerate : 30);
        snprintf(stmp_fps_l, sizeof(stmp_fps_l), "%d", service_ctx.profiles[1].framerate > 0 ? service_ctx.profiles[1].framerate : 30);
        char enc_h[16];
        char enc_l[16];
        set_video_codec(enc_h, 16, service_ctx.profiles[0].type, 1);
        set_video_codec(enc_l, 16, service_ctx.profiles[1].type, 1);
        char *tmpl = "media_service_files/GetVideoEncoderConfigurations_both.xml";
        long size = cat(NULL, tmpl, 26,
                    "%H264PROFILE_HIGH%", service_ctx.h264_profile,
                    "%PROFILE0%", service_ctx.profiles[0].name,
                    "%PROFILE1%", service_ctx.profiles[1].name,
                    "%WIDTH_HIGH%", stmp_w_h,
                    "%HEIGHT_HIGH%", stmp_h_h,
                    "%WIDTH_LOW%", stmp_w_l,
                    "%HEIGHT_LOW%", stmp_h_l,
                    "%BITRATE_HIGH%", stmp_br_h,
                    "%BITRATE_LOW%", stmp_br_l,
                    "%FRAMERATE_HIGH%", stmp_fps_h,
                    "%FRAMERATE_LOW%", stmp_fps_l,
                    "%ENCODING_HIGH%", enc_h,
                    "%ENCODING_LOW%", enc_l);

        output_http_headers(size);

        return cat("stdout", tmpl, 26,
                    "%H264PROFILE_HIGH%", service_ctx.h264_profile,
                    "%PROFILE0%", service_ctx.profiles[0].name,
                    "%PROFILE1%", service_ctx.profiles[1].name,
                    "%WIDTH_HIGH%", stmp_w_h,
                    "%HEIGHT_HIGH%", stmp_h_h,
                    "%WIDTH_LOW%", stmp_w_l,
                    "%HEIGHT_LOW%", stmp_h_l,
                    "%BITRATE_HIGH%", stmp_br_h,
                    "%BITRATE_LOW%", stmp_br_l,
                    "%FRAMERATE_HIGH%", stmp_fps_h,
                    "%FRAMERATE_LOW%", stmp_fps_l,
                    "%ENCODING_HIGH%", enc_h,
                    "%ENCODING_LOW%", enc_l);
    }
}

int media_get_video_encoder_configuration()
{
    char stmp_w_l[16], stmp_h_l[16];
    char stmp_w_h[16], stmp_h_h[16];
    char stmp_br[16];
    char stmp_fps[16];
    char vec_token[128];
    const char *configuration_token = get_element("ConfigurationToken", "Body");

    if (configuration_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -1;
    }

    snprintf(vec_token, sizeof(vec_token), "%s_VideoEncoderToken", service_ctx.profiles[0].name);
    if (strcasecmp(configuration_token, vec_token) == 0) {

        snprintf(stmp_w_h, sizeof(stmp_w_h), "%d", service_ctx.profiles[0].width);
        snprintf(stmp_h_h, sizeof(stmp_h_h), "%d", service_ctx.profiles[0].height);
        snprintf(stmp_br, sizeof(stmp_br), "%d", service_ctx.profiles[0].bitrate > 0 ? service_ctx.profiles[0].bitrate : 5000);
        snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[0].framerate > 0 ? service_ctx.profiles[0].framerate : 30);
        char enc0[16];
        set_video_codec(enc0, 16, service_ctx.profiles[0].type, 1);
        char *tmpl = "media_service_files/GetVideoEncoderConfiguration.xml";
        long size = cat(NULL, tmpl, 14,
                "%PROFILE%", service_ctx.profiles[0].name,
                "%WIDTH%", stmp_w_h,
                "%HEIGHT%", stmp_h_h,
                "%PROFILE_TYPE%", service_ctx.h264_profile,
                "%BITRATE%", stmp_br,
                "%FRAMERATE%", stmp_fps,
                "%ENCODING%", enc0);

        output_http_headers(size);

        return cat("stdout", tmpl, 14,
                "%PROFILE%", service_ctx.profiles[0].name,
                "%WIDTH%", stmp_w_h,
                "%HEIGHT%", stmp_h_h,
                "%PROFILE_TYPE%", service_ctx.h264_profile,
                "%BITRATE%", stmp_br,
                "%FRAMERATE%", stmp_fps,
                "%ENCODING%", enc0);

    }
    if (service_ctx.profiles_num == 2) {
        snprintf(vec_token, sizeof(vec_token), "%s_VideoEncoderToken", service_ctx.profiles[1].name);
        if (strcasecmp(configuration_token, vec_token) == 0) {

            snprintf(stmp_w_l, sizeof(stmp_w_l), "%d", service_ctx.profiles[1].width);
            snprintf(stmp_h_l, sizeof(stmp_h_l), "%d", service_ctx.profiles[1].height);
            snprintf(stmp_br, sizeof(stmp_br), "%d", service_ctx.profiles[1].bitrate > 0 ? service_ctx.profiles[1].bitrate : 5000);
            snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[1].framerate > 0 ? service_ctx.profiles[1].framerate : 30);
            char enc1[16];
            set_video_codec(enc1, 16, service_ctx.profiles[1].type, 1);
            char *tmpl = "media_service_files/GetVideoEncoderConfiguration.xml";
            long size = cat(NULL, tmpl, 14,
                    "%PROFILE%", service_ctx.profiles[1].name,
                    "%WIDTH%", stmp_w_l,
                    "%HEIGHT%", stmp_h_l,
                    "%PROFILE_TYPE%", "Main",
                    "%BITRATE%", stmp_br,
                    "%FRAMERATE%", stmp_fps,
                    "%ENCODING%", enc1);

            output_http_headers(size);

            return cat("stdout", tmpl, 14,
                    "%PROFILE%", service_ctx.profiles[1].name,
                    "%WIDTH%", stmp_w_l,
                    "%HEIGHT%", stmp_h_l,
                    "%PROFILE_TYPE%", "Main",
                    "%BITRATE%", stmp_br,
                    "%FRAMERATE%", stmp_fps,
                    "%ENCODING%", enc1);
        }
    }
    send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
    return -2;
}

int media_get_compatible_video_encoder_configurations()
{
    char stmp_w_l[16], stmp_h_l[16];
    char stmp_w_h[16], stmp_h_h[16];
    const char *profile_token = get_element("ProfileToken", "Body");

    if (profile_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }

    if (strcasecmp(service_ctx.profiles[0].name, profile_token) == 0) {

        snprintf(stmp_w_h, sizeof(stmp_w_h), "%d", service_ctx.profiles[0].width);
        snprintf(stmp_h_h, sizeof(stmp_h_h), "%d", service_ctx.profiles[0].height);
        char cenc0[16];
        set_video_codec(cenc0, 16, service_ctx.profiles[0].type, 1);
        char *tmpl = "media_service_files/GetCompatibleVideoEncoderConfigurations.xml";
        long size = cat(NULL, tmpl, 10,
                "%PROFILE%", profile_token,
                "%WIDTH%", stmp_w_h,
                "%HEIGHT%", stmp_h_h,
                "%PROFILE_TYPE%", service_ctx.h264_profile,
                "%ENCODING%", cenc0);

        output_http_headers(size);

        return cat("stdout", tmpl, 10,
                "%PROFILE%", profile_token,
                "%WIDTH%", stmp_w_h,
                "%HEIGHT%", stmp_h_h,
                "%PROFILE_TYPE%", service_ctx.h264_profile,
                "%ENCODING%", cenc0);

    } else if ((service_ctx.profiles_num == 2) &&
            (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0)) {

        snprintf(stmp_w_l, sizeof(stmp_w_l), "%d", service_ctx.profiles[1].width);
        snprintf(stmp_h_l, sizeof(stmp_h_l), "%d", service_ctx.profiles[1].height);
        char cenc1[16];
        set_video_codec(cenc1, 16, service_ctx.profiles[1].type, 1);
        char *tmpl = "media_service_files/GetCompatibleVideoEncoderConfigurations.xml";
        long size = cat(NULL, tmpl, 10,
                "%PROFILE%", profile_token,
                "%WIDTH%", stmp_w_l,
                "%HEIGHT%", stmp_h_l,
                "%PROFILE_TYPE%", "Main",
                "%ENCODING%", cenc1);

        output_http_headers(size);

        return cat("stdout", tmpl, 10,
                "%PROFILE%", profile_token,
                "%WIDTH%", stmp_w_l,
                "%HEIGHT%", stmp_h_l,
                "%PROFILE_TYPE%", "Main",
                "%ENCODING%", cenc1);
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -2;
    }
}

int media_get_video_encoder_configuration_options()
{
    char stmp_w[16], stmp_h[16], stmp_fps[16];
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    const char *profile_token = get_element("ProfileToken", "Body");
    char vec_token[128];
    int profile_idx = 0;

    if (configuration_token != NULL) {
        snprintf(vec_token, sizeof(vec_token), "%s_VideoEncoderToken",
                 service_ctx.profiles[0].name);
        if (strcasecmp(configuration_token, vec_token) == 0) {
            profile_idx = 0;
        } else if (service_ctx.profiles_num == 2) {
            snprintf(vec_token, sizeof(vec_token), "%s_VideoEncoderToken",
                     service_ctx.profiles[1].name);
            profile_idx = (strcasecmp(configuration_token, vec_token) == 0) ? 1 : 0;
        }
    } else if (profile_token != NULL) {
        if ((service_ctx.profiles_num == 2) &&
                (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0))
            profile_idx = 1;
    }

    if ((service_ctx.profiles_num > 0) && profile_idx == 0) {

        snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[0].width);
        snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[0].height);
        snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[0].framerate > 0 ? service_ctx.profiles[0].framerate : 30);
        long size = cat(NULL, "media_service_files/GetVideoEncoderConfigurationOptions.xml", 8,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h,
                "%FRAMERATE%", stmp_fps,
                "%PROFILE%", service_ctx.h264_profile);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetVideoEncoderConfigurationOptions.xml", 8,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h,
                "%FRAMERATE%", stmp_fps,
                "%PROFILE%", service_ctx.h264_profile);

    } else if ((service_ctx.profiles_num == 2) && profile_idx == 1) {

        snprintf(stmp_w, sizeof(stmp_w), "%d", service_ctx.profiles[1].width);
        snprintf(stmp_h, sizeof(stmp_h), "%d", service_ctx.profiles[1].height);
        snprintf(stmp_fps, sizeof(stmp_fps), "%d", service_ctx.profiles[1].framerate > 0 ? service_ctx.profiles[1].framerate : 30);
        long size = cat(NULL, "media_service_files/GetVideoEncoderConfigurationOptions.xml", 8,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h,
                "%FRAMERATE%", stmp_fps,
                "%PROFILE%", "Main");

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetVideoEncoderConfigurationOptions.xml", 8,
                "%WIDTH%", stmp_w,
                "%HEIGHT%", stmp_h,
                "%FRAMERATE%", stmp_fps,
                "%PROFILE%", "Main");

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }
}

int media_get_guaranteed_number_of_video_encoder_instances()
{
    char stmp[8];
    const char *configuration_token = get_element("ConfigurationToken", "Body");

    if ((service_ctx.profiles_num >= 0) && (service_ctx.profiles_num <= 2)) {
        snprintf(stmp, sizeof(stmp), "%d", service_ctx.profiles_num);
    } else {
        send_action_failed_fault("media_service", -1);
        return -1;
    }

    if ((configuration_token != NULL) && (strncasecmp("VideoSourceConfigToken", configuration_token, 22) == 0)) {

        long size = cat(NULL, "media_service_files/GetGuaranteedNumberOfVideoEncoderInstances.xml", 4,
                "%TOTAL_NUMBER%", stmp,
                "%NUMBER_H264%", stmp);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetGuaranteedNumberOfVideoEncoderInstances.xml", 4,
                "%TOTAL_NUMBER%", stmp,
                "%NUMBER_H264%", stmp);

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -2;
    }
}

int media_get_snapshot_uri()
{
    char *s;
    char line[MAX_LEN];
    const char *profile_token = get_element("ProfileToken", "Body");

    memset(line, '\0', sizeof(line));

    if (profile_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }

    if (strcasecmp(service_ctx.profiles[0].name, profile_token) == 0) {

        if (service_ctx.profiles[0].snapurl == NULL) {
            send_fault("media_service", "Receiver", "ter:Action", "ter:IncompleteConfiguration", "Incomplete configuration", "The specified media profile does not contain either a reference to a video encoder configuration or a reference to a video source configuration");
            return -2;
        }

        if (snprintf(line, sizeof(line), service_ctx.profiles[0].snapurl, service_ctx.address_url) < 0) {
            snprintf(line, sizeof(line), "%s", service_ctx.profiles[0].snapurl);
        }
        // Escape html chars
        html_escape(line, MAX_LEN);

        long size = cat(NULL, "media_service_files/GetSnapshotUri.xml", 2,
                    "%URI%", line);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetSnapshotUri.xml", 2,
                    "%URI%", line);

    } else if ((service_ctx.profiles_num == 2) &&
            (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0)) {

        if (service_ctx.profiles[1].snapurl == NULL) {
            send_fault("media_service", "Receiver", "ter:Action", "ter:IncompleteConfiguration", "Incomplete configuration", "The specified media profile does not contain either a reference to a video encoder configuration or a reference to a video source configuration");
            return -3;
        }

        if (snprintf(line, sizeof(line), service_ctx.profiles[1].snapurl, service_ctx.address_url) < 0) {
            snprintf(line, sizeof(line), "%s", service_ctx.profiles[1].snapurl);
        }
        // Escape html chars
        html_escape(line, MAX_LEN);

        long size = cat(NULL, "media_service_files/GetSnapshotUri.xml", 2,
                    "%URI%", line);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetSnapshotUri.xml", 2,
                    "%URI%", line);

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -4;
    }
}

int media_get_stream_uri()
{
    char *s;
    char line[MAX_LEN];
    const char *profile_token = get_element("ProfileToken", "Body");

    memset(line, '\0', sizeof(line));

    if (profile_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }

    if (strcasecmp(service_ctx.profiles[0].name, profile_token) == 0) {

        if (service_ctx.profiles[0].url == NULL) {
            send_fault("media_service", "Receiver", "ter:Action", "ter:IncompleteConfiguration", "Incomplete configuration", "The specified media profile does contain either unused sources or encoder configurations without a corresponding source");
            return -2;
        }

        if (snprintf(line, sizeof(line), service_ctx.profiles[0].url, service_ctx.address_url) < 0) {
            snprintf(line, sizeof(line), "%s", service_ctx.profiles[0].url);
        }
        // Escape html chars
        html_escape(line, MAX_LEN);

        long size = cat(NULL, "media_service_files/GetStreamUri.xml", 2,
                    "%URI%", line);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetStreamUri.xml", 2,
                    "%URI%", line);

    } else if ((service_ctx.profiles_num == 2) &&
            (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0)) {

        if (service_ctx.profiles[1].url == NULL) {
            send_fault("media_service", "Receiver", "ter:Action", "ter:IncompleteConfiguration", "Incomplete configuration", "The specified media profile does contain either unused sources or encoder configurations without a corresponding source");
            return -3;
        }

        if (snprintf(line, sizeof(line), service_ctx.profiles[1].url, service_ctx.address_url) < 0) {
            snprintf(line, sizeof(line), "%s", service_ctx.profiles[1].url);
        }
        // Escape html chars
        html_escape(line, MAX_LEN);

        long size = cat(NULL, "media_service_files/GetStreamUri.xml", 2,
                    "%URI%", line);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetStreamUri.xml", 2,
                    "%URI%", line);

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -4;
    }
}

int media_get_audio_sources()
{
    if ((service_ctx.profiles[0].audio_encoder != AUDIO_NONE) ||
            ((service_ctx.profiles_num == 2) && (service_ctx.profiles[1].audio_encoder != AUDIO_NONE))) {
        long size = cat(NULL, "media_service_files/GetAudioSources.xml", 0);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioSources.xml", 0);
    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
        return -1;
    }
}

int media_get_audio_source_configurations()
{
    char s_profiles_num[2];
    int profiles_num;

    profiles_num = service_ctx.profiles_num;

    if (profiles_num == 1) {
        if (service_ctx.profiles[0].audio_encoder == AUDIO_NONE) {
            profiles_num--;
        }
    } else if (profiles_num == 2) {
        if (service_ctx.profiles[0].audio_encoder == AUDIO_NONE) {
            profiles_num--;
        }
        if (service_ctx.profiles[1].audio_encoder == AUDIO_NONE) {
            profiles_num--;
        }
    }

    snprintf(s_profiles_num, sizeof(s_profiles_num), "%d", service_ctx.profiles_num);

    if (profiles_num > 0) {
        long size = cat(NULL, "media_service_files/GetAudioSourceConfigurations.xml", 2,
                "%PROFILES_NUM%", s_profiles_num);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioSourceConfigurations.xml", 2,
                "%PROFILES_NUM%", s_profiles_num);
    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
        return -1;
    }
}

int media_get_audio_source_configuration()
{
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    char s_profiles_num[2];
    int profiles_num;

    if (configuration_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -1;
    }

    if (strncasecmp("AudioSourceConfigToken", configuration_token, 22) == 0) {

        profiles_num = service_ctx.profiles_num;

        if (profiles_num == 1) {
            if (service_ctx.profiles[0].audio_encoder == AUDIO_NONE) {
                profiles_num--;
            }
        } else if (profiles_num == 2) {
            if (service_ctx.profiles[0].audio_encoder == AUDIO_NONE) {
                profiles_num--;
            }
            if (service_ctx.profiles[1].audio_encoder == AUDIO_NONE) {
                profiles_num--;
            }
        }

        snprintf(s_profiles_num, sizeof(s_profiles_num), "%d", service_ctx.profiles_num);

        if (profiles_num > 0) {
            long size = cat(NULL, "media_service_files/GetAudioSourceConfiguration.xml", 2,
                    "%PROFILES_NUM%", s_profiles_num);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioSourceConfiguration.xml", 2,
                    "%PROFILES_NUM%", s_profiles_num);
        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -2;
        }
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -3;
    }
}

int media_get_audio_source_configuration_options()
{
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    const char *profile_token = get_element("ProfileToken", "Body");
    const char *token;

    if (profile_token != NULL) {
        token = profile_token;
    } else if (configuration_token != NULL) {
        token = configuration_token;
    } else {
        token = service_ctx.profiles[0].name;
    }

    if ((service_ctx.profiles[0].audio_encoder == AUDIO_NONE) &&
            ((service_ctx.profiles_num < 2) || (service_ctx.profiles[1].audio_encoder == AUDIO_NONE))) {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
        return -1;
    }

    if ((profile_token == NULL) && (configuration_token == NULL)) {
        long size = cat(NULL, "media_service_files/GetAudioSourceConfigurationOptions.xml", 0);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioSourceConfigurationOptions.xml", 0);
    }
    if ((strcasecmp(service_ctx.profiles[0].name, token) == 0) ||
            ((service_ctx.profiles_num == 2) && (strcasecmp(service_ctx.profiles[1].name, token) == 0)) ||
            (strcasecmp("AudioSourceConfigToken", token) == 0)) {

        long size = cat(NULL, "media_service_files/GetAudioSourceConfigurationOptions.xml", 0);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioSourceConfigurationOptions.xml", 0);

    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -2;
    }
}

int media_get_audio_encoder_configuration()
{
    char audio_encoder[16];
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    char aec_token[128];
    const char *matched_name = NULL;

    if (configuration_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -1;
    }

    snprintf(aec_token, sizeof(aec_token), "%s_AudioEncoderToken", service_ctx.profiles[0].name);
    if (strcasecmp(configuration_token, aec_token) == 0) {
        if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {
            set_audio_codec(audio_encoder, 16, service_ctx.profiles[0].audio_encoder, 1);
            matched_name = service_ctx.profiles[0].name;
        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -2;
        }
    } else if (service_ctx.profiles_num == 2) {
        snprintf(aec_token, sizeof(aec_token), "%s_AudioEncoderToken", service_ctx.profiles[1].name);
        if (strcasecmp(configuration_token, aec_token) == 0) {
            if (service_ctx.profiles[1].audio_encoder != AUDIO_NONE) {
                set_audio_codec(audio_encoder, 16, service_ctx.profiles[1].audio_encoder, 1);
                matched_name = service_ctx.profiles[1].name;
            } else {
                send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
                return -3;
            }
        } else {
            send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
            return -4;
        }
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -4;
    }

    long size = cat(NULL, "media_service_files/GetAudioEncoderConfiguration.xml", 4,
            "%PROFILE%", matched_name,
            "%AUDIO_ENCODING%", audio_encoder);

    output_http_headers(size);

    return cat("stdout", "media_service_files/GetAudioEncoderConfiguration.xml", 4,
            "%PROFILE%", matched_name,
            "%AUDIO_ENCODING%", audio_encoder);
}

int media_get_audio_encoder_configurations()
{
    char audio_encoder_high[16];
    char audio_encoder_low[16];

    if ((service_ctx.profiles[0].audio_encoder == AUDIO_NONE) &&
            ((service_ctx.profiles_num < 2) || (service_ctx.profiles[1].audio_encoder == AUDIO_NONE))) {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
        return -1;
    }

    if (service_ctx.profiles_num == 1) {
        if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {
            set_audio_codec(audio_encoder_high, 16, service_ctx.profiles[0].audio_encoder, 1);
            long size = cat(NULL, "media_service_files/GetAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", service_ctx.profiles[0].name,
                    "%AUDIO_ENCODING%", audio_encoder_high);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", service_ctx.profiles[0].name,
                    "%AUDIO_ENCODING%", audio_encoder_high);

        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -2;
        }

    } else if (service_ctx.profiles_num == 2) {
        if ((service_ctx.profiles[0].audio_encoder != AUDIO_NONE) && (service_ctx.profiles[1].audio_encoder != AUDIO_NONE)) {

            set_audio_codec(audio_encoder_high, 16, service_ctx.profiles[0].audio_encoder, 1);
            set_audio_codec(audio_encoder_low, 16, service_ctx.profiles[1].audio_encoder, 1);

            long size = cat(NULL, "media_service_files/GetAudioEncoderConfigurations_both.xml", 8,
                    "%PROFILE0%", service_ctx.profiles[0].name,
                    "%PROFILE1%", service_ctx.profiles[1].name,
                    "%AUDIO_ENCODING_HIGH%", audio_encoder_high,
                    "%AUDIO_ENCODING_LOW%", audio_encoder_low);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioEncoderConfigurations_both.xml", 8,
                    "%PROFILE0%", service_ctx.profiles[0].name,
                    "%PROFILE1%", service_ctx.profiles[1].name,
                    "%AUDIO_ENCODING_HIGH%", audio_encoder_high,
                    "%AUDIO_ENCODING_LOW%", audio_encoder_low);

        } else if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {
            set_audio_codec(audio_encoder_high, 16, service_ctx.profiles[0].audio_encoder, 1);

            long size = cat(NULL, "media_service_files/GetAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", service_ctx.profiles[0].name,
                    "%AUDIO_ENCODING%", audio_encoder_high);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", service_ctx.profiles[0].name,
                    "%AUDIO_ENCODING%", audio_encoder_high);

        } else if (service_ctx.profiles[1].audio_encoder != AUDIO_NONE) {
            set_audio_codec(audio_encoder_low, 16, service_ctx.profiles[1].audio_encoder, 1);

            long size = cat(NULL, "media_service_files/GetAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", service_ctx.profiles[1].name,
                    "%AUDIO_ENCODING%", audio_encoder_low);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", service_ctx.profiles[1].name,
                    "%AUDIO_ENCODING%", audio_encoder_low);

        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -3;
        }
    }
}

int media_get_audio_encoder_configuration_options()
{
    char audio_encoder[16];
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    const char *profile_token = get_element("ProfileToken", "Body");
    char aec_token[128];
    char bitrate[4], samplerate[4];
    int profile_idx = 0;

    if (configuration_token != NULL) {
        snprintf(aec_token, sizeof(aec_token), "%s_AudioEncoderToken",
                 service_ctx.profiles[0].name);
        if (strcasecmp(configuration_token, aec_token) == 0) {
            profile_idx = 0;
        } else if (service_ctx.profiles_num == 2) {
            snprintf(aec_token, sizeof(aec_token), "%s_AudioEncoderToken",
                     service_ctx.profiles[1].name);
            profile_idx = (strcasecmp(configuration_token, aec_token) == 0) ? 1 : 0;
        }
    } else if (profile_token != NULL) {
        if ((service_ctx.profiles_num == 2) &&
                (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0))
            profile_idx = 1;
    } else {
        if ((service_ctx.profiles_num > 0) && (service_ctx.profiles[0].audio_encoder != AUDIO_NONE))
            profile_idx = 0;
        else if ((service_ctx.profiles_num == 2) && (service_ctx.profiles[1].audio_encoder != AUDIO_NONE))
            profile_idx = 1;
        else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -1;
        }
    }

    if ((service_ctx.profiles_num > 0) && (profile_idx == 0)) {
        if ((service_ctx.profiles[0].audio_encoder != AUDIO_NONE) && (service_ctx.profiles[0].audio_encoder != G726)) {
            set_audio_codec(audio_encoder, 16, service_ctx.profiles[0].audio_encoder, 1);
            if (service_ctx.profiles[0].audio_encoder == G711) {
                snprintf(bitrate, sizeof(bitrate), "%d", 64);
                snprintf(samplerate, sizeof(samplerate), "%d", 8);
            } else if (service_ctx.profiles[0].audio_encoder == AAC) {
                snprintf(bitrate, sizeof(bitrate), "%d", 50);
                snprintf(samplerate, sizeof(samplerate), "%d", 16);
            }
        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -2;
        }
    } else if ((service_ctx.profiles_num == 2) && (profile_idx == 1)) {
        if ((service_ctx.profiles[1].audio_encoder != AUDIO_NONE) && (service_ctx.profiles[1].audio_encoder != G726)) {
            set_audio_codec(audio_encoder, 16, service_ctx.profiles[1].audio_encoder, 1);
            if (service_ctx.profiles[1].audio_encoder == G711) {
                snprintf(bitrate, sizeof(bitrate), "%d", 64);
                snprintf(samplerate, sizeof(samplerate), "%d", 8);
            } else if (service_ctx.profiles[1].audio_encoder == AAC) {
                snprintf(bitrate, sizeof(bitrate), "%d", 50);
                snprintf(samplerate, sizeof(samplerate), "%d", 16);
            }
        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -3;
        }
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -4;
    }

    long size = cat(NULL, "media_service_files/GetAudioEncoderConfigurationOptions.xml", 6,
            "%AUDIO_ENCODING%", audio_encoder,
            "%BITRATE%", bitrate,
            "%SAMPLERATE%", samplerate);

    output_http_headers(size);

    return cat("stdout", "media_service_files/GetAudioEncoderConfigurationOptions.xml", 6,
            "%AUDIO_ENCODING%", audio_encoder,
            "%BITRATE%", bitrate,
            "%SAMPLERATE%", samplerate);
}

int media_get_audio_decoder_configuration()
{
    const char *configuration_token = get_element("ConfigurationToken", "Body");

    if (configuration_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -1;
    }

    char adc_token[128];
    const char *matched_name = NULL;

    snprintf(adc_token, sizeof(adc_token), "%s_AudioDecoderToken", service_ctx.profiles[0].name);
    if (strcasecmp(configuration_token, adc_token) == 0) {
        if (service_ctx.profiles[0].audio_decoder != AUDIO_NONE)
            matched_name = service_ctx.profiles[0].name;
        else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioDecodingNotSupported", "AudioDecodingNotSupported", "Audio or Audio decoding is not supported by the device");
            return -2;
        }
    } else if (service_ctx.profiles_num == 2) {
        snprintf(adc_token, sizeof(adc_token), "%s_AudioDecoderToken", service_ctx.profiles[1].name);
        if (strcasecmp(configuration_token, adc_token) == 0) {
            if (service_ctx.profiles[1].audio_decoder != AUDIO_NONE)
                matched_name = service_ctx.profiles[1].name;
            else {
                send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioDecodingNotSupported", "AudioDecodingNotSupported", "Audio or Audio decoding is not supported by the device");
                return -3;
            }
        } else {
            send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
            return -4;
        }
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The requested configuration indicated does not exist");
        return -4;
    }

    long size = cat(NULL, "media_service_files/GetAudioDecoderConfiguration.xml", 2,
            "%PROFILE%", matched_name);

    output_http_headers(size);

    return cat("stdout", "media_service_files/GetAudioDecoderConfiguration.xml", 2,
            "%PROFILE%", matched_name);
}

int media_get_audio_decoder_configurations()
{
    if (service_ctx.profiles_num == 1) {
        if (service_ctx.profiles[0].audio_decoder != AUDIO_NONE) {
            long size = cat(NULL, "media_service_files/GetAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", service_ctx.profiles[0].name);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", service_ctx.profiles[0].name);
        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioDecodingNotSupported", "AudioDecodingNotSupported", "Audio or Audio decoding is not supported by the device");
            return -1;
        }
    } else if (service_ctx.profiles_num == 2) {
        if ((service_ctx.profiles[0].audio_decoder != AUDIO_NONE) && (service_ctx.profiles[1].audio_decoder != AUDIO_NONE)) {
            long size = cat(NULL, "media_service_files/GetAudioDecoderConfigurations_both.xml", 4,
                    "%PROFILE0%", service_ctx.profiles[0].name,
                    "%PROFILE1%", service_ctx.profiles[1].name);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioDecoderConfigurations_both.xml", 4,
                    "%PROFILE0%", service_ctx.profiles[0].name,
                    "%PROFILE1%", service_ctx.profiles[1].name);

        } else if (service_ctx.profiles[0].audio_decoder != AUDIO_NONE) {
            long size = cat(NULL, "media_service_files/GetAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", service_ctx.profiles[0].name);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", service_ctx.profiles[0].name);

        } else if (service_ctx.profiles[1].audio_decoder != AUDIO_NONE) {
            long size = cat(NULL, "media_service_files/GetAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", service_ctx.profiles[1].name);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", service_ctx.profiles[1].name);

        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioDecodingNotSupported", "AudioDecodingNotSupported", "Audio or Audio decoding is not supported by the device");
            return -2;
        }
    }
}

int media_get_audio_decoder_configuration_options()
{
    int decoder_type;
    const char *configuration_token = get_element("ConfigurationToken", "Body");
    const char *profile_token = get_element("ProfileToken", "Body");
    char adc_token[128];
    char audio_decoder[16];
    char bitrate[4], samplerate[4];
    int profile_idx = 0;

    if (configuration_token != NULL) {
        snprintf(adc_token, sizeof(adc_token), "%s_AudioDecoderToken",
                 service_ctx.profiles[0].name);
        if (strcasecmp(configuration_token, adc_token) == 0) {
            profile_idx = 0;
        } else if (service_ctx.profiles_num == 2) {
            snprintf(adc_token, sizeof(adc_token), "%s_AudioDecoderToken",
                     service_ctx.profiles[1].name);
            profile_idx = (strcasecmp(configuration_token, adc_token) == 0) ? 1 : 0;
        }
    } else if (profile_token != NULL) {
        if ((service_ctx.profiles_num == 2) &&
                (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0))
            profile_idx = 1;
    }

    decoder_type = service_ctx.profiles[profile_idx].audio_decoder;

    // G726 is not suppoerted
    if ((decoder_type != AUDIO_NONE) && (decoder_type != G726)) {

        set_audio_codec(audio_decoder, 16, decoder_type, 1);
        if (decoder_type == G711) {
            snprintf(bitrate, sizeof(bitrate), "%d", 64);
            snprintf(samplerate, sizeof(samplerate), "%d", 8);
        } else if (decoder_type == AAC) {
            snprintf(bitrate, sizeof(bitrate), "%d", 50);
            snprintf(samplerate, sizeof(samplerate), "%d", 16);
        }

        long size = cat(NULL, "media_service_files/GetAudioDecoderConfigurationOptions.xml", 6,
                "%AUDIO_DECODING%", audio_decoder,
                "%BITRATE%", bitrate,
                "%SAMPLERATE%", samplerate);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioDecoderConfigurationOptions.xml", 6,
                "%AUDIO_DECODING%", audio_decoder,
                "%BITRATE%", bitrate,
                "%SAMPLERATE%", samplerate);

    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioDecodingNotSupported", "AudioDecodingNotSupported", "Audio or Audio decoding is not supported by the device");
        return -1;
    }
}

int media_get_audio_outputs()
{
    if ((service_ctx.profiles[0].audio_decoder != AUDIO_NONE) ||
            ((service_ctx.profiles_num == 2) && (service_ctx.profiles[1].audio_decoder != AUDIO_NONE))) {

        long size = cat(NULL, "media_service_files/GetAudioOutputs.xml", 0);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioOutputs.xml", 0);

    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioOutputNotSupported", "AudioOutputNotSupported", "Audio or Audio Outputs are not supported by the device");
        return -1;
    }
}

int media_get_audio_output_configuration()
{
    char profiles_num[2];

    if ((service_ctx.profiles[0].audio_decoder != AUDIO_NONE) ||
            ((service_ctx.profiles_num == 2) && (service_ctx.profiles[1].audio_decoder != AUDIO_NONE))) {

        snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);

        long size = cat(NULL, "media_service_files/GetAudioOutputConfiguration.xml", 2,
                "%PROFILES_NUM%", profiles_num);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioOutputConfiguration.xml", 2,
                "%PROFILES_NUM%", profiles_num);
    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioOutputNotSupported", "AudioOutputNotSupported", "Audio or Audio Outputs are not supported by the device");
        return -1;
    }
}

int media_get_audio_output_configurations()
{
    char profiles_num[2];

    if ((service_ctx.profiles[0].audio_decoder != AUDIO_NONE) ||
            ((service_ctx.profiles_num == 2) && (service_ctx.profiles[1].audio_decoder != AUDIO_NONE))) {

        snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);

        long size = cat(NULL, "media_service_files/GetAudioOutputConfigurations.xml", 2,
                "%PROFILES_NUM%", profiles_num);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioOutputConfigurations.xml", 2,
                "%PROFILES_NUM%", profiles_num);
    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioOutputNotSupported", "AudioOutputNotSupported", "Audio or Audio Outputs are not supported by the device");
        return -1;
    }
}

int media_get_audio_output_configuration_options()
{
    if ((service_ctx.profiles[0].audio_decoder != AUDIO_NONE) ||
            ((service_ctx.profiles_num == 2) && (service_ctx.profiles[1].audio_decoder != AUDIO_NONE))) {

        long size = cat(NULL, "media_service_files/GetAudioOutputConfigurationOptions.xml", 0);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetAudioOutputConfigurationOptions.xml", 0);

    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioOutputNotSupported", "AudioOutputNotSupported", "Audio or Audio Outputs are not supported by the device");
        return -1;
    }
}

int media_get_compatible_audio_source_configurations()
{
    const char *profile_token = get_element("ProfileToken", "Body");
    char profiles_num[2];

    if (profile_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }

    if (((strcasecmp(service_ctx.profiles[0].name, profile_token) == 0) && (service_ctx.profiles[0].audio_encoder != AUDIO_NONE)) ||
            (( service_ctx.profiles_num == 2) &&
            (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0) && (service_ctx.profiles[1].audio_encoder != AUDIO_NONE))) {

        snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);

        long size = cat(NULL, "media_service_files/GetCompatibleAudioSourceConfigurations.xml", 2,
                "%PROFILES_NUM%", profiles_num);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetCompatibleAudioSourceConfigurations.xml", 2,
                "%PROFILES_NUM%", profiles_num);

    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
        return -2;
    }
}

int media_get_compatible_audio_encoder_configurations()
{
    char audio_encoder[16];
    const char *profile_token = get_element("ProfileToken", "Body");

    if (profile_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }

    if (strcasecmp(service_ctx.profiles[0].name, profile_token) == 0) {

        if (service_ctx.profiles[0].audio_encoder != AUDIO_NONE) {

            set_audio_codec(audio_encoder, 16, service_ctx.profiles[0].audio_encoder, 1);
            long size = cat(NULL, "media_service_files/GetCompatibleAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", profile_token,
                    "%AUDIO_ENCODING%", audio_encoder);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetCompatibleAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", profile_token,
                    "%AUDIO_ENCODING%", audio_encoder);

        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -2;
        }

    } else if ((service_ctx.profiles_num == 2) &&
                (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0)) {

        if (service_ctx.profiles[1].audio_encoder != AUDIO_NONE) {

            set_audio_codec(audio_encoder, 16, service_ctx.profiles[1].audio_encoder, 1);
            long size = cat(NULL, "media_service_files/GetCompatibleAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", profile_token,
                    "%AUDIO_ENCODING%", audio_encoder);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetCompatibleAudioEncoderConfigurations.xml", 4,
                    "%PROFILE%", profile_token,
                    "%AUDIO_ENCODING%", audio_encoder);

        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioNotSupported", "AudioNotSupported", "The device does not support audio");
            return -3;
        }

    } else {

        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -4;
    }
}

int media_get_compatible_audio_decoder_configurations()
{
    const char *profile_token = get_element("ProfileToken", "Body");

    if (profile_token == NULL) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }

    if (strcasecmp(service_ctx.profiles[0].name, profile_token) == 0) {

        if (service_ctx.profiles[0].audio_decoder != AUDIO_NONE) {
            long size = cat(NULL, "media_service_files/GetCompatibleAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", profile_token);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetCompatibleAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", profile_token);
        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioDecodingNotSupported", "AudioDecodingNotSupported", "Audio or Audio decoding is not supported by the device");
            return -2;
        }
    } else if ((service_ctx.profiles_num == 2) &&
            (strcasecmp(service_ctx.profiles[1].name, profile_token) == 0)) {

        if (service_ctx.profiles[1].audio_decoder != AUDIO_NONE) {
            long size = cat(NULL, "media_service_files/GetCompatibleAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", profile_token);

            output_http_headers(size);

            return cat("stdout", "media_service_files/GetCompatibleAudioDecoderConfigurations.xml", 2,
                    "%PROFILE%", profile_token);
        } else {
            send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioDecodingNotSupported", "AudioDecodingNotSupported", "Audio or Audio decoding is not supported by the device");
            return -3;
        }
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -4;
    }
}

int media_get_compatible_audio_output_configurations()
{
    // Ignore the requested token
    char profiles_num[2];

    snprintf(profiles_num, sizeof(profiles_num), "%d", service_ctx.profiles_num);

    if ((service_ctx.profiles[0].audio_decoder  != AUDIO_NONE) ||
            ((service_ctx.profiles_num == 2) && (service_ctx.profiles[1].audio_decoder  != AUDIO_NONE))) {

        long size = cat(NULL, "media_service_files/GetCompatibleAudioOutputConfigurations.xml", 2,
                "%PROFILES_NUM%", profiles_num);

        output_http_headers(size);

        return cat("stdout", "media_service_files/GetCompatibleAudioOutputConfigurations.xml", 2,
                "%PROFILES_NUM%", profiles_num);

    } else {
        send_fault("media_service", "Receiver", "ter:ActionNotSupported", "ter:AudioOutputNotSupported", "AudioOutputNotSupported", "Audio or Audio Outputs are not supported by the device");
        return -1;
    }
}

int media_set_video_source_configuration()
{
    const char *token = NULL;
    ezxml_t node;

    node = get_element_ptr(NULL, "Configuration", "Body");
    if (node != NULL) {
        token = get_attribute(node, "token");
    }

    if ((node == NULL) || (token == NULL)) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The configuration does not exist");
        return -1;
    }

    if (strcasecmp("VideoSourceConfigToken", token) == 0) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:ConfigModify", "Config modify", "The configuration parameters are not possible to set");
        return -2;
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The configuration does not exist");
        return -3;
    }
}

int media_set_audio_source_configuration()
{
    const char *token = NULL;
    ezxml_t node;

    node = get_element_ptr(NULL, "Configuration", "Body");
    if (node != NULL) {
        token = get_attribute(node, "token");
    }

    if ((node == NULL) || (token == NULL)) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The configuration does not exist");
        return -1;
    }

    if (strcasecmp("AudioSourceConfigToken", token) == 0) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:ConfigModify", "Config modify", "The configuration parameters are not possible to set");
        return -2;
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The configuration does not exist");
        return -3;
    }
}

int media_set_video_encoder_configuration()
{
    send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:ConfigModify", "Config modify", "The configuration parameters are not possible to set");
    return -1;
}

int media_set_audio_encoder_configuration()
{
    send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:ConfigModify", "Config modify", "The configuration parameters are not possible to set");
    return -1;
}

int media_set_audio_output_configuration()
{
    const char *token = NULL;
    ezxml_t node;

    node = get_element_ptr(NULL, "Configuration", "Body");
    if (node != NULL) {
        token = get_attribute(node, "token");
    }

    if ((node == NULL) || (token == NULL)) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The configuration does not exist");
        return -1;
    }

    if (strcasecmp("AudioOutputConfigToken", token) == 0) {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:ConfigModify", "Config modify", "The configuration parameters are not possible to set");
        return -2;
    } else {
        send_fault("media_service", "Sender", "ter:InvalidArgVal", "ter:NoConfig", "No config", "The configuration does not exist");
        return -3;
    }
}

/*
 * SetSynchronizationPoint for Media and Media2: run sync_point_command with the
 * profile name in ONVIF_PROFILE_TOKEN (never on the command line). Without a
 * command the request is only acknowledged.
 */
int set_synchronization_point(char *service, char *ns)
{
    const char *token = get_element("ProfileToken", "Body");
    int i;

    for (i = 0; (token != NULL) && (i < service_ctx.profiles_num); i++) {
        if ((service_ctx.profiles[i].name != NULL) &&
                (strcasecmp(service_ctx.profiles[i].name, token) == 0))
            break;
    }
    if ((token == NULL) || (i == service_ctx.profiles_num)) {
        send_fault(service, "Sender", "ter:InvalidArgVal", "ter:NoProfile", "No profile", "The requested profile does not exist");
        return -1;
    }

    if ((service_ctx.sync_point_command != NULL) && (service_ctx.sync_point_command[0] != '\0')) {
        setenv("ONVIF_PROFILE_TOKEN", service_ctx.profiles[i].name, 1);
        if (run_command(service_ctx.sync_point_command) != 0) {
            send_action_failed_fault(service, -2);
            return -2;
        }
    }

    return send_empty_response(ns, "SetSynchronizationPoint");
}

int media_set_synchronization_point()
{
    return set_synchronization_point("media_service", "trt");
}

int media_unsupported(const char *method)
{
    /* An unimplemented action must return a SOAP fault, not an empty 200
     * response (ONVIF: env:Receiver / ter:ActionNotSupported). */
    (void) method;
    return send_action_not_supported_fault("media_service");
}
