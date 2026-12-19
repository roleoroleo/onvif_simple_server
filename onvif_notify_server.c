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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <time.h>
#include <sys/time.h>
#include <signal.h>
#include <poll.h>
#include <sys/inotify.h>
#include <dirent.h>
#include <getopt.h>
#include <errno.h>
#include <limits.h>
#include <libgen.h>
#include <pthread.h>

#include "conf.h"
#include "utils.h"
#include "log.h"
#include "onvif_simple_server.h"

#define DEFAULT_CONF_FILE "/etc/onvif_simple_server.conf"
#define DEFAULT_JSON_CONF_FILE "/etc/onvif_simple_server.json"
#define DEFAULT_LOG_FILE "/var/log/onvif_notify_server.log"
#define DEFAULT_PID_FILE "/var/run/onvif_notify_server.pid"
#define DEFAULT_TEMPLATE_DIR "/etc/onvif_notify_server"
#define INOTIFY_DIR "/tmp/onvif_notify_server"

#define ALARM_OFF 0
#define ALARM_ON  1

#define BD_NO_CHDIR          01
#define BD_NO_CLOSE_FILES    02
#define BD_NO_REOPEN_STD_FDS 04

#define BD_NO_UMASK0        010
#define BD_MAX_CLOSE       8192

#define PID_SIZE 32

// A Notify message to send once the semaphore is released
typedef struct {
    char reference[CONSUMER_REFERENCE_MAX_SIZE];
    int alarm_index;
    time_t e_time;
    char *property;                // A string literal or NULL
    char value[MAX_EVENT_VALUE];
} notify_job_t;

shm_t *subs_evts;
// Keeps the Notify messages of the two threads in order, see notify_section_begin()
static pthread_mutex_t notify_mutex = PTHREAD_MUTEX_INITIALIZER;
service_context_t service_ctx;

// Global variables
char *conf_file;
char template_dir[1024];
int debug;
FILE *fLog;
int exit_main;
sem_t *sem_shmem;
subscription_shm_t saved_subscriptions[MAX_SUBSCRIPTIONS];

int daemonize(int flags)
{
    int maxfd, fd;

    switch(fork()) {
        case -1: return -1;
        case 0: break;
        default: _exit(EXIT_SUCCESS);
    }

    if(setsid() == -1)
        return -1;

    switch(fork()) {
        case -1: return -1;
        case 0: break;
        default: _exit(EXIT_SUCCESS);
    }

    if(!(flags & BD_NO_UMASK0))
        umask(0);

    if(!(flags & BD_NO_CHDIR))
        chdir("/");

    if(!(flags & BD_NO_CLOSE_FILES)) {
        maxfd = sysconf(_SC_OPEN_MAX);
        if(maxfd == -1)
            maxfd = BD_MAX_CLOSE;
        for(fd = 0; fd < maxfd; fd++)
            close(fd);
    }

    if(!(flags & BD_NO_REOPEN_STD_FDS)) {
        close(STDIN_FILENO);

        fd = open("/dev/null", O_RDWR);
        if(fd != STDIN_FILENO)
            return -1;
        if(dup2(STDIN_FILENO, STDOUT_FILENO) != STDOUT_FILENO)
            return -2;
        if(dup2(STDIN_FILENO, STDERR_FILENO) != STDERR_FILENO)
            return -3;
    }

    return 0;
}

int check_pid(char *file_name)
{
    FILE *f;
    long pid;
    char pid_buffer[PID_SIZE];

    f = fopen(file_name, "r");
    if(f == NULL)
        return 0;

    if (fgets(pid_buffer, PID_SIZE, f) == NULL) {
        fclose(f);
        return 0;
    }
    fclose(f);

    if (sscanf(pid_buffer, "%ld", &pid) != 1) {
        return 0;
    }

    if (kill(pid, 0) == 0) {
        return 1;
    }

    return 0;
}

int create_pid(char *file_name)
{
    FILE *f;
    char pid_buffer[PID_SIZE];

    f = fopen(file_name, "w");
    if (f == NULL)
        return -1;

    memset(pid_buffer, '\0', PID_SIZE);
    snprintf(pid_buffer, sizeof(pid_buffer), "%ld\n", (long) getpid());
    if (fwrite(pid_buffer, strlen(pid_buffer), 1, f) != 1) {
        fclose(f);
        return -2;
    }
    fclose(f);

    return 0;
}

void print_subscriptions()
{
    int i;
    char iso_str[21];

    fprintf(stderr, "Subscriptions\n");
    for(i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        to_iso_date(iso_str, sizeof(iso_str), subs_evts->subscriptions[i].expire);
        fprintf(stderr, "\tSubscription %d\n", i);
        if (subs_evts->subscriptions[i].used) {
            fprintf(stderr, "\t\tid:               %d\n", subs_evts->subscriptions[i].id);
            fprintf(stderr, "\t\treference:        %s\n", subs_evts->subscriptions[i].reference);
            fprintf(stderr, "\t\tused:             %d\n", subs_evts->subscriptions[i].used);
            fprintf(stderr, "\t\texpire:           %s\n", iso_str);
            fprintf(stderr, "\t\ttopic_expression: %s\n", subs_evts->subscriptions[i].topic_expression);
            fprintf(stderr, "\t\tpush_need_sync:   %d\n", subs_evts->subscriptions[i].push_need_sync);
        } else {
            fprintf(stderr, "\t\tid:             0\n");
            fprintf(stderr, "\t\treference:\n");
            fprintf(stderr, "\t\tused:           0\n");
            fprintf(stderr, "\t\texpire:\n");
            fprintf(stderr, "\t\ttopic_expression:\n");
            fprintf(stderr, "\t\tpush_need_sync: 0\n");
        }
    }

    fprintf(stderr, "Events\n");
    for(i = 0; i < service_ctx.events_num; i++) {
        to_iso_date(iso_str, sizeof(iso_str), subs_evts->events[i].e_time);
        fprintf(stderr, "\tEvent          %d\n", i);
        fprintf(stderr, "\t\ttopic:       %s\n", service_ctx.events[i].topic);
        fprintf(stderr, "\t\te_time:      %s\n", iso_str);
        fprintf(stderr, "\t\tis_on:       %d\n", subs_evts->events[i].is_on);
        if (EVENT_IS_DESCRIBED(&service_ctx.events[i]))
            fprintf(stderr, "\t\tvalue:       %s\n", subs_evts->values[i].value);
        fprintf(stderr, "\t\tpull_notify: %08x\n", subs_evts->events[i].pull_notify);
    }
}

