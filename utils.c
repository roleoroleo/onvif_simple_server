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

#include <arpa/inet.h>
#include <sys/socket.h>
#include <netdb.h>
#include <ifaddrs.h>
#include <net/if.h> 
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <sys/reboot.h>
#include <ctype.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/types.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>

#ifdef HAVE_WOLFSSL
#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/sha.h>
#include <wolfssl/wolfcrypt/coding.h>
#else
#ifdef HAVE_MBEDTLS
#include <mbedtls/sha1.h>
#include <mbedtls/base64.h>
#else
#include <tomcrypt.h>
#endif
#endif

#include <zlib.h>

#include "utils.h"
#include "onvif_simple_server.h"
#include "log.h"

#define SHMOBJ_PATH "/onvif_subscription"
#define MEM_LOCK_FILE "/sub_mem_lock"

#define REBOOT_SYNC_TIMEOUT 180

sem_t *sem_memory_lock = SEM_FAILED;
static shm_t *sem_memory_area = NULL;  // The shared memory the semaphore guards

/**
 * Open the semaphore that guards the shared memory
 * @param create Set to 1 to start with a new semaphore (onvif_notify_server)
 * @return 0 on success, -1 on error
 */
int sem_memory_open(int create)
{
    if (create)
        sem_unlink(MEM_LOCK_FILE);
    sem_memory_lock = sem_open(MEM_LOCK_FILE, O_CREAT, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP, 1);
    if (sem_memory_lock == SEM_FAILED) {
        fprintf(stderr, "Error opening semaphore file %s\n", MEM_LOCK_FILE);
        return -1;
    }
    return 0;
}

/**
 * Close the semaphore
 * @param destroy Set to 1 to remove its name too
 */
void sem_memory_close(int destroy)
{
    if (sem_memory_lock != SEM_FAILED) {
        sem_close(sem_memory_lock);
        sem_memory_lock = SEM_FAILED;
    }
    if (destroy)
        sem_unlink(MEM_LOCK_FILE);
    return;
}

/**
 * Create or open shared memory to share subscriptions and events
 * @param create Set to 1 if the memory must be created, 0 if not
 * @return a pointer to the shared memory
 */
void *create_shared_memory(int create) {
    int shmfd, rc;
    int shared_seg_size = sizeof(shm_t);
    char *shared_area;      /* the pointer to the shared segment */

    /* creating the shared memory object.
    int shm_open(const char *name, int oflag, mode_t mode);
    oflags:
       O_CREAT    Create the shared memory object if it does not  exist.
       O_RDWR     Open the object for read-write access.
       O_RDONLY   Open the object for read access.
       O_EXCL     If  O_CREAT  was  also specified, and a shared memory object
                  with the given name already exists, return  an  error.   The
                  check  for  the existence of the object, and its creation if
                  it does not exist, are performed atomically.
       O_TRUNC    If the shared memory object already exists, truncate  it  to
                  zero bytes.
    mode:
       S_IRWXU    file owner has read, write and execute permission.
       S_IRWXG    group has read, write and execute permission.
       S_IRWXO    others have read, write and execute permission.
       S_IROTH    others have read permission.

    A new shared memory object  initially  has  zero  length.
    The size of the object can be set using ftruncate(2).
    Return Value: On successful completion  shm_open()  returns  a  new
               nonnegative file  descriptor referring to the shared memory object.
               On failure,  shm_open()  returns -1.
    */
    if (create) {
        shmfd = shm_open(SHMOBJ_PATH, O_CREAT | O_EXCL | O_RDWR, S_IRWXU | S_IRWXG);
    } else {
        shmfd = shm_open(SHMOBJ_PATH, O_RDWR, S_IRWXU | S_IRWXG);
    }
    if (shmfd < 0) {
        log_error("shm_open() failed");
        return NULL;
    }
    log_debug("Created shared memory object %s", SHMOBJ_PATH);

    /* adjusting mapped file size (make room for the whole segment to map) */
    rc = ftruncate(shmfd, shared_seg_size);
    if (rc != 0) {
        log_error("ftruncate() failed");
        shm_unlink(SHMOBJ_PATH);
        return NULL;
    }

    /* requesting the shared segment */
    shared_area = (char *)mmap(NULL, shared_seg_size, PROT_READ | PROT_WRITE, MAP_SHARED, shmfd, 0);
    if (shared_area == MAP_FAILED /* is ((void*)-1) */ ) {
        log_error("mmap() failed");
        shm_unlink(SHMOBJ_PATH);
        return NULL;
    }
    log_debug("Shared memory segment allocated correctly (%d bytes) at address %p", shared_seg_size, shared_area);

    if (sem_memory_open(create) != 0) {
        fprintf(stderr, "Error, could not open semaphore\n") ;
        munmap(shared_area, shared_seg_size);
        shm_unlink(SHMOBJ_PATH);
        return NULL;
    }
    sem_memory_area = (shm_t *) shared_area;

    return shared_area;
}

/**
 * Destroy shared memory
 * @param shared_area Pointer to the shared memory
 * @param destroy_all Set to 1 to unlink the file
 */
void destroy_shared_memory(void *shared_area, int destroy_all)
{
    int shared_seg_size = sizeof(shm_t);

    // Check for NULL pointer to prevent segfaults
    if (shared_area == NULL) {
        log_debug("destroy_shared_memory called with NULL pointer, skipping");
        return;
    }

    sem_memory_close(destroy_all);
    sem_memory_area = NULL;

    if (munmap(shared_area, shared_seg_size) != 0) {
        log_error("munmap() failed");
        return;
    }

    if (destroy_all) {
        if (shm_unlink(SHMOBJ_PATH) != 0) {
            log_error("shm_unlink() failed");
            return;
        }
    }
    log_debug("Shared memory segment deallocated correctly");
}

/**
 * Take the semaphore that guards the shared memory, waiting at most 5 s
 * A process that died while it held the semaphore never releases it. When
 * the wait times out and the holder no longer exists, the caller takes the
 * semaphore over from it. When the holder still runs, the wait fails.
 * @return 0 when the caller holds the semaphore, -1 on error: then the
 * caller must not access the shared memory or call sem_memory_post()
 */
int sem_memory_wait()
{
    struct timespec ts;
    pid_t owner;
    // Ready before the wait: the pid must be stored as soon as it ends
    pid_t self = getpid();

    if (sem_memory_lock == SEM_FAILED) {
        log_error("Semaphore not initialized");
        return -1;
    }
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;
    while (sem_timedwait(sem_memory_lock, &ts) != 0) {
        if (errno == EINTR)
            continue;
        owner = (sem_memory_area != NULL) ? sem_memory_area->lock_owner : 0;
        // Only one of the processes that wait can take the semaphore over
        if ((owner > 0) && (owner != self) && (kill(owner, 0) != 0) && (errno == ESRCH) &&
                __sync_bool_compare_and_swap(&sem_memory_area->lock_owner, owner, self)) {
            log_warn("Process %d ended while it held the semaphore, taking it over", (int) owner);
            return 0;
        }
        log_error("Semaphore wait timed out or failed");
        return -1;
    }
    if (sem_memory_area != NULL)
        sem_memory_area->lock_owner = self;
    return 0;
}

/**
 * Release the semaphore taken with a successful sem_memory_wait()
 * @return 0 on success, -1 on error
 */
int sem_memory_post()
{
    if (sem_memory_lock == SEM_FAILED) {
        log_error("Semaphore not initialized");
        return -1;
    }
    if (sem_memory_area != NULL)
        sem_memory_area->lock_owner = 0;
    return sem_post(sem_memory_lock);
}

#ifdef USE_ZLIB
/**
 * Decompress a gzipped file
 * @param file_in The input file name
 * @param file_out The output file pointer
 * @return 0 on success, negative on error
 */
int gzip_d(FILE *file_out, char *file_in)
{
    char buf[1024];
    char file_in_gz[MAX_LEN];

    snprintf(file_in_gz, sizeof(file_in_gz), "%s.gz", file_in);
    gzFile fi;
    if (access(file_in_gz, F_OK) == 0) {
        fi = gzopen(file_in_gz, "rb");
    } else {
        fi = gzopen(file_in, "rb");
    }
    if (!fi) {
        return -1;
    }
    if (file_out == NULL) {
        gzclose(fi);
        return -2;
    }

    gzrewind(fi);
    while (!gzeof(fi)) {
        int len = gzread(fi, buf, sizeof(buf));
        if ((len < 0) || ((len == 0) && (!gzeof(fi)))) {
            gzclose(fi);
            return -3;
        }
        if (fwrite(buf, 1, len, file_out) < 0) {
            gzclose(fi);
            return -4;
        }
    }
    gzclose(fi);

    return 0;
}
#endif

/**
 * Generate ONVIF-compliant SOAP fault response
 * @param out The output type: "stdout", char *ptr or NULL
 * @param fault_subcode The ONVIF fault subcode (e.g., "ter:ActionNotSupported")
 * @param fault_reason The human-readable fault reason
 * @param fault_detail Additional fault details
 * @return the number of bytes written
 */
// Global flag to indicate if the last cat() call returned a SOAP fault
int g_last_response_was_soap_fault = 0;

