/* ONVIF pan and tilt for the T8410P, through the optional motor module.
 *
 * The motor belongs to the vendor program, so moves go to the pan and tilt module
 * inside it: one datagram each way over its root-only local socket (protocol "PTZ1").
 * Requests from the network never reach a shell: upstream's system() calls are
 * compiled out, and only the numbers checked here are passed on.
 *
 * ONVIF's generic spaces run from -1 to 1 over the whole travel of an axis, right and
 * up positive as seen in the picture. Included in the GPL-3.0 upstream CGI.
 */
#ifndef EUFY_ONVIF_PTZ_H
#define EUFY_ONVIF_PTZ_H
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#ifndef EUFY_PTZ_SOCKET
#define EUFY_PTZ_SOCKET "/tmp/eufy-ptz/control"
#endif
#ifndef EUFY_PTZ_POSITIONS
#define EUFY_PTZ_POSITIONS "/data/eufy-ptz-state/config" /* Written by eufyctl ptz; only read here. */
#endif
#define EUFY_PTZ_MAGIC 0x315a5450u
#define EUFY_PTZ_MAX_X 3900
#define EUFY_PTZ_MAX_Y 750
#define EUFY_PTZ_MAX_POSITIONS 8
#define EUFY_PTZ_SPACE "http://www.onvif.org/ver10/tptz/PanTiltSpaces/"
enum {EUFY_PTZ_STATUS, EUFY_PTZ_BY, EUFY_PTZ_TO, EUFY_PTZ_STOP};
enum {EUFY_PTZ_OK, EUFY_PTZ_PARKED, EUFY_PTZ_BUSY, EUFY_PTZ_FAILED, EUFY_PTZ_INVALID, EUFY_PTZ_UNAVAILABLE};
struct eufy_ptz_request {uint32_t magic, operation; int32_t x, y;};
struct eufy_ptz_reply {uint32_t magic, result; int32_t x, y, target_x, target_y; uint32_t moving, flipped;};
struct eufy_ptz_position {int id, x, y; char name[64];};
_Static_assert(sizeof(struct eufy_ptz_request) == 16 && sizeof(struct eufy_ptz_reply) == 32, "PTZ1 layout");

static int eufy_ptz_call(uint32_t operation, int32_t x, int32_t y, struct eufy_ptz_reply *reply) {
    const struct eufy_ptz_request request = {EUFY_PTZ_MAGIC, operation, x, y};
    struct sockaddr_un own = {.sun_family = AF_UNIX}, module = {.sun_family = AF_UNIX};
    int result = EUFY_PTZ_UNAVAILABLE, fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return result;
    snprintf(module.sun_path, sizeof(module.sun_path), "%s", EUFY_PTZ_SOCKET);
#ifdef EUFY_PTZ_HOST_TEST
    socklen_t own_size = sizeof(own);
    snprintf(own.sun_path, sizeof(own.sun_path), "%s.%ld", EUFY_PTZ_SOCKET, (long)getpid());
#else
    /* Only the family: the kernel picks a private address, so the reply can come back. */
    socklen_t own_size = sizeof(own.sun_family);
#endif
    struct pollfd waiting = {.fd = fd, .events = POLLIN};
    if (!bind(fd, (struct sockaddr *)&own, own_size) &&
        sendto(fd, &request, sizeof(request), MSG_DONTWAIT, (struct sockaddr *)&module, sizeof(module)) == (ssize_t)sizeof(request) &&
        poll(&waiting, 1, 1500) == 1 &&
        recv(fd, reply, sizeof(*reply), MSG_DONTWAIT) == (ssize_t)sizeof(*reply) && reply->magic == EUFY_PTZ_MAGIC)
        result = reply->result <= EUFY_PTZ_INVALID ? (int)reply->result : EUFY_PTZ_FAILED;
    close(fd);
#ifdef EUFY_PTZ_HOST_TEST
    unlink(own.sun_path);
#endif
    return result;
}

