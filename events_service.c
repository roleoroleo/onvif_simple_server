/*
 * Copyright (c) 2026 roleo.
 * Copyright (c) 2025 Thingino project.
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
#include <time.h>
#include <errno.h>
#include <limits.h>

#include "events_service.h"
#include "fault.h"
#include "utils.h"
#include "log.h"
#include "ezxml_wrapper.h"
#include "onvif_simple_server.h"

extern service_context_t service_ctx;

shm_t *subs_evts;

/* Maximum subscription lifetime: 24 hours. Prevents slot exhaustion
 * by clients requesting arbitrarily long termination times. */
#define MAX_SUBSCRIPTION_SEC 86400

/* Maximum PullMessages poll interval: 60 seconds. Prevents worker-thread
 * exhaustion by clients supplying an unbounded <Timeout> value. */
#define MAX_PULLMESSAGES_TIMEOUT_SEC 60

/* Returned when the semaphore of the shared memory cannot be taken */
#define LOCK_FAILED -10

/**
 * Take the semaphore of the shared memory. On failure close the shared
 * memory and answer with a fault: the caller must only return LOCK_FAILED.
 * The semaphore is not released then: it was not taken.
 * @param subs_evts The shared memory
 * @return 0 on success, -1 on error
 */
static int lock_shared_memory(shm_t *subs_evts)
{
    if (sem_memory_wait() == 0)
        return 0;
    destroy_shared_memory((void *) subs_evts, 0);
    send_action_failed_fault("events_service", LOCK_FAILED);
    return -1;
}

int events_get_service_capabilities()
{
    char ebasesubscription[8], epullpoint[8], emaxpullpoints[4];

    if ((service_ctx.events_enable == EVENTS_PULLPOINT) || (service_ctx.events_enable == EVENTS_BOTH)) {
        snprintf(epullpoint, sizeof(epullpoint), "%s", "true");
    } else {
        snprintf(epullpoint, sizeof(epullpoint), "%s", "false");
    }
    if ((service_ctx.events_enable == EVENTS_BASESUBSCRIPTION) || (service_ctx.events_enable == EVENTS_BOTH)) {
        snprintf(ebasesubscription, sizeof(ebasesubscription), "%s", "true");
    } else {
        snprintf(ebasesubscription, sizeof(ebasesubscription), "%s", "false");
    }
    snprintf(emaxpullpoints, sizeof(emaxpullpoints), "%d", MAX_SUBSCRIPTIONS);

    long size = cat(NULL, "events_service_files/GetServiceCapabilities.xml", 6,
            "%EVENTS_BASESUBSCRIPTION%", ebasesubscription,
            "%EVENTS_PULLPOINT%", epullpoint,
            "%MAX_PULLPOINTS%", emaxpullpoints);

    output_http_headers(size);

    return cat("stdout", "events_service_files/GetServiceCapabilities.xml", 6,
            "%EVENTS_BASESUBSCRIPTION%", ebasesubscription,
            "%EVENTS_PULLPOINT%", epullpoint,
            "%MAX_PULLPOINTS%", emaxpullpoints);
}

