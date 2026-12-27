#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "File.h"
#include "Process.h"
#include "Serve.h"

#define DEVICE     "/dev/fuse"
#define WISH_MAX   512u
#define TARGET_MAX 256u

typedef struct {
    const char *host;
    const char *port;
    const char *uid;
    const char *gid;
    const char *path;
    const char *target;
} wish_t;

static bool split(char *text, wish_t *wish)
{
    const char **fields[] = {&wish->host, &wish->port, &wish->uid,
                             &wish->gid, &wish->path, &wish->target};
    for (uint32_t i = 0u; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        char *end = strchr(text, '\n');
        *fields[i] = text;
        if (end == NULL) return false;
        *end = '\0';
        text = end + 1;
    }
    return wish->host[0] != '\0' && wish->path[0] == '/' && wish->target[0] == '/' &&
           strlen(wish->path) < NFS_PATH_MAX && strlen(wish->target) < TARGET_MAX;
}

static uint32_t number(const char *text, uint32_t otherwise)
{
    return text[0] != '\0' ? (uint32_t)strtoul(text, NULL, 10) : otherwise;
}

static bool find_host(const char *host, uint32_t *address)
{
    const struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *found = NULL;
    if (getaddrinfo(host, "2049", &hints, &found) != 0 || found == NULL) return false;
    *address = ((const struct sockaddr_in *)(const void *)found->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(found);
    return true;
}

static const char *reason(int32_t error)
{
    switch (error) {
    case RPC_UNREACHED: return "timed out";
    case -1:
    case RPC_REFUSED:   return "Permission denied";
    case -2:
    case -20:           return "No such file";
    default:            return "failed";
    }
}

static int32_t refuse(const wish_t *wish, const char *why)
{
    char log[TARGET_MAX + 8u];
    (void)rmdir(wish->target);
    snprintf(log, sizeof(log), "%s.log", wish->target);
    const int32_t fd = file_creat(log);
    if (fd >= 0) {
        (void)file_write(fd, why, strlen(why));
        (void)file_close(fd);
    }
    return 1;
}

static int32_t connect_folder(const wish_t *wish)
{
    static nfs_t nfs;
    char source[RPC_HOST_MAX];
    uint32_t address = 0u;
    if (!rpc_open(&nfs.rpc)) return refuse(wish, "failed");
    if (!find_host(wish->host, &address)) return refuse(wish, "Could not resolve");
    const uint32_t uid = process_get_uid(0);
    nfs.rpc.uid = number(wish->uid, uid);
    nfs.rpc.gid = number(wish->gid, nfs.rpc.uid);
    const uint16_t port = (uint16_t)number(wish->port, 0u);
    const int32_t rc = nfs_connect(&nfs, address, port, wish->path);
    if (rc != 0) return refuse(wish, reason(rc));
    snprintf(source, sizeof(source), "%s:%s", wish->host, wish->path);
    (void)mkdir(wish->target, 0700);
    const int device = open(DEVICE, O_RDWR);
    if (device < 0 || !serve_prepare(&nfs, uid, uid) ||
        folder_serve(device, wish->target, source) != 0) {
        return refuse(wish, "failed");
    }
    serve(device);
    return 0;
}

void _start(void)
{
    static char text[WISH_MAX];
    wish_t wish;
    (void)process_get_launch_argument(text, sizeof(text));
    process_exit(split(text, &wish) ? connect_folder(&wish) : 1);
}