void signal_handler(int signal)
{
    if (signal == SIGUSR1) {
        print_subscriptions();
    } else {
        // Exit from main loop
        exit_main = 1;
    }
}

/* Notify message of a described event into out, or only its size with out NULL.
 * property is NULL for a non-property event. */
static long render_described_notify(char *out, size_t cap, int alarm_index, const char *utctime,
        const char *property, const char *value)
{
    const event_t *e = &service_ctx.events[alarm_index];
    char template_file[sizeof(template_dir) + 32];
    char property_operation[48];
    char source_value[6 * MAX_DESC_VALUE + 1];
    char data_value[6 * MAX_EVENT_VALUE];
    long size, n;
    int i;

    property_operation[0] = '\0';
    if (property != NULL)
        snprintf(property_operation, sizeof(property_operation), " PropertyOperation=\"%s\"", property);

    snprintf(template_file, sizeof(template_file), "%s/Notify_start.xml", template_dir);
    size = cat_n(out, cap, template_file, 6,
            "%TOPIC%", e->topic,
            "%UTC_TIME%", utctime,
            "%PROPERTY_OPERATION%", property_operation);
    if (size < 0)
        return -1;

    snprintf(template_file, sizeof(template_file), "%s/SimpleItem.xml", template_dir);
    for (i = -1; i < e->extra_sources_num; i++) {
        n = cat_n((out != NULL) ? out + size : NULL, (out != NULL) ? cap - size : 0, template_file, 4,
                "%NAME%", (i < 0) ? e->source_name : e->extra_sources[i].name,
                "%VALUE%", xml_text(source_value, sizeof(source_value),
                        (i < 0) ? e->source_value : e->extra_sources[i].value));
        if (n < 0)
            return -1;
        size += n;
    }

    snprintf(template_file, sizeof(template_file), "%s/Notify_end.xml", template_dir);
    n = cat_n((out != NULL) ? out + size : NULL, (out != NULL) ? cap - size : 0, template_file, 4,
            "%DATA_NAME%", e->data_name,
            "%DATA_VALUE%", xml_text(data_value, sizeof(data_value), value));
    if (n < 0)
        return -1;

    return size + n;
}

/* Loopback, "this network" (0/8), multicast and 255/8 */
static int is_refused_ipv4(uint32_t a)
{
    return ((a >> 24) == 127) || ((a >> 24) == 0) || ((a >> 28) == 0xe) || ((a >> 24) == 255);
}

/* Subscribe checks the callback host as text. Host names and other
 * spellings of an address are only resolved here, so check the result. */
static int is_refused_callback_addr(const struct sockaddr *sa)
{
    if (sa->sa_family == AF_INET)
        return is_refused_ipv4(ntohl(((const struct sockaddr_in *) sa)->sin_addr.s_addr));
    if (sa->sa_family == AF_INET6) {
        const struct in6_addr *a6 = &((const struct sockaddr_in6 *) sa)->sin6_addr;
        if (IN6_IS_ADDR_V4MAPPED(a6))
            return is_refused_ipv4(((uint32_t) a6->s6_addr[12] << 24) | ((uint32_t) a6->s6_addr[13] << 16) |
                                   ((uint32_t) a6->s6_addr[14] << 8) | a6->s6_addr[15]);
        return IN6_IS_ADDR_LOOPBACK(a6) || IN6_IS_ADDR_UNSPECIFIED(a6) || IN6_IS_ADDR_MULTICAST(a6);
    }
    return 1;
}