int events_create_pull_point_subscription()
{
    const char *element;
    const char *itt;
    const char *te;
    const char *mc;
    time_t now, expire_time;
    char iso_str[21];
    char iso_str_2[21];
    int i, subscription_id, sub_index;

    char events_service_address[MAX_LEN];
    topic_expressions_t *topic_expression;

    log_info("CreatePullPointSubscription received");

    // TopicExpression filter is supported
    element = get_element("Filter", "Body");
    if (element == NULL) {
        te = NULL;
        mc = NULL;
    } else {
        te = get_element("TopicExpression", "Body");
        mc = get_element("MessageContent", "Body");
    }

    time(&now);
    itt = get_element("InitialTerminationTime", "Body");
    if (itt == NULL) {
        // Use NotificationProducer termination time = 1 minute
        expire_time = now + 60;
    } else {
        if (strncmp("PT", itt, 2) == 0) {
            expire_time = now + interval2sec(itt);
        } else {
            expire_time = from_iso_date(itt);
        }
    }
    if (expire_time > now + MAX_SUBSCRIPTION_SEC)
        expire_time = now + MAX_SUBSCRIPTION_SEC;

    subs_evts = (shm_t *) create_shared_memory(0);
    if (subs_evts == NULL) {
        log_error("No shared memory found, is onvif_notify_server running?");
        send_fault("events_service", "Receiver", "wsntw:UnableToCreatePullPointFault", "wsntw:UnableToCreatePullPointFault", "Unable to create pull point", "");
        return -3;
    }
    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    subscription_id = 0;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subscription_id < subs_evts->subscriptions[i].id) {
            subscription_id = subs_evts->subscriptions[i].id;
        }
    }
    subscription_id = (subscription_id == 65535) ? 1 : subscription_id + 1;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subs_evts->subscriptions[i].used == SUB_UNUSED) {
            subs_evts->subscriptions[i].id = subscription_id;
            memset(subs_evts->subscriptions[i].reference, '\0', CONSUMER_REFERENCE_MAX_SIZE);
            subs_evts->subscriptions[i].used = SUB_PULL;
            subs_evts->subscriptions[i].expire = expire_time;
            subs_evts->subscriptions[i].topic_expression[0] = '\0';
            if ((te != NULL) && (te[0] != '\0')) {
                if (strlen(te) < sizeof(subs_evts->subscriptions[i].topic_expression) - 1) {
                    snprintf(subs_evts->subscriptions[i].topic_expression, sizeof(subs_evts->subscriptions[i].topic_expression), "%s", te);
                }
            }
            break;
        }
    }
    sub_index = i;
    if (sub_index == MAX_SUBSCRIPTIONS) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        log_error("Reached the maximum number of subscriptions");
        send_fault("events_service", "Receiver", "wsntw:SubscribeCreationFailedFault", "wsntw:SubscribeCreationFailedFault", "Subscribe creation failed fault", "");
        return -4;
    }

    // Force notification with Property "Initialized". In the same locked
    // section: a subscription exists only once it is complete.
    for (i = 0; (i < service_ctx.events_num) && (i < MAX_EVENTS); i++) {
        if (!EVENT_IS_PROPERTY(&service_ctx.events[i])) {
            // No initial state: the subscription gets the changes from now on
            subs_evts->events[i].pull_send_initialized &= ~(1 << sub_index);
            subs_evts->events[i].pull_notify &= ~(1 << sub_index);
            subs_evts->values[i].pull_seq[sub_index] = subs_evts->values[i].seq;
        } else if ((service_ctx.events[i].topic != NULL) &&
                (is_topic_in_expression(subs_evts->subscriptions[sub_index].topic_expression, service_ctx.events[i].topic))) {

            subs_evts->events[i].pull_send_initialized |= (1 << sub_index);
            subs_evts->events[i].pull_notify |= (1 << sub_index);
            log_debug("Event %d matches topic expression %s", i, subs_evts->subscriptions[sub_index].topic_expression);
        } else {
            // The slot's previous owner may have left this property pending
            subs_evts->events[i].pull_send_initialized &= ~(1 << sub_index);
            subs_evts->events[i].pull_notify &= ~(1 << sub_index);
        }
    }
    sem_memory_post();
    destroy_shared_memory((void *) subs_evts, 0);

    snprintf(events_service_address, sizeof(events_service_address), "%s/onvif/events_service?sub=%d", service_ctx.base_url, subscription_id);

    to_iso_date(iso_str, sizeof(iso_str), now);
    to_iso_date(iso_str_2, sizeof(iso_str_2), expire_time);

    log_debug("Subscription data: expire %s - subscription id %d", iso_str_2, subscription_id);

    long size = cat(NULL, "events_service_files/CreatePullPointSubscription.xml", 6,
        "%ADDRESS%", events_service_address,
        "%CURRENT_TIME%", iso_str,
        "%TERMINATION_TIME%", iso_str_2);

    output_http_headers(size);

    return cat("stdout", "events_service_files/CreatePullPointSubscription.xml", 6,
        "%ADDRESS%", events_service_address,
        "%CURRENT_TIME%", iso_str,
        "%TERMINATION_TIME%", iso_str_2);
}

typedef struct {
    int event;
    const char *property;   // PropertyOperation, NULL for a non-property event
    time_t time;
    char value[MAX_EVENT_VALUE];
} pull_message_t;

static long render_pull_message(char *dest, const pull_message_t *m)
{
    const event_t *e = &service_ctx.events[m->event];
    const char *source_type, *data_name, *data_type;
    char utc_time[21];
    char property[48];
    char source_value[6 * MAX_DESC_VALUE + 1];
    char value[6 * MAX_EVENT_VALUE];
    long size;
    int i;

    to_iso_date(utc_time, sizeof(utc_time), m->time);
    property[0] = '\0';
    if (m->property != NULL)
        snprintf(property, sizeof(property), " PropertyOperation=\"%s\"", m->property);
    get_event_description(e, &source_type, &data_name, &data_type);

    size = cat(dest, "events_service_files/PullMessages_message_start.xml", 6,
        "%TOPIC%", e->topic,
        "%UTC_TIME%", utc_time,
        "%PROPERTY_OPERATION%", property);
    if (EVENT_IS_DESCRIBED(e)) {
        size += cat(dest, "events_service_files/SimpleItem.xml", 4,
            "%NAME%", e->source_name,
            "%VALUE%", xml_text(source_value, sizeof(source_value), e->source_value));
        for (i = 0; i < e->extra_sources_num; i++) {
            size += cat(dest, "events_service_files/SimpleItem.xml", 4,
                "%NAME%", e->extra_sources[i].name,
                "%VALUE%", xml_text(source_value, sizeof(source_value), e->extra_sources[i].value));
        }
        xml_text(value, sizeof(value), m->value);
    } else {
        size += cat(dest, "events_service_files/SimpleItem.xml", 4,
            "%NAME%", e->source_name != NULL ? e->source_name : "",
            "%VALUE%", e->source_value != NULL ? e->source_value : "");
        snprintf(value, sizeof(value), "%s", m->value);
    }
    size += cat(dest, "events_service_files/PullMessages_message_end.xml", 4,
        "%DATA_NAME%", data_name,
        "%DATA_VALUE%", value);

    return size;
}