/* A complete, finite number from -1 to 1. */
static int eufy_ptz_number(const char *text, double *out) {
    char *end;
    if (!text || !*text || strlen(text) > 32) return -1;
    double value = strtod(text, &end);
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (end == text || *end || !isfinite(value) || value < -1.0 || value > 1.0) return -1;
    *out = value;
    return 0;
}

/* One "preset=ID,X,Y,NAME" line. */
static int eufy_ptz_position_line(const char *text, struct eufy_ptz_position *out) {
    int used = 0;
    if (sscanf(text, "%d,%d,%d,%n", &out->id, &out->x, &out->y, &used) != 3 || !used) return -1;
    size_t length = strlen(text + used);
    if (out->id < 0 || out->id > 255 || out->x < 0 || out->x > EUFY_PTZ_MAX_X || out->y < 0 || out->y > EUFY_PTZ_MAX_Y ||
        !length || length >= sizeof(out->name)) return -1;
    memcpy(out->name, text + used, length + 1);
    return 0;
}

/* The saved positions, or none if the file is absent or not exactly as expected. */
static int eufy_ptz_positions(struct eufy_ptz_position *out) {
    char text[2049], *save = NULL;
    struct stat st;
    int count = 0, fd = open(EUFY_PTZ_POSITIONS, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t n = -1;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 077) && st.st_size < (off_t)sizeof(text))
        n = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (n <= 0 || memchr(text, 0, (size_t)n)) return 0;
    text[n] = 0;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (strncmp(line, "preset=", 7)) continue;
        if (count == EUFY_PTZ_MAX_POSITIONS || eufy_ptz_position_line(line + 7, &out[count])) return 0;
        for (int i = 0; i < count; i++) if (out[i].id == out[count].id) return 0;
        count++;
    }
    return count;
}

static int32_t eufy_ptz_steps(double part, int32_t travel) {return (int32_t)lround(part * travel);}
/* Between a motor position and the picture's -1 to 1; a mirrored picture turns both axes round. */
static int32_t eufy_ptz_motor(double place, int32_t travel, int flipped) {
    return eufy_ptz_steps(((flipped ? -place : place) + 1.0) / 2.0, travel);
}
static double eufy_ptz_place(int32_t motor, int32_t travel, int flipped) {
    double place = 2.0 * (motor < 0 ? 0 : motor > travel ? travel : motor) / travel - 1.0;
    return flipped ? 0.0 - place : place;
}

static int eufy_ptz_fault(int result) {
    static char *const reasons[] = {"", "Lens parked", "Lens busy", "Motor failed", "Invalid move", "Pan and tilt not running"};
    static char *const details[] = {"", "The lens is parked while the camera is off.",
        "The Eufy app or a calibration is moving the lens.", "The motor did not answer as expected.",
        "The motor module refused the move.", "The pan and tilt module is not installed or has not started."};
    send_fault("ptz_service", "Receiver", "ter:Action", "ter:ActionFailed", reasons[result], details[result]);
    return -1;
}
static int eufy_ptz_bad_value(char *subcode, char *reason) {
    send_fault("ptz_service", "Sender", "ter:InvalidArgVal", subcode, reason, reason);
    return -1;
}
static int eufy_ptz_profile(void) {
    const char *token = get_element("ProfileToken", "Body");
    if (token && service_ctx.profiles_num == 1 && !strcmp(token, service_ctx.profiles[0].name)) return 0;
    return eufy_ptz_bad_value("ter:NoProfile", "The requested profile token does not exist");
}
static int eufy_ptz_done(char *template) {
    output_http_headers(cat(NULL, template, 0));
    return (int)cat("stdout", template, 0);
}
static int eufy_ptz_send(uint32_t operation, int32_t x, int32_t y, char *template) {
    struct eufy_ptz_reply reply;
    int result = eufy_ptz_call(operation, x, y, &reply);
    /* A parked lens is already still. */
    if (result == EUFY_PTZ_OK || (operation == EUFY_PTZ_STOP && result == EUFY_PTZ_PARKED)) return eufy_ptz_done(template);
    return eufy_ptz_fault(result);
}