int send_notify(char *reference, int alarm_index, time_t e_time, char *property, char *value)
{
    char host[256];     /* bare host for getaddrinfo (no brackets) */
    char host_hdr[264]; /* Host header value: [addr] for IPv6, addr for IPv4 */
    char page[1024];
    char port_str[8];
    int port = 80;
    char header_fmt[] = "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/soap+xml\r\nContent-Length: %s\r\nConnection: close\r\n\r\n";
    char *header;
    char *message;
    int size;
    char size_string[8];
    char template_file[1024];
    int sockfd;
    char utctime[32];
    struct addrinfo hints, *res;
    struct timeval tv = { 10, 0 };
    const char *p;
    size_t hlen;

    to_iso_date(utctime, sizeof(utctime), e_time);

    if (strncmp("https", reference, 5) == 0)
        port = 443;

    /* Parse URL: skip scheme:// then handle IPv6 bracket notation */
    p = strstr(reference, "://");
    if (p == NULL) return -1;
    p += 3;

    if (*p == '[') {
        /* IPv6: http://[addr]:port/path */
        const char *close_bracket = strchr(p + 1, ']');
        if (close_bracket == NULL) return -1;
        hlen = (size_t)(close_bracket - p - 1);
        if (hlen >= sizeof(host)) hlen = sizeof(host) - 1;
        strncpy(host, p + 1, hlen);
        host[hlen] = '\0';
        p = close_bracket + 1;
        if (*p == ':') {
            port = (int)strtol(p + 1, NULL, 10);
            p = strchr(p + 1, '/');
        } else {
            p = strchr(p, '/');
        }
        snprintf(host_hdr, sizeof(host_hdr), "[%s]", host);
    } else {
        /* IPv4 or hostname: http://host:port/path */
        const char *colon = strchr(p, ':');
        const char *slash = strchr(p, '/');
        if (colon != NULL && (slash == NULL || colon < slash)) {
            hlen = (size_t)(colon - p);
            if (hlen >= sizeof(host)) hlen = sizeof(host) - 1;
            strncpy(host, p, hlen);
            host[hlen] = '\0';
            port = (int)strtol(colon + 1, NULL, 10);
            p = slash;
        } else {
            hlen = slash ? (size_t)(slash - p) : strlen(p);
            if (hlen >= sizeof(host)) hlen = sizeof(host) - 1;
            strncpy(host, p, hlen);
            host[hlen] = '\0';
            p = slash;
        }
        strncpy(host_hdr, host, sizeof(host_hdr) - 1);
        host_hdr[sizeof(host_hdr) - 1] = '\0';
    }
    strncpy(page, p ? p : "/", sizeof(page) - 1);
    page[sizeof(page) - 1] = '\0';
    if (page[0] == '\0') snprintf(page, sizeof(page), "%s", "/");

    snprintf(port_str, sizeof(port_str), "%d", port);

    log_debug("Sending notify message to %s - host %s - port %d - page %s",
              reference, host, port, page);
    log_debug("topic %s - UTC time %s - value %s",
              service_ctx.events[alarm_index].topic, utctime, value);

    /* Resolve host and connect -- AF_UNSPEC handles both IPv4 and IPv6 */
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0) {
        log_error("Cannot resolve callback host: %s", host);
        return -1;
    }
    if (is_refused_callback_addr(res->ai_addr)) {
        log_error("Callback host %s resolves to a refused address", host);
        freeaddrinfo(res);
        return -1;
    }

    sockfd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sockfd < 0) {
        log_error("Error opening socket");
        freeaddrinfo(res);
        return -2;
    }

    /* Bounds connect() and send() */
    setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(sockfd, res->ai_addr, res->ai_addrlen) != 0) {
        log_error("Connection failed to %s:%d", host, port);
        close(sockfd);
        freeaddrinfo(res);
        return -2;
    }
    freeaddrinfo(res);

    log_info("Sending Notify message.");
    snprintf(template_file, sizeof(template_file), "%s/Notify.xml", template_dir);
    if (EVENT_IS_DESCRIBED(&service_ctx.events[alarm_index])) {
        size = render_described_notify(NULL, 0, alarm_index, utctime, property, value);
        if (size < 0) {
            log_error("Unable to render the Notify message.");
            close(sockfd);
            return -3;
        }
    } else {
        size = cat(NULL, template_file, 12,
                "%TOPIC%", service_ctx.events[alarm_index].topic,
                "%UTC_TIME%", utctime,
                "%PROPERTY%", property,
                "%SOURCE_NAME%", service_ctx.events[alarm_index].source_name != NULL ? service_ctx.events[alarm_index].source_name : "",
                "%SOURCE_VALUE%", service_ctx.events[alarm_index].source_value != NULL ? service_ctx.events[alarm_index].source_value : "",
                "%VALUE%", value);
    }
    snprintf(size_string, sizeof(size_string), "%d", size);

    header = (char *) malloc((strlen(header_fmt) + strlen(page) + strlen(host_hdr) + strlen(size_string) + 4) * sizeof(char));
    if (header == NULL) {
        log_error("Malloc error.");
        close(sockfd);
        return -3;
    }
    snprintf(header, strlen(header_fmt) + strlen(page) + strlen(host_hdr) + strlen(size_string) + 4, header_fmt, page, host_hdr, size_string);

    message = (char *) malloc((size + strlen(header) + 1) * sizeof(char));
    if (message == NULL) {
        log_error("Malloc error.");
        free(header);
        close(sockfd);
        return -3;
    }

    snprintf(message, size + strlen(header) + 1, "%s", header);
    if (EVENT_IS_DESCRIBED(&service_ctx.events[alarm_index])) {
        render_described_notify(&message[strlen(header)], size + 1, alarm_index, utctime, property, value);
    } else {
        cat_n(&message[strlen(header)], size + 1, template_file, 12,
                "%TOPIC%", service_ctx.events[alarm_index].topic,
                "%UTC_TIME%", utctime,
                "%PROPERTY%", property,
                "%SOURCE_NAME%", service_ctx.events[alarm_index].source_name != NULL ? service_ctx.events[alarm_index].source_name : "",
                "%SOURCE_VALUE%", service_ctx.events[alarm_index].source_value != NULL ? service_ctx.events[alarm_index].source_value : "",
                "%VALUE%", value);
    }

    if (send(sockfd, message, strlen(message), 0) < 0) {
        log_error("Error sending Notify message.");
        free(header);
        free(message);
        close(sockfd);
        return -4;
    }

    free(header);
    free(message);
    log_info("Sent.");

    shutdown(sockfd, SHUT_RDWR);
    close(sockfd);

    return 0;
}