/* Collect up to limit pending messages of a pull subscription and mark them sent.
 * The semaphore must be held. */
static int collect_pull_messages(shm_t *subs_evts, int sub_index, int limit, time_t now, pull_message_t *msgs)
{
    const event_t *e;
    event_value_shm_t *v;
    event_entry_shm_t *q;
    uint32_t bit = 1 << sub_index;
    uint32_t seq;
    int i, n = 0;

    for (i = 0; (i < service_ctx.events_num) && (i < MAX_EVENTS) && (n < limit); i++) {
        if (!(subs_evts->events[i].pull_notify & bit))
            continue;
        e = &service_ctx.events[i];

        if (!EVENT_IS_PROPERTY(e)) {
            // Every change is a message of its own
            v = &subs_evts->values[i];
            seq = v->seq;
            // The daemon writes an entry before it counts it in seq
            __sync_synchronize();
            if (seq - v->pull_seq[sub_index] > EVENT_QUEUE_LEN) {
                log_warn("Pull subscription %d lost %u changes of event %d", sub_index,
                        seq - v->pull_seq[sub_index] - EVENT_QUEUE_LEN, i);
                v->pull_seq[sub_index] = seq - EVENT_QUEUE_LEN;
            }
            while ((n < limit) && (v->pull_seq[sub_index] != seq)) {
                v->pull_seq[sub_index]++;
                q = &v->queue[v->pull_seq[sub_index] % EVENT_QUEUE_LEN];
                msgs[n].event = i;
                msgs[n].property = NULL;
                msgs[n].time = q->e_time;
                snprintf(msgs[n].value, sizeof(msgs[n].value), "%s", q->value);
                n++;
            }
            if (v->pull_seq[sub_index] == v->seq)
                subs_evts->events[i].pull_notify &= ~bit;
            continue;
        }

        msgs[n].event = i;
        if (subs_evts->events[i].pull_send_initialized & bit) {
            msgs[n].property = "Initialized";
            msgs[n].time = now;
        } else {
            msgs[n].property = "Changed";
            msgs[n].time = subs_evts->events[i].e_time;
        }
        if (EVENT_IS_DESCRIBED(e)) {
            snprintf(msgs[n].value, sizeof(msgs[n].value), "%s", subs_evts->values[i].value);
        } else if ((e->topic != NULL) && (strcmp("tns1:Device/Trigger/Relay", e->topic) == 0)) {
            snprintf(msgs[n].value, sizeof(msgs[n].value), "%s", subs_evts->events[i].is_on ? "active" : "inactive");
        } else {
            snprintf(msgs[n].value, sizeof(msgs[n].value), "%s", subs_evts->events[i].is_on ? "true" : "false");
        }
        subs_evts->events[i].pull_send_initialized &= ~bit;
        subs_evts->events[i].pull_notify &= ~bit;
        n++;
    }

    return n;
}