/**
 * Output appropriate HTTP headers based on whether the response is a SOAP fault
 * @param content_length The content length to include in headers
 */
void output_http_headers(long content_length)
{
    if (g_last_response_was_soap_fault) {
        fprintf(stdout, "Status: 500 Internal Server Error\r\n");
    }
    fprintf(stdout, "Content-type: application/soap+xml\r\n");
    fprintf(stdout, "Content-Length: %ld\r\n", content_length);
    fprintf(stdout, "Connection: close\r\n\r\n");
}

long cat_soap_fault(char* out, size_t cap, const char* fault_subcode, const char* fault_reason, const char* fault_detail)
{
    const char* soap_fault_template = "<?xml version=\"1.0\" ?>"
                                      "<soapenv:Envelope xmlns:soapenv=\"http://www.w3.org/2003/05/soap-envelope\""
                                      " xmlns:ter=\"http://www.onvif.org/ver10/error\""
                                      " xmlns:xs=\"http://www.w3.org/2000/10/XMLSchema\">"
                                      "<soapenv:Body>"
                                      "<soapenv:Fault>"
                                      "<soapenv:Code>"
                                      "<soapenv:Value>env:Receiver</soapenv:Value>"
                                      "<soapenv:Subcode>"
                                      "<soapenv:Value>%s</soapenv:Value>"
                                      "</soapenv:Subcode>"
                                      "</soapenv:Code>"
                                      "<soapenv:Reason>"
                                      "<soapenv:Text xml:lang=\"en\">%s</soapenv:Text>"
                                      "</soapenv:Reason>"
                                      "<soapenv:Node>http://www.w3.org/2003/05/soap-envelope/node/ultimateReceiver</soapenv:Node>"
                                      "<soapenv:Role>http://www.w3.org/2003/05/soap-envelope/role/ultimateReceiver</soapenv:Role>"
                                      "<soapenv:Detail>"
                                      "<soapenv:Text>%s</soapenv:Text>"
                                      "</soapenv:Detail>"
                                      "</soapenv:Fault>"
                                      "</soapenv:Body>"
                                      "</soapenv:Envelope>\r\n";

    char soap_fault[4096];
    int len = snprintf(soap_fault, sizeof(soap_fault), soap_fault_template, fault_subcode, fault_reason, fault_detail);

    // Set global flag to indicate this is a SOAP fault
    g_last_response_was_soap_fault = 1;

    if (out == NULL) {
        // First call - just return size for Content-Length calculation
        return len;
    } else if (strcmp(out, "stdout") == 0) {
        // Second call - output the SOAP fault body only
        // The service function will handle HTTP status and headers
        printf("%s", soap_fault);
        fflush(stdout);
    } else {
        // Output to buffer
        snprintf(out, cap, "%s", soap_fault);
    }

    return len;
}

/**
 * Read a file line by line and send to output after replacing arguments
 * @param out The output type: "sdout", char *ptr or NULL
 * @param filename The input file to process
 * @param num The number of variable arguments
 * @param ... The argument list to replace: src1, dst1, src2, dst2, etc...
 * @return the number of processed bytes
 */
// Core of cat()/cat_n(). When out is a buffer, at most cap bytes (including the
// terminating NUL) are written. The return value is the full length either way,
// so a result >= cap means the output was truncated.
static long vcat(char *out, size_t cap, char *filename, int num, va_list ap)
{
    va_list valist;
    char new_line[MAX_CAT_LEN];
    char *l;
    char *ptr = out;
    char *pars, *pare, *par_to_find, *par_to_sub;
    int i;
    long ret = 0;
    FILE *file;
    size_t used = 0;
    int truncated = 0;
    int is_buf = (out != NULL) && (cap != SIZE_MAX || strcmp("stdout", out) != 0);

    if (is_buf && cap > 0)
        out[0] = '\0';

    // Reset SOAP fault flag for normal file operations
    g_last_response_was_soap_fault = 0;

#ifdef USE_ZLIB
    file = tmpfile();
    if (file == NULL) {
        log_error("Unable to open file %s", filename);
        return -1;
    }
    if (gzip_d(file, filename) != 0) {
        log_error("Unable to decompress file %s", filename);
        fclose(file);
        return -2;
    }
    rewind(file);
#else
    file = fopen(filename, "r");
    if (!file) {
        log_error("Unable to open file %s", filename);
        return -3;
    }
#endif

    if (!file) {
        log_error("Unable to open file %s", filename);
        // Return ONVIF-compliant SOAP fault instead of empty response
        return cat_soap_fault(out, cap,
                              "ter:ActionNotSupported",
                              "Optional Action Not Implemented",
                              "The requested XML template is not available on this device");
    }

    char line[MAX_CAT_LEN];

    while (fgets(line, sizeof(line), file)) {
        va_copy(valist, ap);

        memset(new_line, '\0', sizeof(new_line));
        for (i = 0; i < num/2; i++) {
            par_to_find = va_arg(valist, char *);
            par_to_sub = va_arg(valist, char *);
            pars = strstr(line, par_to_find);
            if (pars != NULL) {
                pare = pars + strlen(par_to_find);
                size_t prefix_len = pars - line;
                size_t sub_len = strlen(par_to_sub);
                size_t suffix_len = line + strlen(line) - pare;

                // Check if the replacement will fit in new_line buffer
                if (prefix_len + sub_len + suffix_len < MAX_CAT_LEN - 1) {
                    strncpy(new_line, line, prefix_len);
                    new_line[prefix_len] = '\0'; // Ensure null termination
                    snprintf(&new_line[prefix_len], sizeof(new_line) - prefix_len, "%s", par_to_sub);
                    strncpy(&new_line[prefix_len + sub_len], pare, suffix_len);
                    new_line[prefix_len + sub_len + suffix_len] = '\0'; // Ensure null termination
                } else {
                    log_error("String replacement would overflow buffer in cat function");
                    // Keep original line unchanged if replacement would overflow
                }
            }
            if (new_line[0] != '\0') {
                snprintf(line, sizeof(line), "%s", new_line);
                memset(new_line, '\0', sizeof(new_line));
            }
        }
        if (new_line[0] == '\0') {
            l = trim(line);
        } else {
            l = trim(new_line);
        }

        if ((out != NULL) && (*l != '\0')) {
            if (!is_buf) {
                if (*l != '<') {
                    fprintf(stdout, " ");
                }
                fprintf(stdout, "%s", l);
            } else {
                size_t n = strlen(l);
                size_t need = n + (*l != '<' ? 1 : 0);

                if (truncated || used + need + 1 > cap) {
                    // drop this and every later line, keep counting
                    if (!truncated)
                        log_error("Output buffer too small in cat function");
                    truncated = 1;
                } else {
                    if (*l != '<')
                        *ptr++ = ' ';
                    memcpy(ptr, l, n);
                    ptr += n;
                    *ptr = '\0';
                    used += need;
                }
            }
        }
        if ((*l != '\0') && (*l != '<')) {
            ret++;
        }
        ret += strlen(l);
        va_end(valist);
    }
    fclose(file);

    return ret;
}

// Unbounded: the caller must have sized out from a previous cat(NULL, ...) call.
long cat(char *out, char *filename, int num, ...)
{
    va_list ap;
    long ret;

    va_start(ap, num);
    ret = vcat(out, SIZE_MAX, filename, num, ap);
    va_end(ap);
    return ret;
}

// Bounded: writes at most cap bytes to out, including the terminating NUL.
long cat_n(char *out, size_t cap, char *filename, int num, ...)
{
    va_list ap;
    long ret;

    va_start(ap, num);
    ret = vcat(out, cap, filename, num, ap);
    va_end(ap);
    return ret;
}

/**
 * Get the IP address/netmask of an interface "name"
 * @param name The name of the interface
 * @param netmask String that will contain the netmask
 * @param address String that will contain the address
 * @return 0 on success, negative on error
 */
int get_ip_address(char *address, char *netmask, char *name)
{
    struct ifaddrs *ifaddr, *ifa;
    int family, s;
    char *host;
    char *mask;
    struct sockaddr_in *sa, *san;
    int found = 0;

    if (getifaddrs(&ifaddr) == -1) {
        log_error("Error in getifaddrs()");
        return -1;
    }

    for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == NULL)
            continue;

        if ((strcmp(ifa->ifa_name, name) == 0) && (ifa->ifa_addr->sa_family == AF_INET)) {

            sa = (struct sockaddr_in *) ifa->ifa_addr;
            inet_ntop(AF_INET, &(((struct sockaddr_in *)sa)->sin_addr), address, 16);
            san = (struct sockaddr_in *) ifa->ifa_netmask;
            inet_ntop(AF_INET, &(((struct sockaddr_in *)san)->sin_addr), netmask, 16);

            log_debug("Interface: <%s>", ifa->ifa_name);
            log_debug("Address: <%s>", address);
            log_debug("Netmask: <%s>", netmask);
            found = 1;
        }
    }

    freeifaddrs(ifaddr);

    if (found != 1)
        return -2;

    return 0;
}

/* Get IPv6 addresses for a named interface.
 * Returns bitmask: bit 0 = link-local found, bit 1 = global/ULA found, -1 on error.
 * ll_addr/gl_addr must be INET6_ADDRSTRLEN bytes; prefix outputs receive 0-128. */