/* Queue a Notify for subscription sub_index: copy what it needs from the
 * shared memory. Call with the semaphore held. */
static void queue_notify(notify_job_t *jobs, int *n, int sub_index, int alarm_index, time_t e_time,
        char *property, const char *value)
{
    notify_job_t *job = &jobs[(*n)++];

    snprintf(job->reference, sizeof(job->reference), "%s", subs_evts->subscriptions[sub_index].reference);
    job->alarm_index = alarm_index;
    job->e_time = e_time;
    job->property = property;
    snprintf(job->value, sizeof(job->value), "%s", value);
}

/* Send the queued Notify messages. Call without the semaphore: a subscriber
 * that does not answer would otherwise block the CGI requests meanwhile. */
static void send_queued_notifies(notify_job_t *jobs, int n)
{
    int i;

    for (i = 0; i < n; i++)
        send_notify(jobs[i].reference, jobs[i].alarm_index, jobs[i].e_time, jobs[i].property, jobs[i].value);
}

/* Take the semaphore for a section that queues Notify messages.
 * notify_mutex keeps the two threads of the daemon apart from here to the end
 * of their sends: otherwise an old Initialized could follow a newer Changed.
 * The CGI requests do not take it, so a slow subscriber does not block them.
 * @return 0 on success, -1 on error: then do not call notify_section_end() */
static int notify_section_begin(void)
{
    pthread_mutex_lock(&notify_mutex);
    if (sem_memory_wait() != 0) {
        pthread_mutex_unlock(&notify_mutex);
        return -1;
    }
    return 0;
}

/* Release the semaphore, send the queued Notify messages and end the section */
static void notify_section_end(notify_job_t *jobs, int n)
{
    sem_memory_post();
    send_queued_notifies(jobs, n);
    pthread_mutex_unlock(&notify_mutex);
}

/* Queue the Notify messages with the initial values for subscription sub_index.
 * Call between notify_section_begin() and notify_section_end().
 * @return the number of queued messages, at most MAX_EVENTS */
int sync_events(int sub_index, notify_job_t *jobs)
{
    int i, n = 0;
    char value[8];
    time_t now;

    log_info("Synchronization requested");

    for (i = 0; (i < service_ctx.events_num) && (i < MAX_EVENTS); i++) {

        // Only properties have an initial state
        if (EVENT_IS_PROPERTY(&service_ctx.events[i]) &&
                is_topic_in_expression(subs_evts->subscriptions[sub_index].topic_expression, service_ctx.events[i].topic)) {

            if (access(service_ctx.events[i].input_file, F_OK) == 0)
                snprintf(value, sizeof(value), "%s", "true");
            else
                snprintf(value, sizeof(value), "%s", "false");

            // Semaphore is already ok
            if (subs_evts->subscriptions[sub_index].used == SUB_PUSH) {
                // Check if subscription is expired
                now = time(NULL);
                if (now > subs_evts->subscriptions[sub_index].expire) continue;

                queue_notify(jobs, &n, sub_index, i, now, "Initialized",
                        EVENT_IS_DESCRIBED(&service_ctx.events[i]) ? subs_evts->values[i].value : value);
            }
            log_debug("Event %d matches topic expression %s", i, subs_evts->subscriptions[sub_index].topic_expression);
        }
    }

    log_info("Synchronization done");
    return n;
}

void clean_expired_subscriptions()
{
    int i;
    time_t now;

    // Semaphore is already ok
    for(i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subs_evts->subscriptions[i].expire != 0) {
            // Check if subscription is expired
            now = time(NULL);
            if (now > subs_evts->subscriptions[i].expire) {
                memset(&subs_evts->subscriptions[i], '\0', sizeof(subscription_shm_t));
                log_info("Subscription %d is expired", i);
            }
        }
    }
}

void check_subscriptions_status()
{
    int i;
    char iso_str[21];

    // Semaphore is already ok
    for(i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if ((saved_subscriptions[i].used == SUB_UNUSED) && (subs_evts->subscriptions[i].used != saved_subscriptions[i].used)) {
            to_iso_date(iso_str, sizeof(iso_str), subs_evts->subscriptions[i].expire);
            log_info("Subscription %d created:", i);
            log_info("\tid:               %d", subs_evts->subscriptions[i].id);
            log_info("\treference:        %s", subs_evts->subscriptions[i].reference);
            log_info("\tused:             %d", subs_evts->subscriptions[i].used);
            log_info("\texpire:           %s", iso_str);
            log_info("\ttopic_expression: %s", subs_evts->subscriptions[i].topic_expression);
            log_info("\tpush_need_sync:   %d", subs_evts->subscriptions[i].push_need_sync);
        }
        if ((saved_subscriptions[i].used != SUB_UNUSED) && (subs_evts->subscriptions[i].used != saved_subscriptions[i].used)) {
            log_info("Subscription %d destroyed", i);
        }
    }
    memcpy(saved_subscriptions, subs_evts->subscriptions, sizeof(subscription_shm_t) * MAX_SUBSCRIPTIONS);
}