int events_pull_messages()
{
    const char *timeout;
    const char *message_limit;
    int limit, count;
    time_t now, previous_expire_time, expire_time;
    struct timespec start, ts;
    char iso_str[21];
    char iso_str_2[21];

    int qs_size;
    char *qs_string;
    char *sub_id_s;
    int sub_id, sub_index;

    int at_least_one_message;
    int i, c;
    char *endptr;
    pull_message_t msgs[MAX_EVENTS];
    char dest_a[] = "stdout";
    char *dest;
    long size, total_size;

    // Initialize subs_evts to NULL to prevent crashes in error paths
    subs_evts = NULL;

    // Subscription manager replies to address %s/onvif/events_service?sub=%d
    log_info("PullMessages request received");

    // Get parameters from query string
    get_from_query_string(&qs_string, &qs_size, "sub");
    if ((qs_size == -1) || (qs_string == NULL)) {
        log_error("No sub parameter in query string for PullMessages method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -1;
    }
    sub_id_s = (char *) malloc((qs_size + 1) * sizeof(char));
    memset(sub_id_s, '\0', qs_size + 1);
    strncpy(sub_id_s, qs_string, qs_size);
    sub_id = atoi(sub_id_s);
    free(sub_id_s);
    if ((sub_id <= 0) || (sub_id > 65535)) {
        log_error("sub index out of range for PullMessages method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -2;
    }

    // Get parameters from xml content
    timeout = get_element("Timeout", "Body");
    if (timeout == NULL) {
        log_error("No Timeout element for PullMessages method");
        send_action_failed_fault("events_service", -3);
        return -3;
    }

    message_limit = get_element("MessageLimit", "Body");
    if (message_limit == NULL) {
        log_error("No MessageLimit element for PullMessages method");
        send_action_failed_fault("events_service", -4);
        return -4;
    }

    limit = strtol(message_limit, &endptr, 10);
    /* Check for various possible errors */
    if ((errno == ERANGE && (limit == LONG_MAX || limit == LONG_MIN)) || (errno != 0 && limit == 0)) {
        log_error("Wrong MessageLimit value for PullMessages method");
        send_action_failed_fault("events_service", -5);
        return -5;
    }

    int timeout_sec = interval2sec(timeout);
    if (timeout_sec > MAX_PULLMESSAGES_TIMEOUT_SEC) {
        char max_timeout_s[16], max_limit_s[8];
        snprintf(max_timeout_s, sizeof(max_timeout_s), "PT%dS", MAX_PULLMESSAGES_TIMEOUT_SEC);
        snprintf(max_limit_s, sizeof(max_limit_s), "%d", MAX_EVENTS);
        log_error("PullMessages Timeout %d sec exceeds device maximum %d sec",
                  timeout_sec, MAX_PULLMESSAGES_TIMEOUT_SEC);
        send_pull_messages_fault(max_timeout_s, max_limit_s);
        return -9;
    }
    if (limit > MAX_EVENTS)
        limit = MAX_EVENTS;
    log_debug("Pull message request with timeout %d seconds and message limit %d", timeout_sec, limit);

    subs_evts = (shm_t *) create_shared_memory(0);
    if (subs_evts == NULL) {
        log_error("No shared memory found, is onvif_notify_server running?");
        send_action_failed_fault("events_service", -6);
        return -6;
    }

    // Find subscription index
    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    sub_index = -1;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subs_evts->subscriptions[i].id == sub_id) {
            sub_index = i;
            break;
        }
    }
    if ((sub_index < 0) || (sub_index >= MAX_SUBSCRIPTIONS)) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        log_error("Sub index out of range for PullMessages method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -7;
    }

    if (subs_evts->subscriptions[sub_index].used != SUB_PULL) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        log_error("This subscription is not a Real-time Pull-Point Notification Interface");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -8;
    }

    // Set temporary termination time += 10 to avoid termination during this function.
    // Only extend it: if a later lock fails, the subscription keeps at least its old one.
    time(&now);
    previous_expire_time = subs_evts->subscriptions[sub_index].expire;
    if (previous_expire_time < now + timeout_sec + 10)
        subs_evts->subscriptions[sub_index].expire = now + timeout_sec + 10;
    sem_memory_post();

    // Check if at least 1 message was triggered
    // or SetSynchronizationPoint request is received
    // The monotonic clock keeps a wall clock step from changing the wait
    clock_gettime(CLOCK_MONOTONIC, &start);
    ts = start;
    at_least_one_message = 0;
    while ((at_least_one_message == 0) && (ts.tv_sec - start.tv_sec <= timeout_sec)) {
        for (i = 0; (i < service_ctx.events_num) && (i < MAX_EVENTS); i++) {
            if (lock_shared_memory(subs_evts) != 0)
                return LOCK_FAILED;
            if (subs_evts->events[i].pull_notify & (1 << sub_index)) {
                at_least_one_message = 1;
                sem_memory_post();
                break;
            }
            sem_memory_post();
        }
        if (at_least_one_message == 1) {
            break;
        }
        usleep(100000);
        clock_gettime(CLOCK_MONOTONIC, &ts);
    }

    // Set correct termination time
    time(&now);
    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    if (previous_expire_time > now + timeout_sec) {
        subs_evts->subscriptions[sub_index].expire = previous_expire_time;
    } else {
        subs_evts->subscriptions[sub_index].expire = now + timeout_sec;
    }
    expire_time = subs_evts->subscriptions[sub_index].expire;
    sem_memory_post();
    to_iso_date(iso_str, sizeof(iso_str), now);
    to_iso_date(iso_str_2, sizeof(iso_str_2), expire_time);

    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    count = collect_pull_messages(subs_evts, sub_index, limit, now, msgs);
    sem_memory_post();
    destroy_shared_memory((void *) subs_evts, 0);

    // We need 1st step to evaluate content length
    for (c = 0; c < 2; c++) {
        if (c == 0) {
            dest = NULL;
        } else {
            dest = dest_a;
            output_http_headers(total_size);
        }

        size = cat(dest, "events_service_files/PullMessages_1.xml", 4,
                    "%CURRENT_TIME%", iso_str,
                    "%TERMINATION_TIME%", iso_str_2);
        if (c == 0) total_size = size;

        for (i = 0; i < count; i++) {
            size = render_pull_message(dest, &msgs[i]);
            if (c == 0) total_size += size;
        }

        size = cat(dest, "events_service_files/PullMessages_3.xml", 0);
        if (c == 0) total_size += size;
    }

    return total_size;
}

/*
 * Builds the optional <wsa:RelatesTo> header element for a response.
 *
 * WS-Addressing only requires a request MessageID when ReplyTo or FaultTo is
 * present, and RelatesTo is only required in a reply to a request that had one.
 * A client that sends neither (the common case for Renew and Unsubscribe on a
 * subscription manager) is valid, so a missing MessageID must not fail the call:
 * the response simply omits RelatesTo.
 *
 * The request value is copied into the XML reply, so only a plain identifier is
 * echoed (URN/UUID characters, bounded length); anything else is dropped rather
 * than escaped.
 */