int get_ipv6_address(const char *ifname,
                     char *ll_addr, int *ll_prefix,
                     char *gl_addr, int *gl_prefix)
{
    struct ifaddrs *ifaddr, *ifa;
    int found = 0;

    if (getifaddrs(&ifaddr) < 0) return -1;

    for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
        if (ifa->ifa_addr->sa_family != AF_INET6) continue;
        if (strcmp(ifa->ifa_name, ifname) != 0) continue;

        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)ifa->ifa_addr;
        char buf[INET6_ADDRSTRLEN];
        inet_ntop(AF_INET6, &sa6->sin6_addr, buf, sizeof(buf));

        int prefix = 0;
        if (ifa->ifa_netmask) {
            const uint8_t *m = ((struct sockaddr_in6 *)ifa->ifa_netmask)->sin6_addr.s6_addr;
            for (int i = 0; i < 16; i++) {
                uint8_t byte = m[i];
                while (byte & 0x80) { prefix++; byte = (uint8_t)(byte << 1); }
                if (byte) break;
            }
        }

        if (sa6->sin6_addr.s6_addr[0] == 0xfe &&
                (sa6->sin6_addr.s6_addr[1] & 0xc0) == 0x80) {
            if (!(found & 1)) {
                strncpy(ll_addr, buf, INET6_ADDRSTRLEN - 1);
                ll_addr[INET6_ADDRSTRLEN - 1] = '\0';
                *ll_prefix = prefix ? prefix : 64;
                found |= 1;
            }
        } else {
            if (!(found & 2)) {
                strncpy(gl_addr, buf, INET6_ADDRSTRLEN - 1);
                gl_addr[INET6_ADDRSTRLEN - 1] = '\0';
                *gl_prefix = prefix ? prefix : 64;
                found |= 2;
            }
        }
    }

    freeifaddrs(ifaddr);
    return found;
}

/**
 * Get the MAC address of an interface "name"
 * @param name The name of the interface
 * @param address String that will contain the address
 * @return 0 on success, negative on error
 */
int get_mac_address(char *address, char *name)
{
    struct ifreq ifr;
    struct ifconf ifc;
    char buf[MAX_LEN];
    int success = 0;

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock == -1) {
        return -1;
    }

    ifc.ifc_len = sizeof(buf);
    ifc.ifc_buf = buf;
    if (ioctl(sock, SIOCGIFCONF, &ifc) == -1) {
        close(sock);
        return -2;
    }

    struct ifreq* it = ifc.ifc_req;
    const struct ifreq* const end = it + (ifc.ifc_len / sizeof(struct ifreq));

    for (; it != end; ++it) {
        snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", it->ifr_name);
        if (strcmp(name, ifr.ifr_name) == 0) {
            if (ioctl(sock, SIOCGIFFLAGS, &ifr) == 0) {
                if (! (ifr.ifr_flags & IFF_LOOPBACK)) {
                    if (ioctl(sock, SIOCGIFHWADDR, &ifr) == 0) {
                        success = 1;
                        break;
                    }
                }
            }
        }
    }

    if (success) {
        snprintf(address, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
                (unsigned char) ifr.ifr_hwaddr.sa_data[0],
                (unsigned char) ifr.ifr_hwaddr.sa_data[1],
                (unsigned char) ifr.ifr_hwaddr.sa_data[2],
                (unsigned char) ifr.ifr_hwaddr.sa_data[3],
                (unsigned char) ifr.ifr_hwaddr.sa_data[4],
                (unsigned char) ifr.ifr_hwaddr.sa_data[5]);
    } else {
        log_error("Unable to get  mac address");
        close(sock);
        return -4;
    }

    log_debug("MAC address: <%s>", address);
    close(sock);

    return 0;
}

/**
 * Convert the netmask to a len
 * @param netmask The netmask to convert
 * @return the len of the netmask
 */
int netmask2prefixlen(char *netmask)
{
    int n;
    int i = 0;

    inet_pton(AF_INET, netmask, &n);

    while (n > 0) {
            n = n >> 1;
            i++;
    }

    log_debug("Prefix length: %d", i);

    return i;
}

/**
 * Get MTU for interface if_name
 * @param if_name The name of the interface
 * @return The value of the MTU
 */
int get_mtu(char *if_name)
{
    int ret = 0;
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    struct ifreq ifr;
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", if_name);
    if(ioctl(sock, SIOCGIFMTU, &ifr) == 0) {
        ret = ifr.ifr_mtu;
    }
    return ret;
}

/* Read the default IPv4 gateway from /proc/net/route.
 * Returns 0 and fills gw on success, -1 if no default route exists. */
int get_default_gateway(char *gw, size_t len)
{
    FILE *fp;
    char line[256];
    unsigned long dest, gwaddr;
    unsigned int flags;

    fp = fopen("/proc/net/route", "r");
    if (!fp) return -1;

    fgets(line, sizeof(line), fp); /* skip header */

    while (fgets(line, sizeof(line), fp)) {
        char iface[16];
        if (sscanf(line, "%15s %lX %lX %X", iface, &dest, &gwaddr, &flags) == 4) {
            if (dest == 0 && (flags & 0x2) && gwaddr != 0) {
                struct in_addr addr;
                addr.s_addr = (uint32_t)gwaddr;
                inet_ntop(AF_INET, &addr, gw, len);
                fclose(fp);
                return 0;
            }
        }
    }
    fclose(fp);
    return -1;
}

/**
 * Remove spaces from the left of the string
 * @param s The input string
 * @return A pointer to the resulting string
 */
char *ltrim(char *s)
{
    char *p = s;

    while(isspace(*p)) p++;
    return p;
}

/**
 * Remove spaces from the right of the string
 * @param s The input string
 * @return A pointer to the resulting string
 */
char *rtrim(char *s)
{
    int iret = strlen(s);
    char* back = s + iret;

    while ((back > s) && isspace((unsigned char) back[-1])) {
        back--;
        *back = '\0';
    }
    return s;
}

/**
 * Remove spaces from the left and the right of the string
 * @param s The input string
 * @return A pointer to the resulting string
 */
char *trim(char *s)
{
    return ltrim(rtrim(s));
}

/**
 * Remove space, tab, CR and LF from the left of the string
 * @param s The input string
 * @return A pointer to the resulting string
 */
char *ltrim_mf(char *s)
{
    char *p = s;

    while((*p == ' ') || (*p == '\t') || (*p == '\n') || (*p == '\r')) p++;
    return p;
}

/**
 * Remove space, tab, CR and LF from the right of the string
 * @param s The input string
 * @return A pointer to the resulting string
 */
char *rtrim_mf(char *s)
{
    int iret = strlen(s);
    char* back = s + iret;

    if (iret == 0) return s;
    back--;
    while ((back >= s) && ((*back == ' ') || (*back == '\t') || (*back == '\n') || (*back == '\r'))) {
        *back = '\0';
        back--;
    }
    return s;
}

/**
 * Remove space, tab, CR and LF from the left and the right of the string
 * @param s The input string
 * @return A pointer to the resulting string
 */
char *trim_mf(char *s)
{
    return ltrim_mf(rtrim_mf(s));
}

int html_escape(char *url, int max_len)
{
    int i, count = 0;
    char s_tmp[max_len];
    char *f, *t;

    memset(s_tmp, '\0', max_len);

    // Count chars to escape
    for (i = 0; i < strlen(url); i++)
    {
        switch (url[i]) {
        case '\"':
            count += 5;
            break;
        case '&':
            count += 4;
            break;
        case '\'':
            count += 4;
            break;
        case '<':
            count += 3;
            break;
        case '>':
            count += 3;
            break;
        }
    }

    if (strlen(url) + count + 1 > max_len) {
        return -1;
    }

    f = url;
    t = (char *) &s_tmp[0];
    while (*f != '\0') {
        switch (*f) {
        case '\"':
            if ((t - s_tmp) < (max_len - 6)) { // &quot; = 6 chars
                *t = '&';
                t++;
                *t = 'q';
                t++;
                *t = 'u';
                t++;
                *t = 'o';
                t++;
                *t = 't';
                t++;
                *t = ';';
            } else {
                *t = *f; // Fallback if no room for escape
            }
            break;
        case '&':
            if ((t - s_tmp) < (max_len - 5)) { // &amp; = 5 chars
                *t = '&';
                t++;
                *t = 'a';
                t++;
                *t = 'm';
                t++;
                *t = 'p';
                t++;
                *t = ';';
            } else {
                *t = *f;
            }
            break;
        case '\'':
            if ((t - s_tmp) < (max_len - 5)) { // &#39; = 5 chars
                *t = '&';
                t++;
                *t = '#';
                t++;
                *t = '3';
                t++;
                *t = '9';
                t++;
                *t = ';';
            } else {
                *t = *f;
            }
            break;
        case '<':
            if ((t - s_tmp) < (max_len - 4)) { // &lt; = 4 chars
               *t = '&';
                t++;
                *t = 'l';
                t++;
                *t = 't';
                t++;
                *t = ';';
            } else {
                *t = *f;
            }
            break;
        case '>':
            if ((t - s_tmp) < (max_len - 4)) { // &gt; = 4 chars
                *t = '&';
                t++;
                *t = 'g';
                t++;
                *t = 't';
                t++;
                *t = ';';
            } else {
                *t = *f;
            }
            break;
        default:
            *t = *f;
        }
        t++;
        f++;
    }
    *t = '\0'; // Ensure null termination

    snprintf(url, max_len, "%s", (char *) s_tmp);

    return 0;
}

