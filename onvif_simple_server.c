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

#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <getopt.h>
#include <errno.h>
#include <limits.h>
#include <libgen.h>

#include "onvif_simple_server.h"
#include "device_service.h"
#include "media_service.h"
#include "media2_service.h"
#include "ptz_service.h"
#include "events_service.h"
#include "deviceio_service.h"
#include "imaging_service.h"
#include "analytics_service.h"
#include "fault.h"
#include "ezxml_wrapper.h"
#include "conf.h"
#include "utils.h"
#include "log.h"

#define DEFAULT_CONF_FILE "/etc/onvif_simple_server.conf"
#define DEFAULT_JSON_CONF_FILE "/etc/onvif_simple_server.json"
#define DEFAULT_LOG_FILE "/var/log/onvif_simple_server.log"
#define DEBUG_FILE "/tmp/onvif_simple_server.debug"

#define ROTATION_LOG_LENGTH 3

service_context_t service_ctx;

FILE *fLog;
int debug = 5;

void dump_env()
{
    log_debug("Dump environment variables");
    log_debug("AUTH_TYPE: %s", getenv("AUTH_TYPE"));
    log_debug("CONTENT_LENGTH: %s", getenv("CONTENT_LENGTH"));
    log_debug("CONTENT_TYPE: %s", getenv("CONTENT_TYPE"));
    log_debug("DOCUMENT_ROOT: %s", getenv("DOCUMENT_ROOT"));
    log_debug("GATEWAY_INTERFACE: %s", getenv("GATEWAY_INTERFACE"));
    log_debug("HTTP_ACCEPT: %s", getenv("HTTP_ACCEPT"));
    log_debug("HTTP_COOKIE: %s", getenv("HTTP_COOKIE"));
    log_debug("HTTP_FROM: %s", getenv("HTTP_FROM"));
    log_debug("HTTP_REFERER: %s", getenv("HTTP_REFERER"));
    log_debug("HTTP_USER_AGENT: %s", getenv("HTTP_USER_AGENT"));
    log_debug("PATH_INFO: %s", getenv("PATH_INFO"));
    log_debug("PATH_TRANSLATED: %s", getenv("PATH_TRANSLATED"));
    log_debug("QUERY_STRING: %s", getenv("QUERY_STRING"));
    log_debug("REMOTE_ADDR: %s", getenv("REMOTE_ADDR"));
    log_debug("REMOTE_HOST: %s", getenv("REMOTE_HOST"));
    log_debug("REMOTE_PORT: %s", getenv("REMOTE_PORT"));
    log_debug("REMOTE_IDENT: %s", getenv("REMOTE_IDENT"));
    log_debug("REMOTE_USER: %s", getenv("REMOTE_USER"));
    log_debug("REQUEST_METHOD: %s", getenv("REQUEST_METHOD"));
    log_debug("REQUEST_URI: %s", getenv("REQUEST_URI"));
    log_debug("SCRIPT_FILENAME: %s", getenv("SCRIPT_FILENAME"));
    log_debug("SCRIPT_NAME: %s", getenv("SCRIPT_NAME"));
    log_debug("SERVER_NAME: %s", getenv("SERVER_NAME"));
    log_debug("SERVER_PORT: %s", getenv("SERVER_PORT"));
    log_debug("SERVER_PROTOCOL: %s", getenv("SERVER_PROTOCOL"));
    log_debug("SERVER_SOFTWARE: %s\n", getenv("SERVER_SOFTWARE"));
}

int check_debug_file(char *file_name)
{
    FILE *f;
    int debug_value = -1;
    char debug_buffer[4];

    f = fopen(file_name, "r");
    if (f == NULL)
        return -1;

    if (fgets(debug_buffer, 4, f) == NULL) {
        fclose(f);
        return -1;
    }
    fclose(f);

    if (sscanf(debug_buffer, "%d", &debug_value) != 1) {
        return -1;
    }

    return debug_value;
}

// TODO
// This function is not safe when multiple instances are executed
void rotate_log()
{
    char tmp_log_file[ROTATION_LOG_LENGTH][256];
    char *p;
    int i;
    struct stat st;

    if (stat(DEFAULT_LOG_FILE, &st) == 0) {
        if (st.st_size == 0) {
            return;
        }
    }

    snprintf(tmp_log_file[0], sizeof(tmp_log_file[0]), "%s", DEFAULT_LOG_FILE);
    for (i = 1; i < ROTATION_LOG_LENGTH; i++) {
        snprintf(tmp_log_file[i], sizeof(tmp_log_file[i]), DEFAULT_LOG_FILE);
        p = strrchr(tmp_log_file[i], '.');
        p++;
        snprintf(p, sizeof(tmp_log_file[i]) - (p - tmp_log_file[i]), "%d.log", i);
    }

    for (i = ROTATION_LOG_LENGTH - 1; i > 0; i--) {
        remove(tmp_log_file[i]);
        rename(tmp_log_file[i - 1], tmp_log_file[i]);
    }
}