static void build_relates_to(char *out, size_t out_size, const char *message_id)
{
    size_t i, len;

    out[0] = '\0';
    if (message_id == NULL)
        return;
    len = strlen(message_id);
    if ((len == 0) || (len > 200))
        return;
    for (i = 0; i < len; i++) {
        char ch = message_id[i];
        if (!(((ch >= '0') && (ch <= '9')) || ((ch >= 'a') && (ch <= 'z')) ||
                ((ch >= 'A') && (ch <= 'Z')) || (ch == ':') || (ch == '-') ||
                (ch == '.') || (ch == '_')))
            return;
    }
    snprintf(out, out_size, "<wsa:RelatesTo>%s</wsa:RelatesTo>", message_id);
}

int events_subscribe()
{
    const char *address;
    const unsigned char *c;
    const char *element;
    const char *itt;
    const char *te;
    const char *mc;
    char msg_uuid[UUID_LEN + 1];
    char relates_to[256];
    time_t now, expire_time;
    char iso_str[21];
    char iso_str_2[21];
    int i, subsel;
    int subscription_id, sub_index;

    char events_service_address[MAX_LEN];

    log_info("Subscribe request received");

    address = get_element("Address", "Body");
    if (address == NULL) {
        log_error("No Address element for Subscribe method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -1;
    }

    /* onvif_notify_server copies the address into its request line,
     * which must stay a single line without spaces */
    for (c = (const unsigned char *) address; *c != '\0'; c++) {
        if ((*c <= 0x20) || (*c == 0x7f)) {
            log_error("Subscribe callback URL rejected (control character or space)");
            send_fault("events_service", "Sender", "ter:InvalidArgVal", "ter:InvalidArgVal", "Invalid argument", "Callback address must not contain control characters or spaces");
            return -2;
        }
    }

    /* onvif_notify_server takes the host from the first characters after
     * "://" and does not skip user information */
    {
        const char *host_start = strstr(address, "://");
        host_start = (host_start != NULL) ? host_start + 3 : address;
        if (memchr(host_start, '@', strcspn(host_start, "/")) != NULL) {
            log_error("Subscribe callback URL rejected (user information)");
            send_fault("events_service", "Sender", "ter:InvalidArgVal", "ter:InvalidArgVal", "Invalid argument", "Callback address must not contain user information");
            return -2;
        }
    }

    /* onvif_notify_server sends plain HTTP only */
    if (strncasecmp(address, "http://", 7) != 0) {
        log_error("Subscribe callback URL rejected (not http): %s", address);
        send_fault("events_service", "Sender", "ter:InvalidArgVal", "ter:InvalidArgVal", "Invalid argument", "Callback address must use http");
        return -2;
    }

    /* Reject callback URLs targeting loopback, multicast, broadcast, or the
     * unspecified address.  None of these are valid ONVIF notification
     * receivers; allowing them enables SSRF or traffic amplification. */
    {
        const char *host_start = strstr(address, "://");
        host_start = (host_start != NULL) ? host_start + 3 : address;
        if (/* IPv4 loopback */
                (strncmp(host_start, "127.", 4) == 0) ||
                /* hostname loopback */
                (strncasecmp(host_start, "localhost", 9) == 0) ||
                /* IPv6 loopback */
                (strncmp(host_start, "[::1]", 5) == 0) ||
                /* IPv4 multicast 224.0.0.0/4: first octet 224-239 */
                (host_start[0]=='2' && host_start[1]=='2' && host_start[2]>='4' && host_start[2]<='9' && host_start[3]=='.') ||
                (host_start[0]=='2' && host_start[1]=='3' && host_start[2]>='0' && host_start[2]<='9' && host_start[3]=='.') ||
                /* IPv4 broadcast (255.x.x.x is never a valid unicast destination) */
                (strncmp(host_start, "255.", 4) == 0) ||
                /* IPv6 multicast ff00::/8 (RFC 2732: IPv6 in URLs is bracketed) */
                (strncasecmp(host_start, "[ff", 3) == 0) ||
                /* Unspecified addresses */
                (strncmp(host_start, "0.0.0.0", 7) == 0) ||
                (strncmp(host_start, "[::]", 4) == 0)) {
            log_error("Subscribe callback URL rejected (loopback/multicast/broadcast): %s", address);
            send_fault("events_service", "Sender", "ter:InvalidArgVal", "ter:InvalidArgVal", "Invalid argument", "Callback address must be a routable unicast address");
            return -2;
        }
    }
    log_info("Subscribe callback URL: %s", address);

    // TopicExpression filter is supported
    element = get_element("Filter", "Body");
    if (element == NULL) {
        te = NULL;
        mc = NULL;
    } else {
        te = get_element("TopicExpression", "Body");
        mc = get_element("MessageContent", "Body");
    }

    time(&now);
    itt = get_element("InitialTerminationTime", "Body");
    if (itt == NULL) {
        // Use NotificationProducer termination time = 10 minutes
        expire_time = now + 600;
    } else {
        if (strncmp("PT", itt, 2) == 0) {
            expire_time = now + interval2sec(itt);
        } else {
            expire_time = from_iso_date(itt);
        }
    }
    if (expire_time > now + MAX_SUBSCRIPTION_SEC)
        expire_time = now + MAX_SUBSCRIPTION_SEC;

    subs_evts = (shm_t *) create_shared_memory(0);
    if (subs_evts == NULL) {
        log_error("No shared memory found, is onvif_notify_server running?");
        send_action_failed_fault("events_service", -4);
        return -4;
    }
    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    subscription_id = 0;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subscription_id < subs_evts->subscriptions[i].id) {
            subscription_id = subs_evts->subscriptions[i].id;
        }
    }
    subscription_id = (subscription_id == 65535) ? 1 : subscription_id + 1;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subs_evts->subscriptions[i].used == SUB_UNUSED) {
            subs_evts->subscriptions[i].id = subscription_id;
            memset(subs_evts->subscriptions[i].reference, '\0', CONSUMER_REFERENCE_MAX_SIZE);
            strncpy(subs_evts->subscriptions[i].reference, address, CONSUMER_REFERENCE_MAX_SIZE - 1);
            subs_evts->subscriptions[i].used = SUB_PUSH;
            subs_evts->subscriptions[i].expire = expire_time;
            subs_evts->subscriptions[i].topic_expression[0] = '\0';
            if ((te != NULL) && (te[0] != '\0')) {
                if (strlen(te) < sizeof(subs_evts->subscriptions[i].topic_expression) - 1) {
                    snprintf(subs_evts->subscriptions[i].topic_expression, sizeof(subs_evts->subscriptions[i].topic_expression), "%s", te);
                }
            }
            // Force notification with Property "Initialized"
            subs_evts->subscriptions[i].push_need_sync = 1;
            break;
        }
    }
    sem_memory_post();
    destroy_shared_memory((void *) subs_evts, 0);
    sub_index = i;
    if (sub_index == MAX_SUBSCRIPTIONS) {
        log_error("Reached the maximum number of subscriptions");
        send_fault("events_service", "Receiver", "wsntw:SubscribeCreationFailedFault", "wsntw:SubscribeCreationFailedFault", "Subscribe creation failed fault", "");
        return -5;
    }

    snprintf(events_service_address, sizeof(events_service_address), "%s/onvif/events_service?sub=%d", service_ctx.base_url, subscription_id);

    gen_uuid(msg_uuid);

    build_relates_to(relates_to, sizeof(relates_to), get_element("MessageID", "Header"));

    to_iso_date(iso_str, sizeof(iso_str), now);
    to_iso_date(iso_str_2, sizeof(iso_str_2), expire_time);

    log_debug("Subscription data: reference %s - expire %s - subscription index %d", address, iso_str_2, subscription_id);

    long size = cat(NULL, "events_service_files/Subscribe.xml", 10,
        "%MSG_UUID%", msg_uuid,
        "%RELATES_TO%", relates_to,
        "%REFERENCE%", events_service_address,
        "%CURRENT_TIME%", iso_str,
        "%TERMINATION_TIME%", iso_str_2);

    output_http_headers(size);

    return cat("stdout", "events_service_files/Subscribe.xml", 10,
        "%MSG_UUID%", msg_uuid,
        "%RELATES_TO%", relates_to,
        "%REFERENCE%", events_service_address,
        "%CURRENT_TIME%", iso_str,
        "%TERMINATION_TIME%", iso_str_2);
}

