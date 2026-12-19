/*
 * Tests for the semaphore that guards the shared subscription memory.
 *
 * The test process plays onvif_notify_server, forked children play CGI
 * requests. The tests use the real names of the shared memory object and
 * of the semaphore: while onvif_notify_server runs they stop at the start
 * and leave it alone.
 *
 * Build: see Makefile target 'test'
 * Run:   make test
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include "../utils.h"
#include "../onvif_simple_server.h"

service_context_t service_ctx;

extern sem_t *sem_memory_lock;

static int g_tests = 0;
static int g_pass  = 0;
static int g_fail  = 0;

#define CHECK(desc, expr) do {                                        \
    g_tests++;                                                        \
    if (expr) { g_pass++; printf("  PASS  %s\n", (desc)); }         \
    else       { g_fail++; printf("  FAIL  %s\n", (desc)); }        \
} while (0)

/* A CGI request: open the shared memory, take and release the lock, close */
static void cgi_request(void)
{
    pid_t pid = fork();

    if (pid == 0) {
        shm_t *s = (shm_t *) create_shared_memory(0);
        if (s == NULL)
            _exit(1);
        if (sem_memory_wait() != 0)
            _exit(2);
        sem_memory_post();
        destroy_shared_memory(s, 0);
        _exit(0);
    }
    waitpid(pid, NULL, 0);
}

/* A CGI request that takes the lock and holds it until told to go on.
 * With die set it exits while it holds the lock. */
static pid_t cgi_holder(int ready_fd, int go_fd, int die)
{
    pid_t pid = fork();
    char c = 'x';

    if (pid == 0) {
        shm_t *s = (shm_t *) create_shared_memory(0);
        if ((s == NULL) || (sem_memory_wait() != 0))
            _exit(1);
        if (write(ready_fd, &c, 1) != 1)
            _exit(1);
        if (die)
            _exit(0);
        if (read(go_fd, &c, 1) != 1)
            _exit(1);
        sem_memory_post();
        destroy_shared_memory(s, 0);
        _exit(0);
    }
    return pid;
}

static void test_shared_semaphore(shm_t *s)
{
    int ready[2], go[2];
    char c = 'x';
    pid_t pid;
    int locked;

    (void) s;
    printf("\n[shared semaphore]\n");

    /* Finished CGI requests must not take the semaphore away from the daemon */
    cgi_request();
    cgi_request();

    if ((pipe(ready) != 0) || (pipe(go) != 0)) {
        CHECK("pipe", 0);
        return;
    }
    pid = cgi_holder(ready[1], go[0], 0);
    if (read(ready[0], &c, 1) != 1) {
        CHECK("CGI took the lock", 0);
        return;
    }
    locked = (sem_trywait(sem_memory_lock) != 0) && (errno == EAGAIN);
    CHECK("daemon sees the lock of a CGI request after other requests ended", locked);
    if (!locked)
        sem_post(sem_memory_lock);

    if (write(go[1], &c, 1) != 1)
        CHECK("write", 0);
    waitpid(pid, NULL, 0);
    CHECK("daemon takes the lock once the CGI request released it", sem_memory_wait() == 0);
    sem_memory_post();

    close(ready[0]); close(ready[1]);
    close(go[0]); close(go[1]);
}

/* Wait for the lock while a CGI request that still runs holds it */
static void test_live_holder(shm_t *s)
{
    int ready[2], go[2];
    char c = 'x';
    pid_t pid;
    int locked;

    printf("\n[live holder]\n");

    if ((pipe(ready) != 0) || (pipe(go) != 0)) {
        CHECK("pipe", 0);
        return;
    }
    pid = cgi_holder(ready[1], go[0], 0);
    if (read(ready[0], &c, 1) != 1) {
        CHECK("CGI took the lock", 0);
        return;
    }
    CHECK("the holder is recorded", s->lock_owner == pid);
    CHECK("the wait fails while the holder runs", sem_memory_wait() != 0);
    locked = (sem_trywait(sem_memory_lock) != 0) && (errno == EAGAIN);
    CHECK("a failed wait leaves the lock taken", locked);
    if (!locked)
        sem_post(sem_memory_lock);

    if (write(go[1], &c, 1) != 1)
        CHECK("write", 0);
    waitpid(pid, NULL, 0);
    CHECK("the release clears the holder", s->lock_owner == 0);
    CHECK("the lock is free once the holder released it", sem_memory_wait() == 0);
    sem_memory_post();

    close(ready[0]); close(ready[1]);
    close(go[0]); close(go[1]);
}

/* Wait for the lock after a CGI request ended while it held it */
static void test_dead_holder(shm_t *s)
{
    int ready[2];
    char c = 'x';
    pid_t pid;
    int free_again;

    printf("\n[dead holder]\n");

    if (pipe(ready) != 0) {
        CHECK("pipe", 0);
        return;
    }
    pid = cgi_holder(ready[1], -1, 1);
    if (read(ready[0], &c, 1) != 1) {
        CHECK("CGI took the lock", 0);
        return;
    }
    // Reaped as the web server does: a zombie still counts as running
    waitpid(pid, NULL, 0);

    CHECK("the wait takes the lock over from an ended holder", sem_memory_wait() == 0);
    CHECK("the new holder is recorded", s->lock_owner == getpid());
    sem_memory_post();
    free_again = (sem_trywait(sem_memory_lock) == 0);
    CHECK("the lock is free once released, and taken only once", free_again &&
            (sem_trywait(sem_memory_lock) != 0) && (errno == EAGAIN));
    if (free_again)
        sem_post(sem_memory_lock);

    close(ready[0]); close(ready[1]);
}

int main(void)
{
    shm_t *s;

    printf("Running shared memory lock tests\n");

    /* Fails, and touches nothing, while onvif_notify_server runs */
    s = (shm_t *) create_shared_memory(1);
    if (s == NULL) {
        printf("  FAIL  cannot create the shared memory: stop onvif_notify_server,\n"
               "        or remove /dev/shm/onvif_subscription left by an interrupted run\n");
        return 1;
    }

    test_shared_semaphore(s);
    test_live_holder(s);
    test_dead_holder(s);

    destroy_shared_memory(s, 1);

    printf("\n%d tests: %d passed, %d failed\n", g_tests, g_pass, g_fail);
    return g_fail ? 1 : 0;
}
