/* The platform on Android: the game runs on its own thread, plays through AAudio
 * and takes input queued by the Java activity. A second thread smooths the pans
 * and draws into the window of a SurfaceView, so that neither the game nor its
 * sound waits for the picture. Blocking audio writes set the speed; without audio
 * the clock does. */
#include <aaudio/AAudio.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "machine.h"

#define WIDTH 640
#define HEIGHT 400
#define FRAME_NANOSECONDS 17730000LL
#define FAST_FORWARD 4 /* times the normal speed */

int pn_main(int argc, char **argv); /* machine.c */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t resumed = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t screen_lock = PTHREAD_MUTEX_INITIALIZER; /* the window, its size and redraw */
static ANativeWindow *window;
static int redraw, paused, smooth;
static int sized_width, sized_height; /* what the window's buffers were last set to */
static int queued_x, queued_y, queued_click[2];
static int queued_tap, tap_x, tap_y;
static atomic_int fast; /* fast-forwarding: no sound, the clock sets the speed */
static AAudioStream *stream;
static char *args[10];

static void close_audio(void) {
    if (stream) AAudioStream_close(stream);
    stream = NULL;
}

static void open_audio(void) {
    AAudioStreamBuilder *builder;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return;
    AAudioStreamBuilder_setSampleRate(builder, 44100);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    if (AAudioStreamBuilder_openStream(builder, &stream) != AAUDIO_OK) stream = NULL;
    AAudioStreamBuilder_delete(builder);
    if (!stream) return;
    AAudioStream_setBufferSizeInFrames(stream, 2048);
    if (AAudioStream_requestStart(stream) != AAUDIO_OK) close_audio();
}

void host_audio(const int16_t *stereo, int frames) {
    static int retry;
    if (fast) return; /* writing would hold the game to the sound's speed */
    if (!stream) {
        if (retry-- > 0) return;
        retry = 1000;
        open_audio();
        if (!stream) return;
    }
    if (AAudioStream_write(stream, stereo, frames, 200000000LL) < 0) close_audio(); /* device changed */
}

/* Screens on their way from the game thread to the picture thread. When it is
 * still busy with all of them, a new screen is dropped instead of waited for. */
#define QUEUED 3
struct screen {
    uint8_t graphics[WIDTH * HEIGHT * 3]; /* the whole screen, if not smoothly */
    uint8_t text[WIDTH * HEIGHT * 3];
    int smoothly;
};
static struct screen queue[QUEUED];
static int head, waiting; /* the oldest screen and how many are queued or being drawn */
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queued = PTHREAD_COND_INITIALIZER, drawn = PTHREAD_COND_INITIALIZER;

static void submit(const uint8_t *mem) {
    pthread_mutex_lock(&lock);
    int smoothly = smooth;
    pthread_mutex_unlock(&lock);
    pthread_mutex_lock(&queue_lock);
    if (waiting == QUEUED) {
        pthread_mutex_unlock(&queue_lock);
        return;
    }
    /* Only this thread adds screens, so the free one stays free unlocked. */
    struct screen *screen = &queue[(head + waiting) % QUEUED];
    pthread_mutex_unlock(&queue_lock);
    screen->smoothly = smoothly;
    if (smoothly) video_render_layers(mem, screen->graphics, screen->text);
    else video_render(mem, screen->graphics);
    pthread_mutex_lock(&queue_lock);
    waiting++;
    pthread_cond_signal(&queued);
    pthread_mutex_unlock(&queue_lock);
}

static void finish_drawing(void) {
    pthread_mutex_lock(&queue_lock);
    while (waiting) pthread_cond_wait(&drawn, &queue_lock);
    pthread_mutex_unlock(&queue_lock);
}

/* The picture to show: the screen as it is, or with smooth pans, SMOOTH_SCALE
 * times as tall or as wide, with the text laid over the moving graphics. */