/* 1 if s is valid UTF-8 and has only characters that XML 1.0 allows */
int is_xml_chars(const char *s)
{
    const unsigned char *p = (const unsigned char *) s;
    unsigned int c;
    int i, n;

    while (*p != '\0') {
        if (*p < 0x80) {
            if ((*p < 0x20) && (*p != '\t') && (*p != '\n') && (*p != '\r'))
                return 0;
            p++;
            continue;
        }
        if ((*p & 0xe0) == 0xc0) {
            n = 1;
            c = *p & 0x1f;
        } else if ((*p & 0xf0) == 0xe0) {
            n = 2;
            c = *p & 0x0f;
        } else if ((*p & 0xf8) == 0xf0) {
            n = 3;
            c = *p & 0x07;
        } else {
            return 0;
        }
        for (i = 1; i <= n; i++) {
            if ((p[i] & 0xc0) != 0x80)
                return 0;
            c = (c << 6) | (p[i] & 0x3f);
        }
        if (((n == 1) && (c < 0x80)) || ((n == 2) && (c < 0x800)) || ((n == 3) && (c < 0x10000)) ||
                (c > 0x10ffff) || ((c >= 0xd800) && (c <= 0xdfff)) || (c == 0xfffe) || (c == 0xffff))
            return 0;
        p += n + 1;
    }
    return 1;
}

/* Read a regular file of at most max bytes into a new NUL-terminated buffer.
 * O_NONBLOCK keeps FIFOs and files like /proc/kmsg from blocking the request.
 * Returns NULL on error; *len gets the byte count. */
char *read_file(const char *path, size_t max, size_t *len)
{
    struct stat st;
    char *buf;
    size_t n = 0;
    ssize_t r;
    int fd;

    fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return NULL;
    if ((fstat(fd, &st) != 0) || !S_ISREG(st.st_mode) || (st.st_size > (off_t) max)) {
        close(fd);
        return NULL;
    }
    buf = (char *) malloc(max + 1);
    if (buf == NULL) {
        close(fd);
        return NULL;
    }
    while (n <= max) {
        r = read(fd, buf + n, max + 1 - n);
        if (r < 0) {
            free(buf);
            close(fd);
            return NULL;
        }
        if (r == 0)
            break;
        n += r;
    }
    close(fd);
    if (n > max) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    if (len != NULL)
        *len = n;
    return buf;
}

/* 1 if uri is one of the namespace names no prefix may be bound to */
int is_reserved_namespace(const char *uri)
{
    return (strcmp(uri, "http://www.w3.org/XML/1998/namespace") == 0) ||
            (strcmp(uri, "http://www.w3.org/2000/xmlns/") == 0);
}

/* 1 if the first len bytes of s are an XML NCName (ASCII only) */
int is_ncname(const char *s, size_t len)
{
    size_t i;

    if ((len == 0) || !(isalpha((unsigned char) s[0]) || (s[0] == '_')))
        return 0;
    for (i = 1; i < len; i++) {
        if (!(isalnum((unsigned char) s[i]) || (s[i] == '_') || (s[i] == '-') || (s[i] == '.')))
            return 0;
    }
    return 1;
}

int is_plain(const char *s, size_t max)
{
    size_t n;

    if ((s == NULL) || !is_xml_chars(s))
        return 0;
    n = strlen(s);
    if ((n == 0) || (n > max))
        return 0;
    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char) *s;
        if ((c <= ' ') || (c == 0x7f) || (strchr("%<>&\"'", c) != NULL))
            return 0;
    }
    return 1;
}

int is_value(const char *s, size_t max)
{
    size_t n;

    if ((s == NULL) || !is_xml_chars(s))
        return 0;
    n = strlen(s);
    if (n > max)
        return 0;
    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char) *s;
        if ((c < ' ') || (c == 0x7f) || (c == '%'))
            return 0;
    }
    return 1;
}

int is_qname_in(const char *qname, const char *prefix)
{
    const char *c;

    if ((qname == NULL) || !is_plain(qname, MAX_DESC_NAME))
        return 0;
    c = strchr(qname, ':');
    if ((c == NULL) || !is_ncname(qname, c - qname) || !is_ncname(c + 1, strlen(c + 1)))
        return 0;
    return ((size_t) (c - qname) == strlen(prefix)) && (strncmp(qname, prefix, c - qname) == 0);
}

/* Bigger than a value, so a value with a trailing newline or padding still fits */
#define MAX_EVENT_FILE 1024

int read_event_value(const char *path, char *value, size_t size)
{
    char *buf, *s, *d;
    size_t len;

    errno = 0;
    buf = read_file(path, MAX_EVENT_FILE, &len);
    if (buf == NULL) {
        if (errno == ENOENT) {
            value[0] = '\0';
            return 0;
        }
        return -1;
    }
    if ((strlen(buf) != len) || !is_xml_chars(buf)) {
        free(buf);
        return -1;
    }

    // Collapse every run of whitespace into one space and trim both ends
    for (s = buf, d = buf; *s != '\0'; s++) {
        if ((*s == ' ') || (*s == '\t') || (*s == '\n') || (*s == '\r')) {
            if ((d != buf) && (d[-1] != ' '))
                *d++ = ' ';
        } else {
            *d++ = *s;
        }
    }
    if ((d != buf) && (d[-1] == ' '))
        d--;
    *d = '\0';

    if (!is_value(buf, size - 1)) {
        free(buf);
        return -1;
    }
    snprintf(value, size, "%s", buf);
    free(buf);
    return 0;
}

/* Copy a configured string into buf with XML special characters escaped. */
const char *xml_text(char *buf, size_t size, const char *s)
{
    snprintf(buf, size, "%s", s != NULL ? s : "");
    if (html_escape(buf, (int) size) < 0)
        buf[0] = '\0';

    return buf;
}

static int is_item_type(const char *type)
{
    return is_qname_in(type, "xsd") || is_qname_in(type, "tt");
}

static int check_source(const event_t *e, const char *name, const char *type, const char *value)
{
    size_t max = ((type != NULL) && (strcmp(type, "tt:ReferenceToken") == 0)) ? MAX_TOKEN_LEN : MAX_DESC_VALUE;

    if (!is_plain(name, MAX_DESC_NAME) || !is_item_type(type) || !is_value(value, max)) {
        log_error("Event %s: invalid source item %s", e->topic, name != NULL ? name : "(no name)");
        return -1;
    }
    return 0;
}

int event_check(const event_t *e)
{
    const char *names[MAX_EVENT_SOURCES + 1];
    int i, j, n = 0;

    if (e->too_many_sources) {
        log_error("Event %s: more than %d sources", e->topic != NULL ? e->topic : "(no topic)", MAX_EVENT_SOURCES);
        return -1;
    }
    if (!EVENT_IS_DESCRIBED(e)) {
        if ((e->data_type != NULL) || (e->extra_sources_num > 0) || e->non_property) {
            log_error("Event %s: data_type, is_property=0 and more than one source need data_name and data_type",
                    e->topic != NULL ? e->topic : "(no topic)");
            return -1;
        }
        return 0;
    }

    if ((e->topic == NULL) || (e->input_file == NULL) || !is_plain(e->data_name, MAX_DESC_NAME) ||
            !is_item_type(e->data_type)) {
        log_error("Event %s: needs topic, input_file and a valid data_name and data_type",
                e->topic != NULL ? e->topic : "(no topic)");
        return -1;
    }
    if (check_source(e, e->source_name, e->source_type, e->source_value) != 0)
        return -1;
    names[n++] = e->source_name;
    for (i = 0; i < e->extra_sources_num; i++) {
        if (check_source(e, e->extra_sources[i].name, e->extra_sources[i].type, e->extra_sources[i].value) != 0)
            return -1;
        names[n++] = e->extra_sources[i].name;
    }
    names[n++] = e->data_name;
    for (i = 0; i < n; i++) {
        for (j = i + 1; j < n; j++) {
            if (strcmp(names[i], names[j]) == 0) {
                log_error("Event %s: item name %s is used twice", e->topic, names[i]);
                return -1;
            }
        }
    }
    return 0;
}

void get_event_description(const event_t *e, const char **source_type,
        const char **data_name, const char **data_type)
{
    *source_type = (e->source_type != NULL) ? e->source_type : "tt:ReferenceToken";
    if (EVENT_IS_DESCRIBED(e)) {
        *data_name = e->data_name;
        *data_type = e->data_type;
    } else if ((e->topic != NULL) && (strcmp("tns1:Device/Trigger/Relay", e->topic) == 0)) {
        *data_name = "LogicalState";
        *data_type = "tt:RelayLogicalState";
    } else {
        *data_name = "State";
        *data_type = "xsd:boolean";
    }
}