/* Reads PanTilt of the named vector. Returns 1 if the request has none, which is allowed
 * for a request about zoom only; this camera has no zoom and ignores that part. */
static int eufy_ptz_vector(char *name, const char *space, double *x, double *y) {
    ezxml_t vector = get_element_ptr(NULL, name, "Body");
    ezxml_t node = vector ? get_element_in_element_ptr("PanTilt", vector) : NULL;
    if (!node) return vector ? 1 : -1;
    const char *given = get_attribute(node, "space");
    if (given && *given && strcmp(given, space)) return -1;
    return eufy_ptz_number(get_attribute(node, "x"), x) || eufy_ptz_number(get_attribute(node, "y"), y) ? -1 : 0;
}

static int eufy_ptz_relative_move(void) {
    double x = 0, y = 0;
    if (eufy_ptz_profile()) return -1;
    int got = eufy_ptz_vector("Translation", EUFY_PTZ_SPACE "TranslationGenericSpace", &x, &y);
    if (got < 0) return eufy_ptz_bad_value("ter:InvalidTranslation", "The requested translation is out of bounds");
    int32_t dx = eufy_ptz_steps(x, EUFY_PTZ_MAX_X), dy = eufy_ptz_steps(y, EUFY_PTZ_MAX_Y);
    if (got || (!dx && !dy)) return eufy_ptz_done("ptz_service_files/RelativeMove.xml");
    return eufy_ptz_send(EUFY_PTZ_BY, dx, dy, "ptz_service_files/RelativeMove.xml");
}

static int eufy_ptz_absolute_move(void) {
    double x = 0, y = 0;
    struct eufy_ptz_reply now;
    if (eufy_ptz_profile()) return -1;
    int got = eufy_ptz_vector("Position", EUFY_PTZ_SPACE "PositionGenericSpace", &x, &y);
    if (got < 0) return eufy_ptz_bad_value("ter:InvalidPosition", "The requested position is out of bounds");
    if (got) return eufy_ptz_done("ptz_service_files/AbsoluteMove.xml");
    int result = eufy_ptz_call(EUFY_PTZ_STATUS, 0, 0, &now);
    if (result != EUFY_PTZ_OK) return eufy_ptz_fault(result);
    return eufy_ptz_send(EUFY_PTZ_TO, eufy_ptz_motor(x, EUFY_PTZ_MAX_X, now.flipped != 0),
                         eufy_ptz_motor(y, EUFY_PTZ_MAX_Y, now.flipped != 0), "ptz_service_files/AbsoluteMove.xml");
}

/* The motor has one speed, so only the direction counts. The lens heads for the end of its
 * travel until Stop; should Stop get lost, the module's own limits end the move. */
static int eufy_ptz_continuous_move(void) {
    double x = 0, y = 0;
    if (eufy_ptz_profile()) return -1;
    int got = eufy_ptz_vector("Velocity", EUFY_PTZ_SPACE "VelocityGenericSpace", &x, &y);
    if (got < 0) return eufy_ptz_bad_value("ter:InvalidVelocity", "The requested velocity is out of bounds");
    if (got) return eufy_ptz_done("ptz_service_files/ContinuousMove.xml");
    if (x == 0 && y == 0) return eufy_ptz_send(EUFY_PTZ_STOP, 0, 0, "ptz_service_files/ContinuousMove.xml");
    return eufy_ptz_send(EUFY_PTZ_BY, x > 0 ? EUFY_PTZ_MAX_X : x < 0 ? -EUFY_PTZ_MAX_X : 0,
                         y > 0 ? EUFY_PTZ_MAX_Y : y < 0 ? -EUFY_PTZ_MAX_Y : 0, "ptz_service_files/ContinuousMove.xml");
}

static int eufy_ptz_stop(void) {
    if (eufy_ptz_profile()) return -1;
    const char *wanted = get_element("PanTilt", "Body");
    if (wanted && (!strcasecmp(wanted, "false") || !strcmp(wanted, "0"))) return eufy_ptz_done("ptz_service_files/Stop.xml");
    return eufy_ptz_send(EUFY_PTZ_STOP, 0, 0, "ptz_service_files/Stop.xml");
}