int events_renew()
{
    const char *tt;
    char msg_uuid[UUID_LEN + 1];
    char relates_to[256];
    time_t now, expire_time;
    char iso_str[21];
    char iso_str_2[21];

    int i;
    int qs_size;
    char *qs_string;
    char *sub_id_s;
    int sub_id, sub_index;

    // Subscription manager replies to address %s/onvif/events_service?sub=%d
    log_info("Renew request received");

    // Get parameters from query string
    get_from_query_string(&qs_string, &qs_size, "sub");
    if ((qs_size == -1) || (qs_string == NULL)) {
        log_error("No sub parameter in query string for Renew method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -1;
    }
    sub_id_s = (char *) malloc((qs_size + 1) * sizeof(char));
    memset(sub_id_s, '\0', qs_size + 1);
    strncpy(sub_id_s, qs_string, qs_size);
    sub_id = atoi(sub_id_s);
    free(sub_id_s);
    if ((sub_id <= 0) || (sub_id > 65535)) {
        log_error("Sub index out of range for Renew method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -2;
    }

    // Get parameters from xml content
    time(&now);
    tt = get_element("TerminationTime", "Body");
    if (tt == NULL) {
        log_error("No TerminationTime element for Renew method");
        send_fault("events_service", "Receiver", "wsntw:UnacceptableTerminationTimeFault", "wsntw:UnacceptableTerminationTimeFault", "Unacceptable termination time", "");
        return -3;
    } else {
        if (strncmp("PT", tt, 2) == 0) {
            expire_time = now + interval2sec(tt);
        } else {
            expire_time = from_iso_date(tt);
        }
    }

    subs_evts = (shm_t *) create_shared_memory(0);
    if (subs_evts == NULL) {
        log_error("No shared memory found, is onvif_notify_server running?");
        send_action_failed_fault("events_service", -4);
        return -4;
    }

    // Find subscription
    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    sub_index = -1;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subs_evts->subscriptions[i].id == sub_id) {
            sub_index = i;
            break;
        }
    }
    if ((sub_index < 0) || (sub_index >= MAX_SUBSCRIPTIONS)) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        log_error("Sub index (%d) out of range for Renew method", sub_index);
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -5;
    }

    if (subs_evts->subscriptions[sub_index].used == SUB_UNUSED) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        log_error("This subscription is empty or expired");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -6;
    }
    subs_evts->subscriptions[sub_index].expire = expire_time;
    sem_memory_post();
    destroy_shared_memory((void *) subs_evts, 0);

    gen_uuid(msg_uuid);
    build_relates_to(relates_to, sizeof(relates_to), get_element("MessageID", "Header"));

    to_iso_date(iso_str, sizeof(iso_str), now);
    to_iso_date(iso_str_2, sizeof(iso_str_2), expire_time);

    log_debug("Subscription data: expire %s - subscription index %d", iso_str_2, sub_index);

    long size = cat(NULL, "events_service_files/Renew.xml", 8,
        "%MSG_UUID%", msg_uuid,
        "%RELATES_TO%", relates_to,
        "%CURRENT_TIME%", iso_str,
        "%TERMINATION_TIME%", iso_str_2);

    output_http_headers(size);

    return cat("stdout", "events_service_files/Renew.xml", 8,
        "%MSG_UUID%", msg_uuid,
        "%RELATES_TO%", relates_to,
        "%CURRENT_TIME%", iso_str,
        "%TERMINATION_TIME%", iso_str_2);
}