void *sync_events_thread(void *arg)
{
    int i, n;
    notify_job_t jobs[MAX_EVENTS];

    while (!exit_main) {
        // Sync all events
        for(i = 0; i < MAX_SUBSCRIPTIONS; i++) {
            n = 0;
            if (notify_section_begin() != 0)
                continue;
            if (subs_evts->subscriptions[i].push_need_sync == 1) {
                subs_evts->subscriptions[i].push_need_sync = 0;
                n = sync_events(i, jobs);
            }
            notify_section_end(jobs, n);
        }
        // Clean expired_subscriptions
        if (sem_memory_wait() == 0) {
            clean_expired_subscriptions();
            check_subscriptions_status();
            sem_memory_post();
        }
        usleep(500 * 1000);
    }
}

/* Read the value of described event i again. On a change store it and notify
 * the subscriptions whose topic expression matches. */
void described_event_update(int i)
{
    static int invalid[MAX_EVENTS];   // log an invalid file once, not on every poll
    const event_t *e = &service_ctx.events[i];
    event_value_shm_t *v = &subs_evts->values[i];
    event_entry_shm_t *q;
    char value[MAX_EVENT_VALUE];
    time_t now;
    int j, sub_count = 0;
    notify_job_t jobs[MAX_SUBSCRIPTIONS];
    int n = 0;

    if (read_event_value(e->input_file, value, sizeof(value)) != 0) {
        if (!invalid[i])
            log_error("Ignoring invalid content of %s", e->input_file);
        invalid[i] = 1;
        return;
    }
    invalid[i] = 0;

    // On failure the stored value stays old: the next read finds the change again
    if (notify_section_begin() != 0)
        return;
    if (strcmp(v->value, value) == 0) {
        notify_section_end(jobs, 0);
        return;
    }
    now = time(NULL);
    log_debug("Value of %s changed to \"%s\"", e->input_file, value);
    snprintf(v->value, sizeof(v->value), "%s", value);
    subs_evts->events[i].e_time = now;
    if (e->non_property) {
        // Write the entry before seq makes it visible to PullMessages
        q = &v->queue[(v->seq + 1) % EVENT_QUEUE_LEN];
        q->e_time = now;
        snprintf(q->value, sizeof(q->value), "%s", value);
        __sync_synchronize();
        v->seq++;
    }

    for (j = 0; j < MAX_SUBSCRIPTIONS; j++) {
        if ((subs_evts->subscriptions[j].used == SUB_UNUSED) || (now > subs_evts->subscriptions[j].expire) ||
                !is_topic_in_expression(subs_evts->subscriptions[j].topic_expression, e->topic))
            continue;
        sub_count++;
        if (subs_evts->subscriptions[j].used == SUB_PULL)
            subs_evts->events[i].pull_notify |= (1 << j);
        else
            queue_notify(jobs, &n, j, i, now, e->non_property ? NULL : "Changed", value);
    }
    notify_section_end(jobs, n);
    log_debug("%d notification subscriptions for %s file", sub_count, e->input_file);
}

int handle_inotify_events(int fd, char *dir)
{
    /* Some systems cannot read integer variables if they are not
       properly aligned. On other systems, incorrect alignment may
       decrease performance. Hence, the buffer used for reading from
       the inotify file descriptor should have the same alignment as
       struct inotify_event. */

    char buf[4096]__attribute__ ((aligned(__alignof__(struct inotify_event))));
    const struct inotify_event *event;
    ssize_t len;
    int i, j;
    int sub_count;
    int n;
    notify_job_t jobs[MAX_SUBSCRIPTIONS];
    char input_file[1024], value[8];
    time_t now;
    char *ptr;

    /* Loop while events can be read from inotify file descriptor. */
    for (;;) {
        /* Read some events. */

        len = read(fd, buf, sizeof(buf));
        if (len == -1 && errno != EAGAIN) {
            log_error("Error reading from inotify file descriptor");
            return -1;
        }

        /* If the nonblocking read() found no events to read, then
           it returns -1 with errno set to EAGAIN. In that case,
           we exit the loop. */
        if (len <= 0)
            break;

        /* Loop over all events in the buffer. */
        for (ptr = buf; ptr < buf + len;
                ptr += sizeof(struct inotify_event) + event->len) {

            event = (const struct inotify_event *) ptr;

            // Described events read their file again on every change of it
            if (((event->mask & IN_ISDIR) == 0) && (event->len)) {
                snprintf(input_file, sizeof(input_file), "%s/%s", dir, event->name);
                for (i = 0; i < service_ctx.events_num; i++) {
                    if (EVENT_IS_DESCRIBED(&service_ctx.events[i]) && (strcmp(service_ctx.events[i].input_file, input_file) == 0))
                        described_event_update(i);
                }
            }

            /* Print event type. */
            if (((event->mask & IN_CREATE) || (event->mask & IN_DELETE)) && ((event->mask & IN_ISDIR) == 0) && (event->len)) {
                snprintf(input_file, sizeof(input_file), "%s/%s", dir, event->name);
                if (event->mask & IN_CREATE) {
                    snprintf(value, sizeof(value), "%s", "true");
                    log_debug("File %s created", input_file);
                } else if (event->mask & IN_DELETE) {
                    snprintf(value, sizeof(value), "%s", "false");
                    log_debug("File %s deleted", input_file);
                }

                for (i = 0; i < service_ctx.events_num; i++) {
                    if (!EVENT_IS_DESCRIBED(&service_ctx.events[i]) && (strcmp(service_ctx.events[i].input_file, input_file) == 0)) {
                        now = time(NULL);
                        sub_count = 0;
                        n = 0;
                        if (notify_section_begin() != 0)
                            continue;
                        subs_evts->events[i].e_time = now;
                        if (event->mask & IN_CREATE) {
                            subs_evts->events[i].is_on = 1;
                        } else if (event->mask & IN_DELETE) {
                            subs_evts->events[i].is_on = 0;
                        }

                        for(j = 0; j < MAX_SUBSCRIPTIONS; j++) {
                            if (subs_evts->subscriptions[j].used == SUB_PULL) {
                                // Check if subscription is expired
                                if (now > subs_evts->subscriptions[j].expire) continue;
                                if (is_topic_in_expression(subs_evts->subscriptions[j].topic_expression, service_ctx.events[i].topic)) {
                                    sub_count++;
                                    subs_evts->events[i].pull_notify |= (1 << j);
                                    log_debug("Event %d matches topic expression %s", i, subs_evts->subscriptions[j].topic_expression);
                                }
                            } else if (subs_evts->subscriptions[j].used == SUB_PUSH) {
                                // Check if subscription is expired
                                if (now > subs_evts->subscriptions[j].expire) continue;
                                sub_count++;
                                queue_notify(jobs, &n, j, i, subs_evts->events[i].e_time, "Changed", value);
                            }
                        }
                        notify_section_end(jobs, n);
                        log_debug("%d notification subscriptions for %s file", sub_count, service_ctx.events[i].input_file);
                    }
                }
            }
        }
    }
}