static int eufy_ptz_get_status(void) {
    struct eufy_ptz_reply now;
    char x[16], y[16], at[32];
    time_t seconds = time(NULL);
    struct tm utc;
    if (eufy_ptz_profile()) return -1;
    int result = eufy_ptz_call(EUFY_PTZ_STATUS, 0, 0, &now);
    if (result != EUFY_PTZ_OK && result != EUFY_PTZ_PARKED) return eufy_ptz_fault(result);
    snprintf(x, sizeof(x), "%.4f", eufy_ptz_place(now.x, EUFY_PTZ_MAX_X, now.flipped != 0));
    snprintf(y, sizeof(y), "%.4f", eufy_ptz_place(now.y, EUFY_PTZ_MAX_Y, now.flipped != 0));
    strftime(at, sizeof(at), "%Y-%m-%dT%H:%M:%SZ", gmtime_r(&seconds, &utc));
    char *moving = now.moving ? "MOVING" : "IDLE";
    output_http_headers(cat(NULL, "ptz_service_files/GetStatus_nozoom.xml", 8, "%X%", x, "%Y%", y, "%MOVE_STATUS_PT%", moving, "%TIME%", at));
    return (int)cat("stdout", "ptz_service_files/GetStatus_nozoom.xml", 8, "%X%", x, "%Y%", y, "%MOVE_STATUS_PT%", moving, "%TIME%", at);
}

static int eufy_ptz_get_presets(void) {
    struct eufy_ptz_position saved[EUFY_PTZ_MAX_POSITIONS];
    struct eufy_ptz_reply now;
    if (eufy_ptz_profile()) return -1;
    int count = eufy_ptz_positions(saved);
    int flipped = count && eufy_ptz_call(EUFY_PTZ_STATUS, 0, 0, &now) <= EUFY_PTZ_PARKED && now.flipped;
    long size = 0;
    /* Once to measure, once to send. */
    for (int pass = 0; pass < 2; pass++) {
        char *to = pass ? "stdout" : NULL;
        if (pass) output_http_headers(size);
        size += cat(to, "ptz_service_files/GetPresets_1.xml", 0);
        for (int i = 0; i < count; i++) {
            char token[8], x[16], y[16], name[6 * sizeof(saved[i].name)];
            snprintf(token, sizeof(token), "%d", saved[i].id);
            snprintf(x, sizeof(x), "%.4f", eufy_ptz_place(saved[i].x, EUFY_PTZ_MAX_X, flipped));
            snprintf(y, sizeof(y), "%.4f", eufy_ptz_place(saved[i].y, EUFY_PTZ_MAX_Y, flipped));
            snprintf(name, sizeof(name), "%s", saved[i].name);
            if (html_escape(name, sizeof(name)) < 0) name[0] = 0;
            size += cat(to, "ptz_service_files/GetPresets_2.xml", 8, "%TOKEN%", token, "%NAME%", name, "%X%", x, "%Y%", y);
        }
        size += cat(to, "ptz_service_files/GetPresets_3.xml", 0);
    }
    return 0;
}

static int eufy_ptz_goto_preset(void) {
    struct eufy_ptz_position saved[EUFY_PTZ_MAX_POSITIONS];
    char token[8];
    if (eufy_ptz_profile()) return -1;
    const char *wanted = get_element("PresetToken", "Body");
    int count = wanted ? eufy_ptz_positions(saved) : 0;
    for (int i = 0; i < count; i++) {
        snprintf(token, sizeof(token), "%d", saved[i].id);
        if (!strcmp(token, wanted)) return eufy_ptz_send(EUFY_PTZ_TO, saved[i].x, saved[i].y, "ptz_service_files/GotoPreset.xml");
    }
    return eufy_ptz_bad_value("ter:NoToken", "The requested preset token does not exist");
}
#endif