int events_get_event_properties()
{
    int c, i, j, ret;
    char topic[1024];
    char topic_ls[3][256];
    char topic_le[3][256];
    char *token;
    long size, total_size;
    char dest_a[] = "stdout";
    char *dest;
    const event_t *e;
    const char *source_type, *data_name, *data_type;

    // We need 1st step to evaluate content length
    for (c = 0; c < 2; c++) {
        if (c == 0) {
            dest = NULL;
        } else {
            dest = dest_a;
            output_http_headers(total_size);
        }

        size = cat(dest, "events_service_files/GetEventProperties_1.xml", 0);
        if (c == 0) total_size = size;

        for (i = 0; i < service_ctx.events_num; i++) {
            topic_ls[0][0] = '\0';
            topic_ls[1][0] = '\0';
            topic_ls[2][0] = '\0';
            topic_le[0][0] = '\0';
            topic_le[1][0] = '\0';
            topic_le[2][0] = '\0';
            snprintf(topic, sizeof(topic), "%s", service_ctx.events[i].topic);
            token = strtok(topic, "/");

            /* walk through other tokens */
            for (j = 0; j < 3; j++) {
                snprintf(topic_ls[j], sizeof(topic_ls[j]), "<%s", token);
                snprintf(topic_le[j], sizeof(topic_le[j]), "</%s>", token);

                token = strtok(NULL, "/");
                if (token == NULL) {
                    snprintf(topic_ls[j] + strlen(topic_ls[j]), sizeof(topic_ls[j]) - strlen(topic_ls[j]), "%s", "  wstop:topic=\"true\">");
                    break;
                } else {
                    snprintf(topic_ls[j] + strlen(topic_ls[j]), sizeof(topic_ls[j]) - strlen(topic_ls[j]), "%s", ">");
                }
            }
            if ((c == 0) && (j == 3) && (token != NULL)) {
                log_error("The topic has too many levels");
                send_action_failed_fault("events_service", -1);
                return -1;
            }

            e = &service_ctx.events[i];
            get_event_description(e, &source_type, &data_name, &data_type);

            size = cat(dest, "events_service_files/GetEventProperties_topic_start.xml", 8,
                "%TOPIC_L1_START%", topic_ls[0],
                "%TOPIC_L2_START%", topic_ls[1],
                "%TOPIC_L3_START%", topic_ls[2],
                "%IS_PROPERTY%", EVENT_IS_PROPERTY(e) ? " IsProperty=\"true\"" : "");
            size += cat(dest, "events_service_files/SimpleItemDescription.xml", 4,
                "%NAME%", e->source_name != NULL ? e->source_name : "",
                "%TYPE%", source_type);
            for (j = 0; j < e->extra_sources_num; j++) {
                size += cat(dest, "events_service_files/SimpleItemDescription.xml", 4,
                    "%NAME%", e->extra_sources[j].name,
                    "%TYPE%", e->extra_sources[j].type);
            }
            size += cat(dest, "events_service_files/GetEventProperties_topic_end.xml", 10,
                "%DATA_NAME%", data_name,
                "%DATA_TYPE%", data_type,
                "%TOPIC_L3_END%", topic_le[2],
                "%TOPIC_L2_END%", topic_le[1],
                "%TOPIC_L1_END%", topic_le[0]);
            if (c == 0) total_size += size;
        }

        size = cat(dest, "events_service_files/GetEventProperties_3.xml", 0);
        if (c == 0) total_size += size;
    }

    return total_size;
}