/**
 * Hashes a given sequence of bytes using the SHA1 algorithm
 * @param output The hash
 * @param output_size The size of the buffer containing the hash (>= 20)
 * @param input The input sequence pointer
 * @param input_size The size of the input sequence
 * @return A malloc-allocated pointer to the resulting data. 20 bytes long.
 */
int hashSHA1(char* input, unsigned long input_size, char *output, int output_size)
{
    if (output_size < 20)
        return -1;

#ifdef HAVE_WOLFSSL
    wc_Sha sha;
    wc_InitSha(&sha);
    wc_ShaUpdate(&sha, input, input_size);
    wc_ShaFinal(&sha, output);
#else
#ifdef HAVE_MBEDTLS
    //Initial
    mbedtls_sha1_context ctx;

    //Initialize a state variable for the hash
    mbedtls_sha1_init(&ctx);
    mbedtls_sha1_starts(&ctx);
    //Process the text - remember you can call process() multiple times
    mbedtls_sha1_update(&ctx, (const unsigned char*) input, input_size);
    //Finish the hash calculation
    mbedtls_sha1_finish(&ctx, output);
    mbedtls_sha1_free(&ctx);
#else
    //Initial
    hash_state md;

    //Initialize a state variable for the hash
    sha1_init(&md);
    //Process the text - remember you can call process() multiple times
    sha1_process(&md, (const unsigned char*) input, input_size);
    //Finish the hash calculation
    sha1_done(&md, output);
#endif //HAVE_MBEDTLS
#endif //HAVE_WOLFSSL

    return 0;
}

/**
 * Decode a base64 string
 * @param output The decoded sequence pointer
 * @param output_size The size of the buffer/decoded sequence, 0 on a decode error
 * @param input The input sequence pointer
 * @param input_size The size of the input sequence
 */
void b64_decode(unsigned char *input, unsigned int input_size, unsigned char *output, unsigned long *output_size)
{
#ifdef HAVE_WOLFSSL
    word32 olen = *output_size;
    if (Base64_Decode((const unsigned char*) input, input_size, output, &olen) != 0)
        olen = 0;
    *output_size = olen;
#else
#ifdef HAVE_MBEDTLS
    size_t olen;
    if (mbedtls_base64_decode(output, *output_size, &olen, input, input_size) != 0)
        olen = 0;
    *output_size = olen;
#else
    if (base64_decode(input, input_size, output, output_size) != CRYPT_OK)
        *output_size = 0;
#endif
#endif
}

/**
 * Encode a base64 string
 * @param output The encoded sequence pointer
 * @param output_size The size of the buffer/encoded sequence
 * @param input The input sequence pointer
 * @param input_size The size of the input sequence
 */
void b64_encode(unsigned char *input, unsigned int input_size, unsigned char *output, unsigned long *output_size)
{
#ifdef HAVE_WOLFSSL
    word32 olen = *output_size;
    Base64_Encode_NoNl((const unsigned char*) input, input_size, output, &olen);
    *output_size = olen;
#else
#ifdef HAVE_MBEDTLS
    size_t olen;
    mbedtls_base64_encode(output, *output_size, &olen, input, input_size);
    *output_size = olen;
#else
    base64_encode(input, input_size, output, output_size);
#endif
#endif
}

/**
 * Convert an interval in ONVIF notation to a interval in seconds
 * @param interval String that represents the interval
 * @return Time interval in seconds
 */
int interval2sec(const char *interval)
{
    int d1 = -1, d2 = -1, d3 = -1, n, ret;
    char c1 = 'c', c2 = 'c', c3 = 'c';

    n = sscanf(interval, "PT%d%c%d%c%d%c", &d1, &c1, &d2, &c2, &d3, &c3);
    if (n % 2 == 1)
        return -1;
    if ((n < 2) || (n > 6))
        return -1;

    ret = -2;

    switch (c1) {
        case 's':
        case 'S':
            ret = d1;
            break;
        case 'm':
        case 'M':
            ret = d1 * 60;
            break;
        case 'h':
        case 'H':
            ret = d1 * 3600;
            break;
        default:
            return ret;
    }
    switch (c2) {
        case 's':
        case 'S':
            ret += d2;
            break;
        case 'm':
        case 'M':
            ret += d2 * 60;
            break;
        case 'h':
        case 'H':
            ret += d2 * 3600;
            break;
        default:
            return ret;
    }
    switch (c3) {
        case 's':
        case 'S':
            ret += d3;
            break;
        case 'm':
        case 'M':
            ret += d3 * 60;
            break;
        case 'h':
        case 'H':
            ret += d3 * 3600;
            break;
        default:
            return ret;
    }

    return ret;
}

/**
 * Convert a time_t to a datetime in ISO format
 * @param timestamp Time in time_t
 * @param iso_date Output time in ISO format
 * @return 0 on success, negative on error
 */
int to_iso_date(char *iso_date, int size, time_t timestamp)
{
    struct tm my_tm;
    gmtime_r(&timestamp, &my_tm);

    if (size < 21) return -1;

    snprintf(iso_date, size, "%04d-%02d-%02dT%02d:%02d:%02dZ",
            my_tm.tm_year + 1900, my_tm.tm_mon + 1, my_tm.tm_mday,
            my_tm.tm_hour, my_tm.tm_min, my_tm.tm_sec);

    return 0;
}

/**
 * Convert a datetime in ISO format to a time_t
 * @param iso_date Time in ISO format
 * @return Time in time_t
 */
time_t from_iso_date(const char *date)
{
    struct tm tt = {0};
    double seconds = 0;

    // Try date with seconds
    if (sscanf(date, "%04d-%02d-%02dT%02d:%02d:%lfZ",
               &tt.tm_year, &tt.tm_mon, &tt.tm_mday,
               &tt.tm_hour, &tt.tm_min, &seconds) != 6) {

        // Try date without seconds
        if (sscanf(date, "%04d-%02d-%02dT%02d:%02dZ",
                   &tt.tm_year, &tt.tm_mon, &tt.tm_mday,
                   &tt.tm_hour, &tt.tm_min) != 5) {

            return 0;
        }
    }

    tt.tm_sec   = (int) seconds;
    tt.tm_mon  -= 1;
    tt.tm_year -= 1900;
    tt.tm_isdst =-1;

    return timegm(&tt);
}

/**
 * Create a random UUID
 * @param g_uuid output to store the UUID
 * @return 0 on success, negative on error
 */
int gen_uuid(char *g_uuid)
{
    int i;
    char v[] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    //3fb17ebc-bc38-4939-bc8b-74f2443281d4
    //8 dash 4 dash 4 dash 4 dash 12

    //gen random for all spaces because lazy
    for(i = 0; i < UUID_LEN; ++i) {
        g_uuid[i] = v[rand()%16];
    }


    //put dashes in place
    g_uuid[8] = '-';
    g_uuid[13] = '-';
    g_uuid[18] = '-';
    g_uuid[23] = '-';


    //put 4 in place
    g_uuid[14] = '4';


    //needs end byte
    g_uuid[36] = '\0';

    return 0;
}

/* -------------------------------------------------------------------------
 * SHA-1 (RFC 3174) helpers used only for UUID v5 generation.
 * NOT suitable for general-purpose cryptographic use.
 * ---------------------------------------------------------------------- */
static void hash_uuid5_store32(uint8_t *b, uint32_t v)
{
    b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v;
}

static void hash_uuid5_compress(uint32_t h[5], const uint8_t blk[64])
{
    uint32_t w[80], a, b, c, d, e, f, k, t;
    int i;

    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)blk[i*4] << 24) | ((uint32_t)blk[i*4+1] << 16) |
               ((uint32_t)blk[i*4+2] << 8) | blk[i*4+3];
    for (i = 16; i < 80; i++) {
        t = w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16];
        w[i] = (t << 1) | (t >> 31);
    }

    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
    for (i = 0; i < 80; i++) {
        if      (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999U; }
        else if (i < 40) { f = b ^ c ^ d;           k = 0x6ED9EBA1U; }
        else if (i < 60) { f = (b&c)|(b&d)|(c&d);  k = 0x8F1BBCDCU; }
        else             { f = b ^ c ^ d;            k = 0xCA62C1D6U; }
        t = ((a << 5) | (a >> 27)) + f + e + k + w[i];
        e = d; d = c; c = (b << 30) | (b >> 2); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static void hash_uuid5(const uint8_t *data, size_t len, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301U, 0xEFCDAB89U, 0x98BADCFEU,
                      0x10325476U, 0xC3D2E1F0U };
    uint8_t block[64];
    size_t i, r = len % 64;
    uint64_t bits;

    for (i = 0; i + 64 <= len; i += 64)
        hash_uuid5_compress(h, data + i);

    memset(block, 0, 64);
    if (r) memcpy(block, data + i, r);
    block[r] = 0x80;
    if (r >= 56) {
        hash_uuid5_compress(h, block);
        memset(block, 0, 64);
    }
    bits = (uint64_t)len * 8;
    hash_uuid5_store32(block + 56, (uint32_t)(bits >> 32));
    hash_uuid5_store32(block + 60, (uint32_t)bits);
    hash_uuid5_compress(h, block);

    for (i = 0; i < 5; i++)
        hash_uuid5_store32(out + i*4, h[i]);
}