void print_usage(char *progname)
{
    fprintf(stderr, "\nUsage: %s [-c CONF_FILE] [-d] [-f]\n\n", progname);
    fprintf(stderr, "\t-c CONF_FILE, --conf_file CONF_FILE\n");
    fprintf(stderr, "\t\tpath of the configuration file\n");
    fprintf(stderr, "\t-d LEVEL, --debug LEVEL\n");
    fprintf(stderr, "\t\tenable debug with LEVEL = 0..5 (default 0 = fatal errors)\n");
    fprintf(stderr, "\t-f, --conf_help\n");
    fprintf(stderr, "\t\tprint the help for the configuration file\n");
    fprintf(stderr, "\t-h, --help\n");
    fprintf(stderr, "\t\tprint this help\n");
}

int main(int argc, char ** argv)
{
    char *tmp;
    int errno;
    char *endptr;
    int c, ret, i, itmp;
    char *conf_file;
    char *prog_name;
    const char *method;
    username_token_t security;
    int auth_error = 0;
    int conf_file_specified = 0; // Flag to track if user provided -c parameter

    // Use static buffer instead of malloc to avoid heap issues
    static char conf_file_buffer[256];

    // Set default log file and conf file
    rotate_log();
    fLog = fopen(DEFAULT_LOG_FILE, "w");
    if (fLog == NULL) {
        fprintf(stderr, "Unable to open log file %s\n", DEFAULT_LOG_FILE);
        exit(EXIT_FAILURE);
    }
    conf_file = conf_file_buffer;
    snprintf(conf_file, sizeof(conf_file_buffer), "%s", DEFAULT_CONF_FILE);
    if (access(conf_file, F_OK) == -1) {
        snprintf(conf_file, sizeof(conf_file_buffer), "%s", DEFAULT_JSON_CONF_FILE);
    }

    /* A web server may pass a query without "=" as command line
     * arguments (RFC 3875 section 4.4), so options could come from
     * the request. The server never uses such a query. */
    tmp = getenv("QUERY_STRING");
    if ((tmp != NULL) && (tmp[0] != '\0') && (strchr(tmp, '=') == NULL)) {
        fprintf(stdout, "Status: 400 Bad Request\r\n");
        fprintf(stdout, "Content-Length: 0\r\n");
        fprintf(stdout, "Connection: close\r\n\r\n");
        fclose(fLog);
        exit(EXIT_FAILURE);
    }

    while (1) {
        static struct option long_options[] =
        {
            {"conf_file",  required_argument, 0, 'c'},
            {"debug",  required_argument, 0, 'd'},
            {"conf_help",  no_argument, 0, 'f'},
            {"help",  no_argument, 0, 'h'},
            {0, 0, 0, 0}
        };
        /* getopt_long stores the option index here. */
        int option_index = 0;

        c = getopt_long (argc, argv, "c:d:fh",
                         long_options, &option_index);

        /* Detect the end of the options. */
        if (c == -1)
            break;

        switch (c) {

        case 'c':
            /* Check for various possible errors */
            if (strlen(optarg) < MAX_LEN - 1) {
                conf_file = (char *) malloc((strlen(optarg) + 1) * sizeof(char));
                snprintf(conf_file, strlen(optarg) + 1, "%s", optarg);
            } else {
                print_usage(argv[0]);
                exit(EXIT_FAILURE);
            }
            break;

        case 'd':
            debug = strtol(optarg, &endptr, 10);

            /* Check for various possible errors */
            if ((errno == ERANGE && (debug == LONG_MAX || debug == LONG_MIN)) || (errno != 0 && debug == 0)) {
                print_usage(argv[0]);
                if (conf_file_specified == 1)
                    free(conf_file);
                exit(EXIT_FAILURE);
            }
            if (endptr == optarg) {
                print_usage(argv[0]);
                if (conf_file_specified == 1)
                    free(conf_file);
                exit(EXIT_FAILURE);
            }

            if ((debug < LOG_TRACE) || (debug > LOG_FATAL)) {
                print_usage(argv[0]);
                if (conf_file_specified == 1)
                    free(conf_file);
                exit(EXIT_FAILURE);
            }
            debug = 5 - debug;
            break;

        case 'f':
            print_conf_help();
            if (conf_file_specified == 1)
                free(conf_file);
            exit(EXIT_SUCCESS);
            break;

        case 'h':
            print_usage(argv[0]);
            if (conf_file_specified == 1)
                free(conf_file);
            exit(EXIT_SUCCESS);
            break;

        case '?':
            /* getopt_long already printed an error message. */
            break;

        default:
            print_usage(argv[0]);
            if (conf_file_specified == 1)
                free(conf_file);
            exit(EXIT_SUCCESS);
        }
    }

    // Check if the service name is sent as a last argument
    if (argc > 1) {
        tmp = argv[argc - 1];
        if ((strstr(tmp, "device_service") != NULL) ||
                (strstr(tmp, "media_service") != NULL) ||
                (strstr(tmp, "media2_service") != NULL) ||
                (strstr(tmp, "ptz_service") != NULL) ||
                (strstr(tmp, "events_service") != NULL) ||
                (strstr(tmp, "deviceio_service") != NULL) ||
                (strstr(tmp, "imaging_service") != NULL) ||
                (strstr(tmp, "analytics_service") != NULL)) {
            tmp = argv[argc - 1];
        } else {
            tmp = argv[0];
        }
    } else {
        tmp = argv[0];
    }
    prog_name = basename(tmp);

    if (conf_file[0] == '\0') {
        print_usage(argv[0]);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_SUCCESS);
    }
    if (strlen(conf_file) <= 5) {
        print_usage(argv[0]);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_SUCCESS);
    }

    int debug2 = check_debug_file(DEBUG_FILE);
    if (debug2 != -1) debug = debug2 - 5;

    log_add_fp(fLog, debug);
    log_set_level(debug);
    log_set_quiet(1);
    log_info("Starting program.");

    dump_env();

    log_info("Processing configuration file %s...", conf_file);
    if (strcasecmp(".json", &conf_file[strlen(conf_file) - 5]) == 0) {
        itmp = process_json_conf_file(conf_file);
    } else {
        itmp = process_conf_file(conf_file);
    }
    if (itmp == -1) {
        log_fatal("Unable to find configuration file %s", conf_file);
        fclose(fLog);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_FAILURE);
    } else if (itmp < -1) {
        log_fatal("Wrong syntax in configuration file %s", conf_file);
        fclose(fLog);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_FAILURE);
    }
    log_info("Completed.");

    if (build_base_url(service_ctx.base_url, sizeof(service_ctx.base_url), getenv("HTTP_HOST"),
            getenv("HTTPS"), getenv("SERVER_PORT"), service_ctx.address_url, service_ctx.port) != 0) {
        log_fatal("Unable to build the service address");
        fclose(fLog);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_FAILURE);
    }
    log_debug("Base URL: %s", service_ctx.base_url);

    tmp = getenv("REQUEST_METHOD");
    if ((tmp == NULL) || (strcmp("POST", tmp) != 0)) {
        fprintf(stdout, "Content-type: text/html\r\n");
        fprintf(stdout, "Content-Length: 86\r\n");
        fprintf(stdout, "Connection: close\r\n\r\n");
        fprintf(stdout, "<html><head><title>Error</title></head><body>HTTP method not supported</body></html>\r\n");
        log_fatal("HTTP method not supported");
        fclose(fLog);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_FAILURE);
    }
    int input_size;
    // Use static buffer instead of malloc to avoid heap issues
    static char input_buffer[16 * 1024];
    char* input = input_buffer;
    log_debug("Static buffer allocated, input pointer points to %p", input);
    /* fread() waits for EOF: a client that sends less than it announced
     * would keep the process forever */
    alarm(60);
    input_size = fread(input, 1, 16 * 1024 * sizeof(char), stdin);
    alarm(0);
    if (input_size == 0) {
        log_fatal("Error: input is empty");
        fclose(fLog);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_FAILURE);
    }
    log_debug("Using static buffer, input pointer is %p", input);
    log_debug("Input:\n%s", input);
    log_debug("Url: %s", prog_name);

    // Warning: init_xml changes the input string
    init_xml(input, input_size);
    method = get_method(1);
    if (method == NULL) {
        log_fatal("XML parsing error");
        close_xml();
        fclose(fLog);
        if (conf_file_specified == 1)
            free(conf_file);
        exit(EXIT_FAILURE);
    }

    log_debug("Method: %s", method);

    if (service_ctx.user != NULL) {
        if ((get_element("Security", "Header") != NULL) && (get_element("UsernameToken", "Header") != NULL)) {
            unsigned long nonce_size = 128;
            unsigned long auth_size = 128;
            unsigned long sha1_size = 20;
            unsigned long digest_size = 128;
            unsigned char nonce[128];
            unsigned char auth[128];
            char sha1[20];
            char digest[128];

            security.enable = 1;
            security.username = get_element("Username", "Header");
            if (security.username != NULL) {
                log_debug("Security: username = %s", security.username);
            } else {
                auth_error = 1;
            }
            security.password = get_element("Password", "Header");
            if (security.password != NULL) {
                log_debug("Security: password = ********");
                /* The password is a digest only when its Type says so; the
                 * WS-UsernameToken Profile default (no Type) is PasswordText,
                 * which this server never accepts (onvif-tt SECURITY-1-1-1). */
                ezxml_t pw_node = get_element_ptr(NULL, "Password", "Header");
                const char *pw_type = (pw_node != NULL) ? get_attribute(pw_node, "Type") : NULL;
                static const char digest_suffix[] = "#PasswordDigest";
                size_t pw_type_len = (pw_type != NULL) ? strlen(pw_type) : 0;
                if (pw_type_len < sizeof(digest_suffix) - 1 ||
                        strcmp(pw_type + pw_type_len - (sizeof(digest_suffix) - 1), digest_suffix) != 0) {
                    log_error("Password Type is not PasswordDigest");
                    auth_error = 2;
                }
            } else {
                auth_error = 2;
            }
            security.nonce = get_element("Nonce", "Header");
            if (security.nonce != NULL) {
                log_debug("Security: nonce = %s", security.nonce);
                /* Base64 of 128 bytes is at most ceil(128/3)*4 = 172 chars.
                 * Reject oversized nonces before decode to guard the 128-byte buffer. */
                if (strlen(security.nonce) > 172) {
                    log_error("Nonce too large");
                    auth_error = 3;
                } else {
                    b64_decode((unsigned char *) security.nonce, strlen(security.nonce), nonce, &nonce_size);
                }
            } else {
                auth_error = 3;
            }
            security.created = get_element("Created", "Header");
            if (security.created != NULL) {
                log_debug("Security: created = %s", security.created);
            } else {
                auth_error = 4;
            }

            if ((auth_error == 0) && (service_ctx.password == NULL)) {
                log_error("No password configured for user %s", service_ctx.user);
                auth_error = 10;
            } else if (auth_error == 0) {
                // Calculate digest and check the password
                // Digest = B64ENCODE( SHA1( B64DECODE( Nonce ) + Date + Password ) )
                if (nonce_size + strlen(security.created) + strlen(service_ctx.password) > sizeof(auth)) {
                    log_error("Authentication data too large");
                    auth_error = 10;
                } else {
                    memcpy(auth, nonce, nonce_size);
                    memcpy(&auth[nonce_size], security.created, strlen(security.created));
                    memcpy(&auth[nonce_size + strlen(security.created)], service_ctx.password, strlen(service_ctx.password));
                    auth_size = nonce_size + strlen(security.created) + strlen(service_ctx.password);
                    hashSHA1((char*) auth, auth_size, sha1, (int) sha1_size);

                    b64_encode((unsigned char*) sha1, (unsigned int) sha1_size, (unsigned char*) digest, &digest_size);
                    // Ensure null-termination for safe string operations/logging
                    if (digest_size >= sizeof(digest)) {
                        digest[sizeof(digest) - 1] = '\0';
                    } else {
                        digest[digest_size] = '\0';
                    }
                    log_debug("Calculated digest: %s", digest);
                    log_debug("Received digest: %s", security.password);

                    if ((strcmp(service_ctx.user, security.username) != 0) ||
                            (strcmp(security.password, digest) != 0)) {

                        auth_error = 10;
                    }
                }
            }
        } else {
            auth_error = 11;
        }
    } else {
        security.enable = 0;
    }

    if ((strcasecmp("device_service", prog_name) == 0) &&
            ((strcasecmp("GetSystemDateAndTime", method) == 0) || (strcasecmp("GetUsers", method) == 0) ||
            (strcasecmp("GetCapabilities", method) == 0) || (strcasecmp("GetServices", method) == 0) ||
            (strcasecmp("GetServiceCapabilities", method) == 0))) {

        auth_error = 0;
    }

    if (security.enable == 1) {
        if (auth_error == 0)
            log_info("Authentication ok");
        else
            log_error("Authentication error");
    }

    if (auth_error == 0) {

        if (strcasecmp("device_service", prog_name) == 0) {
            if (strcasecmp(method, "GetServices") == 0) {
                device_get_services();
            } else if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                device_get_service_capabilities();
            } else if (strcasecmp(method, "GetDeviceInformation") == 0) {
                device_get_device_information();
            } else if (strcasecmp(method, "GetSystemDateAndTime") == 0) {
                device_get_system_date_and_time();
            } else if (strcasecmp(method, "SystemReboot") == 0) {
                device_system_reboot();
            } else if (strcasecmp(method, "SetSystemFactoryDefault") == 0) {
                device_set_system_factory_default();
            } else if (strcasecmp(method, "GetScopes") == 0) {
                device_get_scopes();
            } else if (strcasecmp(method, "GetUsers") == 0) {
                device_get_users();
            } else if (strcasecmp(method, "GetWsdlUrl") == 0) {
                device_get_wsdl_url();
            } else if (strcasecmp(method, "GetCapabilities") == 0) {
                device_get_capabilities();
            } else if (strcasecmp(method, "GetNetworkInterfaces") == 0) {
                device_get_network_interfaces();
            } else if (strcasecmp(method, "GetNetworkDefaultGateway") == 0) {
                device_get_network_default_gateway();
            } else if (strcasecmp(method, "GetNetworkProtocols") == 0) {
                device_get_network_protocols();
            } else if (strcasecmp(method, "GetHostname") == 0) {
                device_get_hostname();
            } else if (strcasecmp(method, "GetDNS") == 0) {
                device_get_dns();
            } else if (strcasecmp(method, "GetNTP") == 0) {
                device_get_ntp();
            } else if (strcasecmp(method, "GetDiscoveryMode") == 0) {
                device_get_discovery_mode();
            } else if (strcasecmp(method, "GetEndpointReference") == 0) {
                device_get_endpoint_reference();
            } else {
                if (service_ctx.adv_empty_if_unknown == 1) {
                    send_empty_response("tds", method);
                } else {
                    device_unsupported(method);
                }
            }
        } else if (strcasecmp("media_service", prog_name) == 0) {
            if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                media_get_service_capabilities();
            } else if (strcasecmp(method, "GetVideoSources") == 0) {
                media_get_video_sources();
            } else if (strcasecmp(method, "GetVideoSourceConfigurations") == 0) {
                media_get_video_source_configurations();
            } else if (strcasecmp(method, "GetVideoSourceConfiguration") == 0) {
                media_get_video_source_configuration();
            } else if (strcasecmp(method, "GetCompatibleVideoSourceConfigurations") == 0) {
                media_get_compatible_video_source_configurations();
            } else if (strcasecmp(method, "GetVideoSourceConfigurationOptions") == 0) {
                media_get_video_source_configuration_options();
            } else if (strcasecmp(method, "GetProfiles") == 0) {
                media_get_profiles();
            } else if (strcasecmp(method, "GetProfile") == 0) {
                media_get_profile();
            } else if (strcasecmp(method, "CreateProfile") == 0) {
                media_create_profile();
            } else if (strcasecmp(method, "GetVideoEncoderConfigurations") == 0) {
                media_get_video_encoder_configurations();
            } else if (strcasecmp(method, "GetVideoEncoderConfiguration") == 0) {
                media_get_video_encoder_configuration();
            } else if (strcasecmp(method, "GetCompatibleVideoEncoderConfigurations") == 0) {
                media_get_compatible_video_encoder_configurations();
            } else if (strcasecmp(method, "GetVideoEncoderConfigurationOptions") == 0) {
                media_get_video_encoder_configuration_options();
            } else if (strcasecmp(method, "GetGuaranteedNumberOfVideoEncoderInstances") == 0) {
                media_get_guaranteed_number_of_video_encoder_instances();
            } else if (strcasecmp(method, "GetSnapshotUri") == 0) {
                media_get_snapshot_uri();
            } else if (strcasecmp(method, "GetStreamUri") == 0) {
                media_get_stream_uri();
            } else if (strcasecmp(method, "SetSynchronizationPoint") == 0) {
                media_set_synchronization_point();
            } else if (strcasecmp(method, "GetAudioSources") == 0) {
                media_get_audio_sources();
            } else if (strcasecmp(method, "GetAudioSourceConfigurations") == 0) {
                media_get_audio_source_configurations();
            } else if (strcasecmp(method, "GetAudioSourceConfiguration") == 0) {
                media_get_audio_source_configuration();
            } else if (strcasecmp(method, "GetAudioSourceConfigurationOptions") == 0) {
                media_get_audio_source_configuration_options();
            } else if (strcasecmp(method, "GetAudioEncoderConfigurations") == 0) {
                media_get_audio_encoder_configurations();
            } else if (strcasecmp(method, "GetAudioEncoderConfiguration") == 0) {
                media_get_audio_encoder_configuration();
            } else if (strcasecmp(method, "GetAudioEncoderConfigurationOptions") == 0) {
                media_get_audio_encoder_configuration_options();
            } else if (strcasecmp(method, "GetAudioDecoderConfigurations") == 0) {
                media_get_audio_decoder_configurations();
            } else if (strcasecmp(method, "GetAudioDecoderConfiguration") == 0) {
                media_get_audio_decoder_configuration();
            } else if (strcasecmp(method, "GetAudioDecoderConfigurationOptions") == 0) {
                media_get_audio_decoder_configuration_options();
            } else if (strcasecmp(method, "GetAudioOutputs") == 0) {
                media_get_audio_outputs();
            } else if (strcasecmp(method, "GetAudioOutputConfiguration") == 0) {
                media_get_audio_output_configuration();
            } else if (strcasecmp(method, "GetAudioOutputConfigurations") == 0) {
                media_get_audio_output_configurations();
            } else if (strcasecmp(method, "GetAudioOutputConfigurationOptions") == 0) {
                media_get_audio_output_configuration_options();
            } else if (strcasecmp(method, "GetCompatibleAudioSourceConfigurations") == 0) {
                media_get_compatible_audio_source_configurations();
            } else if (strcasecmp(method, "GetCompatibleAudioEncoderConfigurations") == 0) {
                media_get_compatible_audio_encoder_configurations();
            } else if (strcasecmp(method, "GetCompatibleAudioDecoderConfigurations") == 0) {
                media_get_compatible_audio_decoder_configurations();
            } else if (strcasecmp(method, "GetCompatibleAudioOutputConfigurations") == 0) {
                media_get_compatible_audio_output_configurations();
            } else if ((service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "SetVideoSourceConfiguration") == 0)) {
                media_set_video_source_configuration();
            } else if ((service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "SetAudioSourceConfiguration") == 0)) {
                media_set_audio_source_configuration();
            } else if ((service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "SetVideoEncoderConfiguration") == 0)) {
                media_set_video_encoder_configuration();
            } else if ((service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "SetAudioEncoderConfiguration") == 0)) {
                media_set_audio_encoder_configuration();
            } else if ((service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "SetAudioOutputConfiguration") == 0)) {
                media_set_audio_output_configuration();
            } else {
                if (service_ctx.adv_empty_if_unknown == 1) {
                    send_empty_response("trt", method);
                } else {
                    media_unsupported(method);
                }
            }
        } else if ((service_ctx.adv_enable_media2 == 1) && (strcasecmp("media2_service", prog_name) == 0)) {
            if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                media2_get_service_capabilities();
            } else if (strcasecmp(method, "GetProfiles") == 0) {
                media2_get_profiles();
            } else if (strcasecmp(method, "GetVideoSourceModes") == 0) {
                media2_get_video_source_modes();
            } else if (strcasecmp(method, "GetVideoSourceConfigurations") == 0) {
                media2_get_video_source_configurations();
            } else if (strcasecmp(method, "GetVideoSourceConfigurationOptions") == 0) {
                media2_get_video_source_configuration_options();
            } else if (strcasecmp(method, "GetVideoEncoderConfigurations") == 0) {
                media2_get_video_encoder_configurations();
            } else if (strcasecmp(method, "GetVideoEncoderConfigurationOptions") == 0) {
                media2_get_video_encoder_configuration_options();
            } else if (strcasecmp(method, "GetAudioSourceConfigurations") == 0) {
                media2_get_audio_source_configurations();
            } else if (strcasecmp(method, "GetAudioSourceConfigurationOptions") == 0) {
                media2_get_audio_source_configuration_options();
            } else if (strcasecmp(method, "GetAudioEncoderConfigurations") == 0) {
                media2_get_audio_encoder_configurations();
            } else if (strcasecmp(method, "GetAudioEncoderConfigurationOptions") == 0) {
                media2_get_audio_encoder_configuration_options();
            } else if (strcasecmp(method, "GetAudioOutputConfigurations") == 0) {
                media2_get_audio_output_configurations();
            } else if (strcasecmp(method, "GetAudioOutputConfigurationOptions") == 0) {
                media2_get_audio_output_configuration_options();
            } else if (strcasecmp(method, "GetAudioDecoderConfigurations") == 0) {
                media2_get_audio_decoder_configurations();
            } else if (strcasecmp(method, "GetAudioDecoderConfigurationOptions") == 0) {
                media2_get_audio_decoder_configuration_options();
            } else if (strcasecmp(method, "GetSnapshotUri") == 0) {
                media2_get_snapshot_uri();
            } else if (strcasecmp(method, "GetStreamUri") == 0) {
                media2_get_stream_uri();
            } else if (strcasecmp(method, "SetSynchronizationPoint") == 0) {
                media2_set_synchronization_point();
            } else if ((service_ctx.adv_enable_analytics == 1) && (strcasecmp(method, "GetMetadataConfigurations") == 0)) {
                media2_get_metadata_configurations();
            } else if ((service_ctx.adv_enable_analytics == 1) && (strcasecmp(method, "GetMetadataConfigurationOptions") == 0)) {
                media2_get_metadata_configuration_options();
            } else if ((service_ctx.adv_enable_analytics == 1) && (strcasecmp(method, "GetAnalyticsConfigurations") == 0)) {
                media2_get_analytics_configurations();
            } else if ((service_ctx.adv_enable_analytics == 1) && (service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "AddConfiguration") == 0)) {
                media2_add_configuration();
            } else if ((service_ctx.adv_enable_analytics == 1) && (service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "RemoveConfiguration") == 0)) {
                media2_remove_configuration();
            } else if ((service_ctx.adv_enable_analytics == 1) && (service_ctx.adv_fault_if_set == 1) && (strcasecmp(method, "SetMetadataConfiguration") == 0)) {
                media2_set_metadata_configuration();
            } else {
                if (service_ctx.adv_empty_if_unknown == 1) {
                    send_empty_response("tr2", method);
                } else {
                    media2_unsupported(method);
                }
            }
        } else if (strcasecmp("ptz_service", prog_name) == 0) {
            if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                ptz_get_service_capabilities();
            } else if (strcasecmp(method, "GetConfigurations") == 0) {
                ptz_get_configurations();
            } else if (strcasecmp(method, "GetConfiguration") == 0) {
                ptz_get_configuration();
            } else if (strcasecmp(method, "GetConfigurationOptions") == 0) {
                ptz_get_configuration_options();
            } else if (strcasecmp(method, "GetNodes") == 0) {
                ptz_get_nodes();
            } else if (strcasecmp(method, "GetNode") == 0) {
                ptz_get_node();
            } else if (strcasecmp(method, "GetPresets") == 0) {
                ptz_get_presets();
            } else if (strcasecmp(method, "GotoPreset") == 0) {
                ptz_goto_preset();
            } else if (strcasecmp(method, "GotoHomePosition") == 0) {
                ptz_goto_home_position();
            } else if (strcasecmp(method, "ContinuousMove") == 0) {
                ptz_continuous_move();
            } else if (strcasecmp(method, "RelativeMove") == 0) {
                ptz_relative_move();
            } else if (strcasecmp(method, "AbsoluteMove") == 0) {
                ptz_absolute_move();
            } else if (strcasecmp(method, "Stop") == 0) {
                ptz_stop();
            } else if (strcasecmp(method, "GetStatus") == 0) {
                ptz_get_status();
            } else if (strcasecmp(method, "SetPreset") == 0) {
                ptz_set_preset();
            } else if (strcasecmp(method, "SetHomePosition") == 0) {
                ptz_set_home_position();
            } else if (strcasecmp(method, "RemovePreset") == 0) {
                ptz_remove_preset();
            } else {
                if (service_ctx.adv_empty_if_unknown == 1) {
                    send_empty_response("tptz", method);
                } else {
                    ptz_unsupported(method);
                }
            }
        } else if (strcasecmp("events_service", prog_name) == 0) {
            if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                events_get_service_capabilities();
            } else if (strcasecmp(method, "CreatePullPointSubscription") == 0) {
                events_create_pull_point_subscription();
            } else if (strcasecmp(method, "PullMessages") == 0) {
                events_pull_messages();
            } else if (strcasecmp(method, "Subscribe") == 0) {
                events_subscribe();
            } else if (strcasecmp(method, "Renew") == 0) {
                events_renew();
            } else if (strcasecmp(method, "Unsubscribe") == 0) {
                events_unsubscribe();
            } else if (strcasecmp(method, "GetEventProperties") == 0) {
                events_get_event_properties();
            } else if (strcasecmp(method, "SetSynchronizationPoint") == 0) {
                events_set_synchronization_point();
            } else {
                if (service_ctx.adv_empty_if_unknown == 1) {
                    send_empty_response("tev", method);
                } else {
                    events_unsupported(method);
                }
            }
        } else if (strcasecmp("deviceio_service", prog_name) == 0) {
            if (strcasecmp(method, "GetVideoSources") == 0) {
                deviceio_get_video_sources();
            } else if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                deviceio_get_service_capabilities();
            } else if (strcasecmp(method, "GetAudioOutputs") == 0) {
                deviceio_get_audio_outputs();
            } else if (strcasecmp(method, "GetAudioSources") == 0) {
                deviceio_get_audio_sources();
            } else if (strcasecmp(method, "GetRelayOutputs") == 0) {
                deviceio_get_relay_outputs();
            } else if (strcasecmp(method, "GetRelayOutputOptions") == 0) {
                deviceio_get_relay_output_options();
            } else if (strcasecmp(method, "SetRelayOutputSettings") == 0) {
                deviceio_set_relay_output_settings();
            } else if (strcasecmp(method, "SetRelayOutputState") == 0) {
                deviceio_set_relay_output_state();
            } else {
                if (service_ctx.adv_empty_if_unknown == 1) {
                    send_empty_response("tmd", method);
                } else {
                    deviceio_unsupported(method);
                }
            }
        } else if (strcasecmp("imaging_service", prog_name) == 0) {
            if (service_ctx.adv_enable_imaging == 0) {
                send_action_not_supported_fault("imaging_service");
            } else if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                imaging_get_service_capabilities();
            } else if (strcasecmp(method, "GetImagingSettings") == 0) {
                imaging_get_imaging_settings();
            } else if (strcasecmp(method, "SetImagingSettings") == 0) {
                imaging_set_imaging_settings();
            } else if (strcasecmp(method, "GetOptions") == 0) {
                imaging_get_options();
            } else if (strcasecmp(method, "GetMoveOptions") == 0) {
                imaging_get_move_options();
            } else if (strcasecmp(method, "Move") == 0) {
                imaging_move();
            } else if (strcasecmp(method, "Stop") == 0) {
                imaging_stop();
            } else if (strcasecmp(method, "GetStatus") == 0) {
                imaging_get_status();
            } else {
                if (service_ctx.adv_empty_if_unknown == 1) {
                    send_empty_response("timg", method);
                } else {
                    imaging_unsupported(method);
                }
            }
        } else if (strcasecmp("analytics_service", prog_name) == 0) {
            if (service_ctx.adv_enable_analytics == 0) {
                send_action_not_supported_fault("analytics_service");
            } else if (strcasecmp(method, "GetServiceCapabilities") == 0) {
                analytics_get_service_capabilities();
            } else if (strcasecmp(method, "GetSupportedAnalyticsModules") == 0) {
                analytics_get_supported_analytics_modules();
            } else if (strcasecmp(method, "GetAnalyticsModules") == 0) {
                analytics_get_analytics_modules();
            } else if (strcasecmp(method, "GetSupportedMetadata") == 0) {
                analytics_get_supported_metadata();
            } else if (strcasecmp(method, "CreateAnalyticsModules") == 0) {
                analytics_create_analytics_modules();
            } else if (strcasecmp(method, "DeleteAnalyticsModules") == 0) {
                analytics_delete_analytics_modules();
            } else if (strcasecmp(method, "GetSupportedRules") == 0) {
                analytics_get_supported_rules(method);
            } else if (strcasecmp(method, "GetRules") == 0) {
                analytics_get_rules(method);
            } else if (strcasecmp(method, "CreateRules") == 0) {
                analytics_create_rules(method);
            } else if (strcasecmp(method, "DeleteRules") == 0) {
                analytics_delete_rules(method);
            } else {
                analytics_unknown(method);
            }
        } else {
            send_action_not_supported_fault(prog_name);
        }
    } else {
        // hack to handle a bug with Synology
        if ((service_ctx.adv_synology_nvr == 1) &&
                (strcasecmp("media_service", prog_name) == 0) &&
                (strcasecmp("CreateProfile", method) == 0)) {

            send_fault("media_service", "Receiver", "ter:Action", "ter:MaxNVTProfiles", "Max profile number reached", "The maximum number of supported profiles supported by the device has been reached");
        } else {
            send_authentication_error();
        }
    }

    close_xml();

    free_conf_file();

    if (conf_file_specified == 1)
        free(conf_file);

    log_info("Program terminated.");
    fclose(fLog);

    return 0;
}