static void compose(const struct screen *screen, uint8_t *rgb, int *width, int *height) {
    if (!screen->smoothly) {
        memcpy(rgb, screen->graphics, sizeof screen->graphics);
        *width = WIDTH;
        *height = HEIGHT;
        return;
    }
    smooth_frame(screen->graphics, rgb, width, height);
    int across = *width / WIDTH, down = *height / HEIGHT;
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++) {
            const uint8_t *t = screen->text + (y * WIDTH + x) * 3;
            if (t[0] == TEXT_NONE) continue;
            for (int i = 0; i < down; i++)
                for (int j = 0; j < across; j++)
                    memcpy(rgb + ((y * down + i) * *width + x * across + j) * 3, t, 3);
        }
}

static void present(const struct screen *screen) {
    static uint8_t rgb[WIDTH * HEIGHT * SMOOTH_SCALE * 3], shown[WIDTH * HEIGHT * SMOOTH_SCALE * 3];
    int columns, rows;
    compose(screen, rgb, &columns, &rows);
    size_t size = (size_t)rows * columns * 3;
    pthread_mutex_lock(&screen_lock);
    ANativeWindow_Buffer buffer;
    if (window && (redraw || columns != sized_width || rows != sized_height)) {
        ANativeWindow_setBuffersGeometry(window, columns, rows, WINDOW_FORMAT_RGBA_8888);
        sized_width = columns;
        sized_height = rows;
        redraw = 1;
    }
    if (window && (redraw || memcmp(rgb, shown, size)) && !ANativeWindow_lock(window, &buffer, NULL)) {
        for (int y = 0; y < rows && y < buffer.height; y++) {
            uint8_t *out = (uint8_t *)buffer.bits + (size_t)y * buffer.stride * 4;
            const uint8_t *in = rgb + (size_t)y * columns * 3;
            for (int x = 0; x < columns && x < buffer.width; x++) {
                out[x * 4] = in[x * 3];
                out[x * 4 + 1] = in[x * 3 + 1];
                out[x * 4 + 2] = in[x * 3 + 2];
                out[x * 4 + 3] = 255;
            }
        }
        ANativeWindow_unlockAndPost(window);
        memcpy(shown, rgb, size);
        redraw = 0;
    }
    pthread_mutex_unlock(&screen_lock);
}

static void *draw_screens(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&queue_lock);
        while (!waiting) pthread_cond_wait(&queued, &queue_lock);
        const struct screen *screen = &queue[head];
        pthread_mutex_unlock(&queue_lock);
        present(screen);
        pthread_mutex_lock(&queue_lock);
        head = (head + 1) % QUEUED;
        waiting--;
        pthread_cond_signal(&drawn);
        pthread_mutex_unlock(&queue_lock);
    }
    return NULL;
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeSmooth(JNIEnv *env, jclass type, jboolean on) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&lock);
    smooth = on;
    pthread_mutex_unlock(&lock);
    pthread_mutex_lock(&screen_lock);
    redraw = 1;
    pthread_mutex_unlock(&screen_lock);
}

static void pace(long long frame_nanoseconds) {
    static struct timespec due;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long long late = (now.tv_sec - due.tv_sec) * 1000000000LL + now.tv_nsec - due.tv_nsec;
    if (late > 100000000LL || late < -100000000LL) due = now;
    due.tv_nsec += frame_nanoseconds;
    if (due.tv_nsec >= 1000000000L) {
        due.tv_nsec -= 1000000000L;
        due.tv_sec++;
    }
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL);
}

void host_frame(const uint8_t *mem, long long frame) {
    pthread_mutex_lock(&lock);
    if (paused) {
        if (stream) AAudioStream_requestStop(stream);
        close_audio();
        while (paused) pthread_cond_wait(&resumed, &lock);
    }
    if (queued_x || queued_y) pointer_move(queued_x, queued_y);
    queued_x = queued_y = 0;
    for (int b = 0; b < 2; b++) {
        if (queued_click[b]) pointer_click(b);
        queued_click[b] = 0;
    }
    if (queued_tap) pointer_tap(tap_x, tap_y);
    queued_tap = 0;
    pthread_mutex_unlock(&lock);
    int hurry = fast;
    if (!hurry || frame % FAST_FORWARD == 0) submit(mem); /* the screen keeps its own rate */
    if (hurry) pace(FRAME_NANOSECONDS / FAST_FORWARD);
    else if (!stream) pace(FRAME_NANOSECONDS);
}