/* RFC 4122 DNS namespace: 6ba7b810-9dad-11d1-80b4-00c04fd430c8 */
static const uint8_t UUID_NS_DNS[16] = {
    0x6b, 0xa7, 0xb8, 0x10,  0x9d, 0xad,  0x11, 0xd1,
    0x80, 0xb4,  0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8
};

int get_mac_by_ifname(const char *if_name, uint8_t mac_out[6])
{
    struct ifreq ifr;
    int fd, ret;

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", if_name);
    ret = ioctl(fd, SIOCGIFHWADDR, &ifr);
    close(fd);
    if (ret < 0) return -1;
    memcpy(mac_out, ifr.ifr_hwaddr.sa_data, 6);
    return 0;
}

int get_mac_by_ip(const char *ip_str, uint8_t mac_out[6])
{
    struct ifaddrs *ifap, *ifa;
    char found[IFNAMSIZ] = {0};

    if (getifaddrs(&ifap) < 0) return -1;
    for (ifa = ifap; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        char buf[16];
        inet_ntop(AF_INET, &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr, buf, sizeof(buf));
        if (strcmp(buf, ip_str) == 0) { snprintf(found, sizeof(found), "%s", ifa->ifa_name); break; }
    }
    freeifaddrs(ifap);
    return (found[0] == '\0') ? -1 : get_mac_by_ifname(found, mac_out);
}

/* Find interface name owning addr_str (IPv4 or IPv6, scope ID stripped). */
int get_ifname_by_addr(const char *addr_str, char *ifname, size_t len)
{
    char clean[INET6_ADDRSTRLEN];
    strncpy(clean, addr_str, sizeof(clean) - 1);
    clean[sizeof(clean) - 1] = '\0';
    char *pct = strchr(clean, '%');
    const char *scope_if = pct ? pct + 1 : NULL;
    if (pct) *pct = '\0';

    if (scope_if && scope_if[0]) {
        strncpy(ifname, scope_if, len - 1);
        ifname[len - 1] = '\0';
        return 0;
    }

    int is_v6 = (strchr(clean, ':') != NULL);
    struct ifaddrs *ifap, *ifa;
    char found[IFNAMSIZ] = {0};

    if (getifaddrs(&ifap) < 0) return -1;
    for (ifa = ifap; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
        char buf[INET6_ADDRSTRLEN];
        if (!is_v6 && ifa->ifa_addr->sa_family == AF_INET) {
            inet_ntop(AF_INET, &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr,
                      buf, sizeof(buf));
            if (strcmp(buf, clean) == 0) { snprintf(found, sizeof(found), "%s", ifa->ifa_name); break; }
        } else if (is_v6 && ifa->ifa_addr->sa_family == AF_INET6) {
            inet_ntop(AF_INET6, &((struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr,
                      buf, sizeof(buf));
            if (strcmp(buf, clean) == 0) { snprintf(found, sizeof(found), "%s", ifa->ifa_name); break; }
        }
    }
    freeifaddrs(ifap);
    if (!found[0]) return -1;
    strncpy(ifname, found, len - 1);
    ifname[len - 1] = '\0';
    return 0;
}

/* MAC lookup for IPv4 or IPv6 address (scope ID handled). */
int get_mac_by_addr(const char *addr_str, uint8_t mac_out[6])
{
    char ifname[IFNAMSIZ];
    if (get_ifname_by_addr(addr_str, ifname, sizeof(ifname)) != 0) return -1;
    return get_mac_by_ifname(ifname, mac_out);
}

/* -------------------------------------------------------------------------
 * IPv6 interface auto-detection: scan interfaces for the first non-loopback
 * IPv6 address.  Prefers global unicast over link-local.
 * Returns 0 on success, -1 if no usable address is found.
 * ---------------------------------------------------------------------- */
int detect_outbound_address_v6(char *addr_str, size_t len, unsigned int *if_idx_out)
{
    struct ifaddrs *ifap, *ifa;
    char best[INET6_ADDRSTRLEN] = {0};
    unsigned int best_idx = 0;
    int found_global = 0;

    if (getifaddrs(&ifap) < 0) return -1;
    for (ifa = ifap; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET6) continue;
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)ifa->ifa_addr;
        if (IN6_IS_ADDR_LOOPBACK(&s6->sin6_addr)) continue;
        if (found_global && IN6_IS_ADDR_LINKLOCAL(&s6->sin6_addr)) continue;
        char buf[INET6_ADDRSTRLEN];
        if (!inet_ntop(AF_INET6, &s6->sin6_addr, buf, sizeof(buf))) continue;
        snprintf(best, sizeof(best), "%s", buf);
        best_idx = if_nametoindex(ifa->ifa_name);
        if (!IN6_IS_ADDR_LINKLOCAL(&s6->sin6_addr)) { found_global = 1; break; }
    }
    freeifaddrs(ifap);
    if (!best[0]) return -1;
    strncpy(addr_str, best, len - 1); addr_str[len - 1] = 0;
    if (if_idx_out) *if_idx_out = best_idx;
    return 0;
}

/* -------------------------------------------------------------------------
 * Get the first non-loopback IPv6 address for a named interface.
 * Prefers global unicast over link-local.
 * ---------------------------------------------------------------------- */
int get_ip6_address(char *addr_str, size_t len, const char *if_name)
{
    struct ifaddrs *ifap, *ifa;
    char candidate[INET6_ADDRSTRLEN];
    int found_global = 0, found_any = 0;

    if (getifaddrs(&ifap) < 0) return -1;
    for (ifa = ifap; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET6) continue;
        if (strcmp(ifa->ifa_name, if_name) != 0) continue;
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)ifa->ifa_addr;
        if (IN6_IS_ADDR_LOOPBACK(&sin6->sin6_addr)) continue;
        if (!inet_ntop(AF_INET6, &sin6->sin6_addr, candidate, sizeof(candidate))) continue;
        if (!IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr)) {
            strncpy(addr_str, candidate, len - 1); addr_str[len - 1] = 0;
            found_global = 1; break;
        } else if (!found_any) {
            strncpy(addr_str, candidate, len - 1); addr_str[len - 1] = 0;
            found_any = 1;
        }
    }
    freeifaddrs(ifap);
    return (found_global || found_any) ? 0 : -1;
}

/* -------------------------------------------------------------------------
 * Auto-detect the local address to use in ONVIF service URLs.
 *
 * Priority:
 *   1. REMOTE_ADDR is loopback (local proxy) -> getifaddrs scan
 *   2. REMOTE_ADDR is a real client         -> connect trick to REMOTE_ADDR
 *
 * Sets local_addr to a plain IP string (no scope ID -- safe for URLs).
 * ---------------------------------------------------------------------- */
#define WSD_MCAST_V4  "239.255.255.250"
#define WSD_PROBE_PORT 3702

static int connect_trick_v4(const char *dst_ip, char *local, size_t len)
{
    struct sockaddr_in dst = {0};
    dst.sin_family = AF_INET;
    inet_pton(AF_INET, dst_ip, &dst.sin_addr);
    dst.sin_port = htons(WSD_PROBE_PORT);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) < 0) { close(fd); return -1; }
    struct sockaddr_in src = {0};
    socklen_t src_len = sizeof(src);
    getsockname(fd, (struct sockaddr *)&src, &src_len);
    close(fd);
    if (src.sin_addr.s_addr == htonl(INADDR_ANY)) return -1;
    inet_ntop(AF_INET, &src.sin_addr, local, len);
    return 0;
}

static int connect_trick_v6(const char *dst_ip, unsigned int scope_id,
                             char *local, size_t len)
{
    struct sockaddr_in6 dst = {0};
    dst.sin6_family   = AF_INET6;
    inet_pton(AF_INET6, dst_ip, &dst.sin6_addr);
    dst.sin6_port     = htons(WSD_PROBE_PORT);
    dst.sin6_scope_id = scope_id;

    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
        struct sockaddr_in6 src = {0};
        socklen_t n = sizeof(src);
        getsockname(fd, (struct sockaddr *)&src, &n);
        close(fd);
        if (IN6_IS_ADDR_UNSPECIFIED(&src.sin6_addr)) return -1;
        inet_ntop(AF_INET6, &src.sin6_addr, local, len);
        return 0;
    }
    close(fd);

    /* connect() failed. The only case this happens for a real client that
       reached us: link-local source address with scope_id stripped by the
       HTTP server (lighttpd omits %iface from REMOTE_ADDR). Linux requires
       sin6_scope_id != 0 for connect() to link-local addresses.
       If scope_id was already set, or this is not a link-local destination,
       it is a genuine error. */
    if (scope_id != 0) return -1;
    if (!IN6_IS_ADDR_LINKLOCAL(&dst.sin6_addr) &&
        !IN6_IS_ADDR_MC_LINKLOCAL(&dst.sin6_addr)) return -1;

    struct ifaddrs *ifap, *ifa;
    if (getifaddrs(&ifap) != 0) return -1;
    int rc = -1;
    unsigned int last_idx = 0;
    for (ifa = ifap; ifa; ifa = ifa->ifa_next) {
        unsigned int idx = if_nametoindex(ifa->ifa_name);
        if (!idx || idx == last_idx) continue;
        last_idx = idx;
        dst.sin6_scope_id = idx;
        fd = socket(AF_INET6, SOCK_DGRAM, 0);
        if (fd < 0) continue;
        if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
            struct sockaddr_in6 src = {0};
            socklen_t n = sizeof(src);
            getsockname(fd, (struct sockaddr *)&src, &n);
            close(fd);
            if (!IN6_IS_ADDR_UNSPECIFIED(&src.sin6_addr)) {
                inet_ntop(AF_INET6, &src.sin6_addr, local, len);
                rc = 0; break;
            }
        } else {
            close(fd);
        }
    }
    freeifaddrs(ifap);
    return rc;
}