void print_usage(char *progname)
{
    fprintf(stderr, "\nUsage: %s [-c CONF_FILE] [-p PID_FILE] [-t TEMPLATE_DIR] [-f] [-d LEVEL]\n\n", progname);
    fprintf(stderr, "\t-c CONF_FILE, --conf_file CONF_FILE\n");
    fprintf(stderr, "\t\tpath of the configuration file\n");
    fprintf(stderr, "\t-p PID_FILE, --pid_file PID_FILE\n");
    fprintf(stderr, "\t\tpid file\n");
    fprintf(stderr, "\t-t TEMPLATE_DIR, --template_dir TEMPLATE_DIR\n");
    fprintf(stderr, "\t\ttemplate directory (default: %s)\n", DEFAULT_TEMPLATE_DIR);
    fprintf(stderr, "\t-f, --foreground\n");
    fprintf(stderr, "\t\tdon't daemonize\n");
    fprintf(stderr, "\t-d LEVEL, --debug LEVEL\n");
    fprintf(stderr, "\t\tenable debug with LEVEL = 0..5 (default 0 = log fatal errors)\n");
    fprintf(stderr, "\t-h, --help\n");
    fprintf(stderr, "\t\tprint this help\n");
}

int main(int argc, char **argv)  {

    int errno;
    char *endptr;
    int c, i, j, ret, itmp;
    char pid_file[1024];
    int foreground;

    int fd = -1;
    int wd, poll_num;
    nfds_t nfds;
    struct pollfd fds[1];

    int acc;

    time_t now;
    int sub_count;
    int n;
    notify_job_t jobs[MAX_SUBSCRIPTIONS];

    conf_file = (char *) malloc((strlen(DEFAULT_CONF_FILE) + 1) * sizeof(char));
    snprintf(conf_file, strlen(DEFAULT_CONF_FILE) + 1, "%s", DEFAULT_CONF_FILE);
    if (access(conf_file, F_OK) == -1) {
        free(conf_file);
        conf_file = (char *) malloc((strlen(DEFAULT_JSON_CONF_FILE) + 1) * sizeof(char));
        snprintf(conf_file, strlen(DEFAULT_JSON_CONF_FILE) + 1, "%s", DEFAULT_JSON_CONF_FILE);
    }

    snprintf(pid_file, sizeof(pid_file), "%s", DEFAULT_PID_FILE);
    snprintf(template_dir, sizeof(template_dir), "%s", DEFAULT_TEMPLATE_DIR);
    foreground = 0;
    debug = 5;

    while (1) {
        static struct option long_options[] =
        {
            {"conf_file",  required_argument, 0, 'c'},
            {"pid_file",  required_argument, 0, 'p'},
            {"template_dir",  required_argument, 0, 't'},
            {"foreground",  no_argument, 0, 'f'},
            {"debug",  required_argument, 0, 'd'},
            {"help",  no_argument, 0, 'h'},
            {0, 0, 0, 0}
        };
        /* getopt_long stores the option index here. */
        int option_index = 0;

        c = getopt_long (argc, argv, "c:p:t:fd:h",
                         long_options, &option_index);

        /* Detect the end of the options. */
        if (c == -1)
            break;

        switch (c) {
        case 'c':
            /* Check for various possible errors */
            if (strlen(optarg) < MAX_LEN - 1) {
                free(conf_file);
                conf_file = (char *) malloc((strlen(optarg) + 1) * sizeof(char));
                snprintf(conf_file, strlen(optarg) + 1, "%s", optarg);
            } else {
                print_usage(argv[0]);
                exit(EXIT_FAILURE);
            }
            break;

        case 'p':
            if (strlen(optarg) < 1024)
                snprintf(pid_file, sizeof(pid_file), "%s", optarg);
            break;

        case 't':
            if (strlen(optarg) < sizeof(template_dir))
                snprintf(template_dir, sizeof(template_dir), "%s", optarg);
            break;

        case 'f':
            foreground = 1;
            break;

        case 'd':
            debug = strtol(optarg, &endptr, 10);

            /* Check for various possible errors */
            if ((errno == ERANGE && (debug == LONG_MAX || debug == LONG_MIN)) || (errno != 0 && debug == 0)) {
                print_usage(argv[0]);
                exit(EXIT_FAILURE);
            }
            if (endptr == optarg) {
                print_usage(argv[0]);
                exit(EXIT_FAILURE);
            }

            if ((debug < LOG_TRACE) || (debug > LOG_FATAL)) {
                print_usage(argv[0]);
                exit(EXIT_FAILURE);
            }
            debug = 5 - debug;
            break;

        case 'h':
            print_usage(argv[0]);
            exit(EXIT_SUCCESS);
            break;

        case '?':
            /* getopt_long already printed an error message. */
            break;

        default:
            print_usage(argv[0]);
            exit(EXIT_SUCCESS);
        }
    }

    // Set signal handler
    signal(SIGTERM, signal_handler);
    signal(SIGINT, signal_handler);
    signal(SIGUSR1, signal_handler);

    if (foreground == 0) {
        ret = daemonize(0);
        if (ret) {
            fprintf(stderr, "Error starting daemon.\n");
            exit(EXIT_FAILURE);
        }
    } else {
        fprintf(stderr, "Don't daemonize\n");
    }

    if (conf_file[0] == '\0') {
        print_usage(argv[0]);
        free(conf_file);
        exit(EXIT_SUCCESS);
    }
    if (strlen(conf_file) <= 5) {
        print_usage(argv[0]);
        free(conf_file);
        exit(EXIT_SUCCESS);
    }

    // Open file log
    fLog = fopen(DEFAULT_LOG_FILE, "w");
    if (fLog == NULL) {
        fprintf(stderr, "Unable to open log file %s\n", DEFAULT_LOG_FILE);
        exit(EXIT_FAILURE);
    }
    log_add_fp(fLog, debug);
    log_set_level(debug);
    if (foreground == 0)
        log_set_quiet(1);
    log_info("Starting program.");

    log_debug("pid_file = %s", pid_file);

    // Checking pid file
    if (check_pid(pid_file) == 1) {
        log_fatal("Program is already running.\n");
        fclose(fLog);
        exit(EXIT_FAILURE);
    }
    if (create_pid(pid_file) < 0) {
        log_fatal("Error creating pid file %s\n", pid_file);
        fclose(fLog);
        exit(EXIT_FAILURE);
    }

    // Read configuration file
    log_info("Processing configuration file %s...", conf_file);
    if (strcasecmp(".json", &conf_file[strlen(conf_file) - 5]) == 0) {
        itmp = process_json_conf_file(conf_file);
    } else {
        itmp = process_conf_file(conf_file);
    }
    if (itmp == -1) {
        log_fatal("Unable to find configuration file %s", conf_file);
        fclose(fLog);
        free(conf_file);
        exit(EXIT_FAILURE);
    } else if (itmp < -1) {
        log_fatal("Wrong syntax in configuration file %s", conf_file);
        fclose(fLog);
        free(conf_file);
        exit(EXIT_FAILURE);
    }
    log_info("Completed.");

    // Check if template_dir exists
    if (access(template_dir, F_OK ) != -1) {
        // file exists
        DIR *dirptr;
        if ((dirptr = opendir(template_dir)) != NULL) {
            closedir (dirptr);
        } else {
            log_fatal("Unable to open directory %s", template_dir);
            fclose(fLog);
            free(conf_file);
            exit(EXIT_FAILURE);
        }
    } else {
        log_fatal("Unable to open directory %s", template_dir);
        fclose(fLog);
        free(conf_file);
        exit(EXIT_FAILURE);
    }

    // Check if INOTIFY_DIR exists
    if (access(INOTIFY_DIR, F_OK ) != -1) {
        // file exists
        DIR *dirptr;
        if ((dirptr = opendir(INOTIFY_DIR)) != NULL) {
            closedir (dirptr);
        } else {
            log_fatal("Unable to open directory %s", INOTIFY_DIR);
            fclose(fLog);
            free(conf_file);
            exit(EXIT_FAILURE);
        }
    } else {
        log_fatal("Unable to open directory %s", INOTIFY_DIR);
        fclose(fLog);
        free(conf_file);
        exit(EXIT_FAILURE);
    }

    // Open shared memory
    subs_evts = (shm_t *) create_shared_memory(1);
    if (subs_evts == NULL) {
        log_fatal("Unable to create shared memory.");
        unlink(pid_file);
        fclose(fLog);
        exit(EXIT_FAILURE);
    }
    if (sem_memory_wait() != 0) {
        log_fatal("Unable to lock shared memory.");
        destroy_shared_memory(subs_evts, 1);
        unlink(pid_file);
        fclose(fLog);
        exit(EXIT_FAILURE);
    }
    memset(subs_evts, '\0', sizeof(shm_t));
    sem_memory_post();

    // Log events
    for (i = 0; i < service_ctx.events_num; i++) {
        log_debug("%d: %s", i, service_ctx.events[i].input_file);
    }

    // Create the file descriptor for accessing the inotify API
    fd = inotify_init1(IN_NONBLOCK);
    if (fd == -1) {
        if (errno == ENOSYS) {
            log_error("inotify interface not implemented, try poll strategy");
        } else {
            log_fatal("Unable to init inotify interface");
            destroy_shared_memory(subs_evts, 1);
            unlink(pid_file);
            fclose(fLog);
            exit(EXIT_FAILURE);
        }
    }

    if (fd != -1) {
        // Mark directory for events
        // - file was created
        // - file was deleted
        // - file was written or renamed (described events)
        wd = inotify_add_watch(fd, INOTIFY_DIR, IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM);
        if (wd == -1) {
            log_fatal("Cannot watch '%s': %s\n", INOTIFY_DIR, strerror(errno));
            close(fd);
            destroy_shared_memory(subs_evts, 1);
            unlink(pid_file);
            fclose(fLog);
            exit(EXIT_FAILURE);
        }

        // Prepare for polling
        nfds = 1;
        fds[0].fd = fd; // Inotify input
        fds[0].events = POLLIN;
    }

    // Current values of the described events, without messages. After the
    // watch starts, so that no change gets lost. On failure the values stay
    // empty until the files change.
    if (sem_memory_wait() == 0) {
        for (i = 0; i < service_ctx.events_num; i++) {
            if (EVENT_IS_DESCRIBED(&service_ctx.events[i]) &&
                    (read_event_value(service_ctx.events[i].input_file, subs_evts->values[i].value, MAX_EVENT_VALUE) != 0))
                log_error("Ignoring invalid content of %s", service_ctx.events[i].input_file);
        }
        sem_memory_post();
    }

    // Create thread to monitor subscriptions->push_need_sync
    pthread_t sync_events_pthread;
    pthread_create(&sync_events_pthread, NULL, sync_events_thread, NULL);
    pthread_detach(sync_events_pthread);

    // Wait for events
    log_info("Listening for events.");
    while (!exit_main) {

        // Check if new events are fired
        if (fd != -1) {
            poll_num = poll(fds, nfds, -1);
            if (poll_num == -1) {
                if (errno == EINTR)
                    continue;
                log_error("Error in poll");
                sleep(1);
            }

            if (poll_num > 0) {
                if (fds[0].revents & POLLIN) {

                    // Inotify events are available
                    handle_inotify_events(fd, INOTIFY_DIR);
                }
            }
        } else { // Inotify interface is not available
            for (i = 0; i < service_ctx.events_num; i++) {
                if (EVENT_IS_DESCRIBED(&service_ctx.events[i])) {
                    described_event_update(i);
                    continue;
                }
                acc = access(service_ctx.events[i].input_file, F_OK);

                if ((subs_evts->events[i].is_on != ALARM_ON) && (acc == 0)) {
                    now = time(NULL);
                    sub_count = 0;
                    n = 0;
                    log_info("File %s created", service_ctx.events[i].input_file);

                    // On failure is_on stays old: the next poll tries again
                    if (notify_section_begin() != 0)
                        continue;
                    subs_evts->events[i].e_time = now;
                    subs_evts->events[i].is_on = ALARM_ON;

                    for(j = 0; j < MAX_SUBSCRIPTIONS; j++) {
                        if (subs_evts->subscriptions[j].used == SUB_PULL) {
                            // Check if subscription is expired
                            if (now > subs_evts->subscriptions[j].expire) continue;
                            if (is_topic_in_expression(subs_evts->subscriptions[j].topic_expression, service_ctx.events[i].topic)) {
                                sub_count++;
                                subs_evts->events[i].pull_notify |= (1 << j);
                                log_debug("Event %d matches topic expression %s", i, subs_evts->subscriptions[j].topic_expression);
                            }
                        } else if (subs_evts->subscriptions[j].used == SUB_PUSH) {
                            // Check if subscription is expired
                            if (now > subs_evts->subscriptions[j].expire) continue;
                            sub_count++;
                            queue_notify(jobs, &n, j, i, subs_evts->events[i].e_time, "Changed", "true");
                        }
                    }
                    notify_section_end(jobs, n);
                    log_debug("%d notification subscriptions for %s file", sub_count, service_ctx.events[i].input_file);

                } else if ((subs_evts->events[i].is_on != ALARM_OFF) && (acc != 0)) {
                    now = time(NULL);
                    sub_count = 0;
                    n = 0;
                    log_info("File %s deleted", service_ctx.events[i].input_file);

                    // On failure is_on stays old: the next poll tries again
                    if (notify_section_begin() != 0)
                        continue;
                    subs_evts->events[i].e_time = now;
                    subs_evts->events[i].is_on = ALARM_OFF;

                    for(j = 0; j < MAX_SUBSCRIPTIONS; j++) {
                        if (subs_evts->subscriptions[j].used == SUB_PULL) {
                            // Check if subscription is expired
                            if (now > subs_evts->subscriptions[j].expire) continue;
                            if (is_topic_in_expression(subs_evts->subscriptions[j].topic_expression, service_ctx.events[i].topic)) {
                                sub_count++;
                                subs_evts->events[i].pull_notify |= (1 << j);
                                log_debug("Event %d matches topic expression %s", i, subs_evts->subscriptions[j].topic_expression);
                            }
                        } else if (subs_evts->subscriptions[j].used == SUB_PUSH) {
                            // Check if subscription is expired
                            if (now > subs_evts->subscriptions[j].expire) continue;
                            sub_count++;
                            queue_notify(jobs, &n, j, i, subs_evts->events[i].e_time, "Changed", "false");
                        }
                    }
                    notify_section_end(jobs, n);
                    log_debug("%d notification subscriptions for %s file", sub_count, service_ctx.events[i].input_file);
                }
            }

            usleep(100000);
        }
    }

    log_info("Listening for events stopped.");

    // Close inotify file descriptor
    if (fd != -1)
        close(fd);

    destroy_shared_memory(subs_evts, 1);

    unlink(pid_file);
    log_info("Terminating program.");

    fclose(fLog);

    free_conf_file();
    free(conf_file);

    return 0;
}