int events_unsubscribe()
{
    int qs_size;
    char *qs_string;
    char *sub_id_s;
    int sub_id, sub_index;
    int i;

    // Subscription manager replies to address %s/onvif/events_service?sub=%d
    log_info("Unsubscribe request received");

    // Get parameters from query string
    get_from_query_string(&qs_string, &qs_size, "sub");
    if ((qs_size == -1) || (qs_string == NULL)) {
        log_error("No sub parameter in query string for Unsubscribe method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -1;
    }

    sub_id_s = (char *) malloc((qs_size + 1) * sizeof(char));
    memset(sub_id_s, '\0', qs_size + 1);
    strncpy(sub_id_s, qs_string, qs_size);
    sub_id = atoi(sub_id_s);
    free(sub_id_s);
    if ((sub_id <= 0) || (sub_id > 65535)) {
        log_error("sub index out of range for Unsubscribe method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -2;
    }

    subs_evts = (shm_t *) create_shared_memory(0);
    if (subs_evts == NULL) {
        log_error("No shared memory found, is onvif_notify_server running?");
        send_action_failed_fault("events_service", -3);
        return -3;
    }

    // Find subscription
    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    sub_index = -1;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subs_evts->subscriptions[i].id == sub_id) {
            sub_index = i;
            break;
        }
    }
    if ((sub_index < 0) || (sub_index >= MAX_SUBSCRIPTIONS)) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        log_error("sub index out of range for PullMessages method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -4;
    }

    if (subs_evts->subscriptions[sub_index].used == SUB_UNUSED) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -5;
    }
    memset(&(subs_evts->subscriptions[sub_index]), '\0', sizeof (subscription_shm_t));
    sem_memory_post();
    destroy_shared_memory((void *) subs_evts, 0);

    log_debug("Subscription data: subscription index %d", sub_index);

    long size = cat(NULL, "events_service_files/Unsubscribe.xml", 0);

    output_http_headers(size);

    return cat("stdout", "events_service_files/Unsubscribe.xml", 0);
}

int events_set_synchronization_point()
{
    int i;
    int qs_size;
    char *qs_string;
    char *sub_id_s;
    int sub_id, sub_index;

    // Subscription manager replies to address %s/onvif/events_service?sub=%d

    // Get parameters from query string
    get_from_query_string(&qs_string, &qs_size, "sub");
    if ((qs_size == -1) || (qs_string == NULL)) {
        log_error("No sub parameter in query string for Renew method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -1;
    }
    sub_id_s = (char *) malloc((qs_size + 1) * sizeof(char));
    memset(sub_id_s, '\0', qs_size + 1);
    strncpy(sub_id_s, qs_string, qs_size);
    sub_id = atoi(sub_id_s);
    free(sub_id_s);
    if ((sub_id <= 0) || (sub_id > MAX_SUBSCRIPTIONS)) {
        log_error("sub index out of range for Renew method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -2;
    }

    subs_evts = (shm_t *) create_shared_memory(0);
    if (subs_evts == NULL) {
        log_error("No shared memory found, is onvif_notify_server running?");
        send_action_failed_fault("events_service", -3);
        return -3;
    }

    // Find subscription
    if (lock_shared_memory(subs_evts) != 0)
        return LOCK_FAILED;
    sub_index = -1;
    for (i = 0; i < MAX_SUBSCRIPTIONS; i++) {
        if (subs_evts->subscriptions[i].id == sub_id) {
            sub_index = i;
            break;
        }
    }
    if ((sub_index < 0) || (sub_index >= MAX_SUBSCRIPTIONS)) {
        sem_memory_post();
        destroy_shared_memory((void *) subs_evts, 0);
        log_error("sub index out of range for PullMessages method");
        send_fault("events_service", "Receiver", "wsrf-rw:ResourceUnknownFault", "wsrf-rw:ResourceUnknownFault", "Resource unknown", "");
        return -4;
    }

    log_info("SetSynchronizationPoint request received for subscription id=%d, index=%d", sub_id, sub_index);

    subs_evts->subscriptions[sub_index].push_need_sync = 1;

    for (i = 0; i < service_ctx.events_num && i < MAX_EVENTS; i++) {
        // A sync point repeats properties only
        if (EVENT_IS_PROPERTY(&service_ctx.events[i]) && (service_ctx.events[i].topic != NULL) &&
                (is_topic_in_expression(subs_evts->subscriptions[sub_index].topic_expression, service_ctx.events[i].topic))) {

            subs_evts->events[i].pull_send_initialized |= (1 << sub_index);
            subs_evts->events[i].pull_notify |= (1 << sub_index);
            log_debug("Event %d matches topic expression %s", i, subs_evts->subscriptions[sub_index].topic_expression);
        }
    }
    sem_memory_post();
    destroy_shared_memory((void *) subs_evts, 0);

    long size = cat(NULL, "events_service_files/SetSynchronizationPoint.xml", 0);

    output_http_headers(size);

    return cat("stdout", "events_service_files/SetSynchronizationPoint.xml", 0);
}

int events_unsupported(const char *method)
{
    /* An unimplemented action must return a SOAP fault, not an empty 200
     * response (ONVIF: env:Receiver / ter:ActionNotSupported). */
    (void) method;
    return send_action_not_supported_fault("events_service");
}