int detect_local_address(const char *remote_addr, char *local_addr, size_t len)
{
    /* Strip IPv6 scope ID; remember interface for scoped connect */
    char clean[INET6_ADDRSTRLEN];
    strncpy(clean, remote_addr, sizeof(clean) - 1);
    clean[sizeof(clean) - 1] = '\0';
    char *pct = strchr(clean, '%');
    unsigned int scope_id = 0;
    if (pct) {
        scope_id = if_nametoindex(pct + 1);
        *pct = '\0';
    }

    int is_v6      = (strchr(clean, ':') != NULL);
    int is_loopback = is_v6 ? (strcmp(clean, "::1") == 0)
                             : (strncmp(clean, "127.", 4) == 0);

    if (is_loopback) {
        /* Local proxy in front: probe outbound interface directly.
         * connect_trick to FF02::C (link-local multicast) requires scope_id != 0
         * and is therefore not usable here -- use getifaddrs scan instead. */
        if (connect_trick_v4(WSD_MCAST_V4, local_addr, len) == 0) return 0;
        if (detect_outbound_address_v6(local_addr, len, NULL) == 0) return 0;
        return -1;
    }

    /* Real client: ask kernel which source address it would use */
    if (is_v6)
        return connect_trick_v6(clean, scope_id, local_addr, len);
    else
        return connect_trick_v4(clean, local_addr, len);
}

/* Accepts "[v6]" or a DNS name / IPv4 address, with an optional ":port".
 * The value goes into XML replies, so no other characters are allowed.
 * Returns 0 if invalid, 1 if valid without port, 2 if valid with port. */
static int check_host_header(const char *host)
{
    const char *p = host;
    size_t n;
    long port;
    char *end;

    if (*p == '[') {
        n = strspn(p + 1, "0123456789abcdefABCDEF:.");
        if ((n == 0) || (p[n + 1] != ']'))
            return 0;
        p += n + 2;
    } else {
        n = strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-");
        if (n == 0)
            return 0;
        p += n;
    }
    if (*p == '\0')
        return 1;
    if ((*p != ':') || !isdigit((unsigned char) p[1]))
        return 0;
    errno = 0;
    port = strtol(p + 1, &end, 10);
    return ((errno == 0) && (*end == '\0') && (port >= 1) && (port <= 65535)) ? 2 : 0;
}

/* Base of the addresses in the replies ("scheme://host[:port]"): the host
 * the client used (Host header), else the local address. The port comes
 * from the Host header, else from the server (conf port, or SERVER_PORT
 * for HTTPS). */
int build_base_url(char *out, size_t len, const char *host, const char *https,
                   const char *server_port, const char *address_url, int conf_port)
{
    int tls = (https != NULL) && (strcasecmp(https, "on") == 0);
    const char *scheme = tls ? "https" : "http";
    int port = conf_port;
    int host_type = (host != NULL) ? check_host_header(host) : 0;
    int n;

    /* Room for "https://" and ":65535" */
    if ((host_type != 0) && (strlen(host) + 15 > len))
        host_type = 0;

    if (tls) {
        char *end = NULL;
        long p = 0;
        port = 443;
        if ((server_port != NULL) && isdigit((unsigned char) server_port[0])) {
            errno = 0;
            p = strtol(server_port, &end, 10);
            if ((errno == 0) && (*end == '\0') && (p >= 1) && (p <= 65535))
                port = (int) p;
        }
    }

    if ((host_type == 2) || (port == (tls ? 443 : 80)))
        n = snprintf(out, len, "%s://%s", scheme, host_type ? host : address_url);
    else
        n = snprintf(out, len, "%s://%s:%d", scheme, host_type ? host : address_url, port);
    return ((n > 0) && ((size_t) n < len)) ? 0 : -1;
}