void host_halt(const uint8_t *mem) {
    finish_drawing();
    submit(mem);
    finish_drawing();
    fflush(NULL);
    _exit(2); /* the log says why */
}

static void *run(void *unused) {
    (void)unused;
    pn_main(9, args);
    return NULL;
}

/* files: the unpacked floppy and font inside the app; game: the folder on the
 * shared storage holding the CD image, which also gets saves and the log. */
JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeStart(JNIEnv *env, jclass type, jstring files,
                                                                          jstring game, jstring cue,
                                                                          jboolean skip) {
    (void)type;
    static int started;
    if (started) return;
    started = 1;
    skip_opening = skip;
    const char *in = (*env)->GetStringUTFChars(env, files, NULL);
    const char *out = (*env)->GetStringUTFChars(env, game, NULL);
    const char *disc = (*env)->GetStringUTFChars(env, cue, NULL);
    char path[1024];
    if (chdir(out)) return;
    mkdir("save", 0770);
    if (freopen("policenauts.log", "w", stdout)) dup2(fileno(stdout), 2);
    args[0] = strdup("policenauts");
    snprintf(path, sizeof path, "%s/floppy/ITP.EXE", in);
    args[1] = strdup(path);
    snprintf(path, sizeof path, "%s/floppy/AVSDRV.SYS", in);
    args[2] = strdup(path);
    snprintf(path, sizeof path, "%s/floppy", in);
    args[3] = strdup(path);
    args[4] = strdup(disc);
    snprintf(path, sizeof path, "%s/font.rom", in);
    args[5] = strdup(path);
    args[6] = strdup("save");
    args[7] = strdup("/PQ:\\pac\\ /C");
    args[8] = strdup("9000000000000000000"); /* no slice limit */
    (*env)->ReleaseStringUTFChars(env, files, in);
    (*env)->ReleaseStringUTFChars(env, game, out);
    (*env)->ReleaseStringUTFChars(env, cue, disc);
    pthread_t thread, picture;
    pthread_create(&picture, NULL, draw_screens, NULL);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 8 << 20);
    pthread_create(&thread, &attributes, run, NULL);
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeSurface(JNIEnv *env, jclass type, jobject surface) {
    (void)type;
    pthread_mutex_lock(&screen_lock);
    if (window) ANativeWindow_release(window);
    window = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    sized_width = sized_height = 0; /* present() sets the buffers' size */
    redraw = 1;
    pthread_mutex_unlock(&screen_lock);
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeMove(JNIEnv *env, jclass type, jint dx, jint dy) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&lock);
    queued_x += dx;
    queued_y += dy;
    pthread_mutex_unlock(&lock);
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeClick(JNIEnv *env, jclass type, jint button) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&lock);
    queued_click[button & 1] = 1;
    pthread_mutex_unlock(&lock);
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativePause(JNIEnv *env, jclass type, jboolean on) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&lock);
    paused = on;
    pthread_cond_signal(&resumed);
    pthread_mutex_unlock(&lock);
    pthread_mutex_lock(&screen_lock);
    redraw = 1;
    pthread_mutex_unlock(&screen_lock);
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeTap(JNIEnv *env, jclass type, jint x, jint y) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&lock);
    tap_x = x;
    tap_y = y;
    queued_tap = 1;
    pthread_mutex_unlock(&lock);
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeVolume(JNIEnv *env, jclass type, jint voice,
                                                                          jint music) {
    (void)env;
    (void)type;
    mix_volumes(voice, music);
}

JNIEXPORT void JNICALL Java_org_policenauts_pc98_MainActivity_nativeFastForward(JNIEnv *env, jclass type,
                                                                               jboolean on) {
    (void)env;
    (void)type;
    fast = on;
}