void gen_uuid_v5_mac(char *uuid_str, const uint8_t mac[6])
{
    char name[32];
    uint8_t input[40];   /* 16-byte NS + up to 23-byte name */
    uint8_t hash[20];
    size_t name_len;

    snprintf(name, sizeof(name), "mac:%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    name_len = strlen(name);

    memcpy(input, UUID_NS_DNS, 16);
    memcpy(input + 16, name, name_len);
    hash_uuid5(input, 16 + name_len, hash);

    hash[6] = (hash[6] & 0x0F) | 0x50;   /* version = 5 */
    hash[8] = (hash[8] & 0x3F) | 0x80;   /* variant = RFC 4122 */

    snprintf(uuid_str, UUID_LEN + 1,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x"
             "-%02x%02x%02x%02x%02x%02x",
             hash[0],  hash[1],  hash[2],  hash[3],
             hash[4],  hash[5],  hash[6],  hash[7],
             hash[8],  hash[9],
             hash[10], hash[11], hash[12], hash[13], hash[14], hash[15]);
}

/**
 * Get the value of a parameter in the query string
 * @param par The name of the parameter
 * @param ret_size the size of the destination string
 * @param ret The output string
 * @return 0 on success, negative on error
 */
int get_from_query_string(char **ret, int *ret_size, char *par)
{
    char *query_string = getenv("QUERY_STRING");
    char *query;
    char *tokens;
    char *p;

    *ret = NULL;
    *ret_size = -1;

    if (query_string == NULL)
        return -1;

    query = strdup(query_string);
    tokens = query;
    p = query;

    while ((p = strsep (&tokens, "&\n"))) {
        char *var = strtok (p, "=");
        char *val = NULL;

        if (var && (val = strtok (NULL, "="))) {
            if (strcasecmp(par, var) == 0) {
                *ret = query_string + (val - query);
                *ret_size = strlen(val);
                return 0;
            }
        }
    }
    free (query);

    return -1;
}

/**
 * Convert a video codec from number to string
 * @param ver The version of media service
 * @param codec The number of the codec
 * @param buffer_len The size of the destination buffer
 * @param buffer The output buffer
 * @return 0 on success, negative on error
 */
int set_video_codec(char *buffer, int buffer_len, int codec, int ver)
{
    if (buffer_len < 16) return -1;

    if (codec == JPEG) {
        snprintf(buffer, buffer_len, "JPEG");
    } else if (codec == MPEG4) {
        snprintf(buffer, buffer_len, "MPEG4");
    } else if (codec == H264) {
        snprintf(buffer, buffer_len, "H264");
    } else if (codec == H265) {
        if (ver == 1) {
            snprintf(buffer, buffer_len, "H264");
        } else {
            snprintf(buffer, buffer_len, "H265");
        }
    } else {
        return -2;
    }

    return 0;
}

/**
 * Convert an audio codec from number to string
 * @param ver The version of media service
 * @param codec The number of the codec
 * @param buffer_len The size of the destination buffer
 * @param buffer The output buffer
 * @return 0 on success, negative on error
 */
int set_audio_codec(char *buffer, int buffer_len, int codec, int ver)
{
    if (buffer_len < 16) return -1;

    if (codec == G711) {
        if (ver == 1) {
            snprintf(buffer, buffer_len, "G711");
        } else {
            snprintf(buffer, buffer_len, "PCMU");
        }
    } else if (codec == G726) {
        snprintf(buffer, buffer_len, "G726");
    } else if (codec == AAC) {
        if (ver == 1) {
            snprintf(buffer, buffer_len, "AAC");
        } else {
            snprintf(buffer, buffer_len, "MPEG4-GENERIC");
        }
    } else {
        return -2;
    }

    return 0;
}

/**
 * Convert a TopicExpression string to a struct
 * @param input The string containing the expression
 * @return The pointer to a new allocated struct: remember to free it
 */
topic_expressions_t *parse_topic_expression(const char *input)
{
    char input_copy[MAX_LEN];
    char *str;
    int number = 0;
    int len;
    int error = 0;
    topic_expressions_t *out = (topic_expressions_t *) malloc(sizeof(topic_expressions_t));
    out->topics = NULL;

    if (strlen(input) > MAX_LEN - 1) {
        free(out);
        return NULL;
    }
    if (strlen(input) <= 3) {
        free(out);
        return NULL;
    }

    snprintf(input_copy, sizeof(input_copy), "%s", input);

    char *token = strtok(input_copy, "|");
    while (token != NULL) {
        number++;
        len = strlen(token);
        if (len <= 3) {
            error = 1;
            break;
        }

        topic_expression_t* temp = (topic_expression_t*) realloc(out->topics, number * sizeof(topic_expression_t));
        if (temp == NULL) {
            error = 1;
            break;
        }
        out->topics = temp;

        out->topics[number - 1].topic = malloc((len + 1) * sizeof(char));
        if (out->topics[number - 1].topic == NULL) {
            error = 1;
            break;
        }
        out->topics[number - 1].match_sub_tree = 0;
        str = out->topics[number - 1].topic;
        snprintf(str, len + 1, "%s", token);

        if (str[len - 3] == '/' && str[len - 2] == '/' && str[len - 1] == '.') {
            str[len - 3] = '\0';
            out->topics[number - 1].match_sub_tree = 1;
        }

        token = strtok(NULL, "|");
    }

    if (error) {
        // Clean up any allocated memory before returning
        if (out->topics != NULL) {
            for (int j = 0; j < number - 1; j++) {
                if (out->topics[j].topic != NULL) {
                    free(out->topics[j].topic);
                }
            }
            free(out->topics);
        }
        free(out);
        return NULL;
    }
    out->number = number;

    return out;
}

/**
 * Free the struct topic_expressions_t
 * @param p The pointer to the struct
 */
void free_topic_expression(topic_expressions_t* p)
{
    int i;

    if (p == NULL) {
        return;
    }

    if (p->topics != NULL) {
        for (i = p->number - 1; i >= 0; i--) {
            if (p->topics[i].topic != NULL) {
                free(p->topics[i].topic);
            }
        }
        free(p->topics);
    }

    free(p);
}

/**
 * Check if a TopicExpression contains a topic
 * @param topic The topic to find
 * @param topic_expression The TopicExpression string
 * @return 1 on success or if topic_expression is empty, 1 if not found
 */
int is_topic_in_expression(const char *topic_expression, char *topic)
{
    int i;
    topic_expressions_t *te;

    if ((topic_expression == NULL) || (topic_expression[0] == '\0')) {
        return 1;
    }

    if (topic == NULL) {
        return 0;
    }

    te = parse_topic_expression(topic_expression);

    if (te == NULL) return 0;

    for (i = 0; i < te->number; i++) {
        if (te->topics[i].topic == NULL) {
            continue;
        }
        if (te->topics[i].match_sub_tree) {
            if (strncmp(te->topics[i].topic, topic, strlen(te->topics[i].topic)) == 0) {
                free_topic_expression(te);
                return 1;
            }
        } else {
            if (strcmp(te->topics[i].topic, topic) == 0) {
                free_topic_expression(te);
                return 1;
            }
        }
    }
    free_topic_expression(te); // Fix memory leak
    return 0;
}

/* Return 1 if s is a valid IPv4 or IPv6 address. */
static int is_valid_ip(const char *s)
{
    struct in_addr  v4;
    struct in6_addr v6;
    return inet_pton(AF_INET,  s, &v4) == 1 ||
           inet_pton(AF_INET6, s, &v6) == 1;
}

/* Return 1 if s is a valid hostname ([a-zA-Z0-9.-], <=253 chars) or IP address. */
static int is_valid_hostname_or_ip(const char *s)
{
    if (is_valid_ip(s)) return 1;
    size_t slen = strlen(s);
    if (slen == 0 || slen > 253) return 0;
    for (const char *p = s; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') return 0;
    return 1;
}

/*
 * Fork /bin/sh -c cmd, capture stdout, kill child after timeout_sec seconds.
 * Returns bytes captured (null-terminated in buf), or -1 on fork failure.
 */
ssize_t spawn_capture(const char *cmd, char *buf, size_t len, int timeout_sec)
{
    if (len == 0) return -1;
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDERR_FILENO); close(dn); }
        execl("/bin/sh", "sh", "-c", cmd, NULL);
        _exit(127);
    }

    close(pipefd[1]);
    fcntl(pipefd[0], F_SETFL, O_NONBLOCK);

    ssize_t total = 0;
    struct timespec start, now;
    int exited = 0;

    clock_gettime(CLOCK_MONOTONIC, &start);

    /* Read until EOF, a full buffer or the timeout: the command may write
     * its output in several parts. A background child of the command can
     * keep the pipe open after the shell exits, so wait in short slices
     * and stop once the shell has exited and the pipe is empty. */
    while (total < (ssize_t)(len - 1)) {
        long left_ms;
        struct timeval tv;
        fd_set rfds;
        ssize_t n;
        int ret;

        clock_gettime(CLOCK_MONOTONIC, &now);
        left_ms = timeout_sec * 1000L - (now.tv_sec - start.tv_sec) * 1000L
                  - (now.tv_nsec - start.tv_nsec) / 1000000L;
        if (left_ms <= 0) break;
        if (exited)
            left_ms = 0;
        else if (left_ms > 100)
            left_ms = 100;
        tv.tv_sec = 0;
        tv.tv_usec = left_ms * 1000L;
        FD_ZERO(&rfds);
        FD_SET(pipefd[0], &rfds);
        ret = select(pipefd[0] + 1, &rfds, NULL, NULL, &tv);
        if (ret < 0) break;
        if (ret == 0) {
            if (exited) break;
            exited = (waitpid(pid, NULL, WNOHANG) != 0);
            continue;
        }

        n = read(pipefd[0], buf + total, len - 1 - (size_t)total);
        if (n > 0)
            total += n;
        else if ((n == 0) || ((errno != EAGAIN) && (errno != EINTR)))
            break;
    }

    buf[total] = '\0';
    close(pipefd[0]);

    if (!exited && (waitpid(pid, NULL, WNOHANG) == 0)) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }

    return total;
}

/*
 * Split raw (newline-separated) into lines, validate each with is_valid(),
 * and write the accepted lines newline-separated into buf. The helper scripts
 * already de-duplicate, so no de-dup is done here. Returns the number of
 * servers written (0 if none fit or none are valid).
 */
static int filter_servers(char *raw, char *buf, size_t len,
                          int (*is_valid)(const char *))
{
    int count = 0;
    size_t used = 0;
    char *save = NULL;
    char *line;

    if (len == 0) return 0;
    buf[0] = '\0';

    for (line = strtok_r(raw, "\r\n", &save);
         line != NULL;
         line = strtok_r(NULL, "\r\n", &save)) {
        size_t l;
        /* Trim surrounding whitespace. */
        while (*line == ' ' || *line == '\t') line++;
        l = strlen(line);
        while (l > 0 && (line[l-1] == ' ' || line[l-1] == '\t')) line[--l] = '\0';
        if (l == 0 || !is_valid(line)) continue;
        /* Need room for an optional separator, the entry, and the NUL. */
        if (used + (count > 0 ? 1 : 0) + l + 1 > len) break;
        if (count > 0) buf[used++] = '\n';
        memcpy(buf + used, line, l);
        used += l;
        buf[used] = '\0';
        count++;
    }
    return count;
}

/*
 * Fill buf with every configured DNS server address (newline-separated).
 * Returns the number of servers written (0 if none).
 */
int get_dns_server(char *buf, size_t len)
{
    char tmp[512] = "";
    if (spawn_capture("scripts/get_dns.sh", tmp, sizeof(tmp), 2) <= 0) return 0;
    return filter_servers(tmp, buf, len, is_valid_ip);
}

/*
 * Fill buf with every configured NTP server (newline-separated).
 * Returns the number of servers written (0 if none).
 */
int get_ntp_server(char *buf, size_t len)
{
    char tmp[512] = "";
    if (spawn_capture("scripts/get_ntp.sh", tmp, sizeof(tmp), 2) <= 0) return 0;
    return filter_servers(tmp, buf, len, is_valid_hostname_or_ip);
}

static pthread_mutex_t reboot_sync_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reboot_sync_cond;
static int reboot_sync_done = 0;

static void *reboot_sync_thread(void *arg)
{
    sync();
    sleep(3);
    sync();

    pthread_mutex_lock(&reboot_sync_mutex);
    reboot_sync_done = 1;
    pthread_cond_signal(&reboot_sync_cond);
    pthread_mutex_unlock(&reboot_sync_mutex);

    return NULL;
}

/**
 * Thread function to run a reboot
 * sync() can hang forever on a wedged system, so it runs in a helper thread
 * and the reboot follows after at most REBOOT_SYNC_TIMEOUT seconds.
 * @param arg Not used
 * @return NULL
 */
void *reboot_thread(void *arg)
{
    pthread_t sync_pthread;
    pthread_condattr_t attr;
    struct timespec deadline;
    int ret = 0;

    /* setuid() waits for every thread to apply it, so it must run before
     * the helper thread exists and can block in sync(). */
    setuid(0);

    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&reboot_sync_cond, &attr);
    pthread_condattr_destroy(&attr);

    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += REBOOT_SYNC_TIMEOUT;

    if (pthread_create(&sync_pthread, NULL, reboot_sync_thread, NULL) == 0)
        pthread_detach(sync_pthread);
    else
        reboot_sync_thread(NULL);

    pthread_mutex_lock(&reboot_sync_mutex);
    while (!reboot_sync_done && ret == 0)
        ret = pthread_cond_timedwait(&reboot_sync_cond, &reboot_sync_mutex, &deadline);
    pthread_mutex_unlock(&reboot_sync_mutex);

    reboot(RB_AUTOBOOT);

    return NULL;
}

int run_command(const char *cmd)
{
    int ret = system(cmd);

    if (ret != 0)
        log_error("command failed with status %d: %s", ret, cmd);
    return ret;
}
