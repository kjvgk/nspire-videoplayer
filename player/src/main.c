#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>

#include <os.h>
#include <libndls.h>

#define PL_MPEG_IMPLEMENTATION
#include "pl_mpeg.h"

#include "font.h"

/* Double buffer: clean decoded frame + composited HUD frame */
static uint16_t video_buf[SCREEN_W * SCREEN_H];
static uint16_t display_buf[SCREEN_W * SCREEN_H];

/* Precomputed integer YUV -> RGB565 lookup tables (offset +384 avoids clamping branches) */
static int y_lut[256];
static int cr_r_lut[256];
static int cr_g_lut[256];
static int cb_g_lut[256];
static int cb_b_lut[256];
static uint16_t clip_r5[1024];
static uint16_t clip_g6[1024];
static uint16_t clip_b5[1024];

#define CLIP_OFFSET 384

static void init_yuv_tables(void) {
    for (int i = 0; i < 256; i++) {
        y_lut[i]    = ((298 * (i - 16) + 128) >> 8) + CLIP_OFFSET;
        cr_r_lut[i] = (409 * (i - 128)) >> 8;
        cr_g_lut[i] = (-208 * (i - 128)) >> 8;
        cb_g_lut[i] = (-100 * (i - 128)) >> 8;
        cb_b_lut[i] = (516 * (i - 128)) >> 8;
    }
    for (int i = 0; i < 1024; i++) {
        int v = i - CLIP_OFFSET;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        clip_r5[i] = (uint16_t)((v & 0xF8) << 8);
        clip_g6[i] = (uint16_t)((v & 0xFC) << 3);
        clip_b5[i] = (uint16_t)(v >> 3);
    }
}

static void frame_to_rgb565(const plm_frame_t *frame, uint16_t *dst) {
    unsigned int fw = frame->width;
    unsigned int fh = frame->height;
    unsigned int draw_w = fw < SCREEN_W ? fw : SCREEN_W;
    unsigned int draw_h = fh < SCREEN_H ? fh : SCREEN_H;
    unsigned int off_x  = (SCREEN_W - draw_w) / 2;
    unsigned int off_y  = (SCREEN_H - draw_h) / 2;

    if (draw_w < SCREEN_W || draw_h < SCREEN_H) {
        memset(dst, 0, sizeof(video_buf));
    }

    unsigned int y_stride = frame->y.width;
    unsigned int c_stride = frame->cb.width;
    const uint8_t *y_data  = frame->y.data;
    const uint8_t *cb_data = frame->cb.data;
    const uint8_t *cr_data = frame->cr.data;

    for (unsigned int py = 0; py + 1 < draw_h; py += 2) {
        const uint8_t *y_row0 = y_data + py * y_stride;
        const uint8_t *y_row1 = y_row0 + y_stride;
        const uint8_t *cb_row = cb_data + (py >> 1) * c_stride;
        const uint8_t *cr_row = cr_data + (py >> 1) * c_stride;

        uint16_t *d_row0 = dst + (off_y + py) * SCREEN_W + off_x;
        uint16_t *d_row1 = d_row0 + SCREEN_W;

        for (unsigned int px = 0; px + 1 < draw_w; px += 2) {
            unsigned int cx = px >> 1;
            int cb = cb_row[cx];
            int cr = cr_row[cx];

            int rr = cr_r_lut[cr];
            int gg = cr_g_lut[cr] + cb_g_lut[cb];
            int bb = cb_b_lut[cb];

            int y00 = y_lut[y_row0[px]];
            int y01 = y_lut[y_row0[px + 1]];
            int y10 = y_lut[y_row1[px]];
            int y11 = y_lut[y_row1[px + 1]];

            d_row0[px]     = clip_r5[y00 + rr] | clip_g6[y00 + gg] | clip_b5[y00 + bb];
            d_row0[px + 1] = clip_r5[y01 + rr] | clip_g6[y01 + gg] | clip_b5[y01 + bb];
            d_row1[px]     = clip_r5[y10 + rr] | clip_g6[y10 + gg] | clip_b5[y10 + bb];
            d_row1[px + 1] = clip_r5[y11 + rr] | clip_g6[y11 + gg] | clip_b5[y11 + bb];
        }
    }
}

static void format_time(double sec, char *out, size_t out_size) {
    if (sec < 0.0) sec = 0.0;
    int total = (int)(sec + 0.5);
    int mins = total / 60;
    int secs = total % 60;
    snprintf(out, out_size, "%02d:%02d", mins, secs);
}

static const char *basename_ptr(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? (slash + 1) : path;
}

static bool ends_with_ci(const char *str, const char *suffix) {
    size_t slen = strlen(str);
    size_t suflen = strlen(suffix);
    if (slen < suflen) return false;
    const char *p = str + (slen - suflen);
    for (size_t i = 0; i < suflen; i++) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static void wait_key_release_all(void) {
    while (any_key_pressed()) {
        msleep(15);
    }
}

/* ==================== HUD & Scrubber ==================== */

static void draw_hud(uint16_t *fb, const char *filename, double cur_time, double duration,
                     double speed, bool paused) {
    /* Top translucent info bar */
    darken_rect(fb, 0, 0, SCREEN_W, 18);
    draw_text(fb, 6, 5, filename, COL_WHITE, 34);

    char badge[24];
    int spd_int = (int)(speed * 100.0 + 0.5);
    if (paused) {
        snprintf(badge, sizeof(badge), "PAUSE %d.%02dX", spd_int / 100, spd_int % 100);
        draw_text(fb, SCREEN_W - (int)strlen(badge) * 6 - 6, 5, badge, COL_FOLDER, 20);
    } else {
        snprintf(badge, sizeof(badge), "PLAY %d.%02dX", spd_int / 100, spd_int % 100);
        draw_text(fb, SCREEN_W - (int)strlen(badge) * 6 - 6, 5, badge, COL_ACCENT, 20);
    }

    /* Bottom translucent scrubber bar */
    darken_rect(fb, 0, SCREEN_H - 30, SCREEN_W, 30);

    const int bar_x = 10;
    const int bar_y = SCREEN_H - 22;
    const int bar_w = SCREEN_W - 20;
    const int bar_h = 5;

    fill_rect(fb, bar_x, bar_y, bar_w, bar_h, COL_DKGRAY);

    double ratio = 0.0;
    if (duration > 0.01) {
        ratio = cur_time / duration;
        if (ratio < 0.0) ratio = 0.0;
        if (ratio > 1.0) ratio = 1.0;
    }

    int filled = (int)(ratio * bar_w);
    if (filled > 0) {
        fill_rect(fb, bar_x, bar_y, filled, bar_h, COL_ACCENT);
    }
    /* Scrubber knob */
    int knob_x = bar_x + filled - 2;
    if (knob_x < bar_x) knob_x = bar_x;
    if (knob_x > bar_x + bar_w - 4) knob_x = bar_x + bar_w - 4;
    fill_rect(fb, knob_x, bar_y - 2, 4, bar_h + 4, COL_WHITE);

    char t_cur[16], t_dur[16], t_line[40];
    format_time(cur_time, t_cur, sizeof(t_cur));
    format_time(duration, t_dur, sizeof(t_dur));
    snprintf(t_line, sizeof(t_line), "%s / %s", t_cur, t_dur);
    draw_text(fb, 10, SCREEN_H - 11, t_line, COL_WHITE, 20);
    draw_text(fb, 118, SCREEN_H - 11, "<>:SEEK  +-:SPD  TAB:HUD", COL_GRAY, 32);
}

/* ==================== Video Player ==================== */

static void play_video(const char *filepath) {
    plm_t *plm = plm_create_with_filename(filepath);
    if (!plm) {
        fill_rect(display_buf, 0, 0, SCREEN_W, SCREEN_H, COL_BLACK);
        draw_text(display_buf, 16, 100, "FAILED TO OPEN VIDEO FILE", COL_FOLDER, 45);
        draw_text(display_buf, 16, 116, basename_ptr(filepath), COL_GRAY, 45);
        draw_text(display_buf, 16, 140, "PRESS ANY KEY TO RETURN", COL_WHITE, 45);
        lcd_blit(display_buf, SCR_320x240_565);
        wait_key_release_all();
        while (!any_key_pressed()) msleep(20);
        wait_key_release_all();
        return;
    }

    plm_set_audio_enabled(plm, 0);
    plm_set_loop(plm, 0);

    double fps = plm_get_framerate(plm);
    if (fps < 1.0 || fps > 60.0) fps = 24.0;
    double duration = plm_get_duration(plm);
    const char *fname = basename_ptr(filepath);

    static const double SPEEDS[] = { 0.50, 0.75, 1.00, 1.25, 1.50, 2.00 };
    const int NUM_SPEEDS = (int)(sizeof(SPEEDS) / sizeof(SPEEDS[0]));
    int speed_idx = 2; /* 1.00x */

    bool paused = false;
    bool hud_pinned = false;
    time_t hud_until = time(NULL) + 3;

    /* Decode first frame immediately */
    memset(video_buf, 0, sizeof(video_buf));
    plm_frame_t *frame = plm_decode_video(plm);
    double cur_time = 0.0;
    if (frame) {
        frame_to_rgb565(frame, video_buf);
        cur_time = frame->time;
    }

    /* Adaptive frame pacing using wall-clock seconds + msleep */
    double est_decode_ms = 18.0;
    time_t sync_wall = time(NULL);
    double sync_vid  = cur_time;

    bool prev_pause = true, prev_left = true, prev_right = true;
    bool prev_up = true, prev_down = true, prev_tab = true, prev_r = true;
    bool prev_esc = true;

    while (1) {
        /* Read keypad with edge detection */
        bool k_esc   = isKeyPressed(KEY_NSPIRE_ESC);
        bool k_pause = isKeyPressed(KEY_NSPIRE_SPACE) || isKeyPressed(KEY_NSPIRE_ENTER);
        bool k_left  = isKeyPressed(KEY_NSPIRE_LEFT);
        bool k_right = isKeyPressed(KEY_NSPIRE_RIGHT);
        bool k_up    = isKeyPressed(KEY_NSPIRE_UP) || isKeyPressed(KEY_NSPIRE_PLUS);
        bool k_down  = isKeyPressed(KEY_NSPIRE_DOWN) || isKeyPressed(KEY_NSPIRE_MINUS);
        bool k_tab   = isKeyPressed(KEY_NSPIRE_TAB);
        bool k_r     = isKeyPressed(KEY_NSPIRE_R);
        bool k_ctrl  = isKeyPressed(KEY_NSPIRE_CTRL);

        if (k_esc && !prev_esc) {
            break;
        }

        bool state_changed = false;
        double seek_delta = 0.0;

        if (k_pause && !prev_pause) {
            paused = !paused;
            hud_until = time(NULL) + 3;
            sync_wall = time(NULL);
            sync_vid = cur_time;
            state_changed = true;
        }
        if (k_tab && !prev_tab) {
            hud_pinned = !hud_pinned;
            hud_until = hud_pinned ? (time(NULL) + 3600) : 0;
            state_changed = true;
        }
        if (k_up && !prev_up) {
            if (speed_idx < NUM_SPEEDS - 1) speed_idx++;
            hud_until = time(NULL) + 3;
            sync_wall = time(NULL);
            sync_vid = cur_time;
            state_changed = true;
        }
        if (k_down && !prev_down) {
            if (speed_idx > 0) speed_idx--;
            hud_until = time(NULL) + 3;
            sync_wall = time(NULL);
            sync_vid = cur_time;
            state_changed = true;
        }
        if (k_left && !prev_left) {
            seek_delta = k_ctrl ? -60.0 : -10.0;
        }
        if (k_right && !prev_right) {
            seek_delta = k_ctrl ? 60.0 : 10.0;
        }
        if (k_r && !prev_r) {
            plm_rewind(plm);
            frame = plm_decode_video(plm);
            if (frame) {
                frame_to_rgb565(frame, video_buf);
                cur_time = frame->time;
            } else {
                cur_time = 0.0;
            }
            hud_until = time(NULL) + 3;
            sync_wall = time(NULL);
            sync_vid = cur_time;
            state_changed = true;
        }

        if (seek_delta != 0.0) {
            double target = cur_time + seek_delta;
            if (target <= 0.0) {
                plm_rewind(plm);
            } else {
                if (duration > 1.0 && target > duration - 0.5) {
                    target = duration - 0.5;
                }
                plm_seek(plm, target, 0);
            }
            frame = plm_decode_video(plm);
            if (frame) {
                frame_to_rgb565(frame, video_buf);
                cur_time = frame->time;
            }
            hud_until = time(NULL) + 3;
            sync_wall = time(NULL);
            sync_vid = cur_time;
            state_changed = true;
        }

        prev_esc   = k_esc;
        prev_pause = k_pause;
        prev_left  = k_left;
        prev_right = k_right;
        prev_up    = k_up;
        prev_down  = k_down;
        prev_tab   = k_tab;
        prev_r     = k_r;

        double speed = SPEEDS[speed_idx];
        double frame_ms = (1000.0 / fps) / speed;

        if (!paused) {
            frame = plm_decode_video(plm);
            if (!frame) {
                /* End of video: pause at final frame and display HUD */
                paused = true;
                hud_until = time(NULL) + 3600;
                state_changed = true;
            } else {
                cur_time = frame->time;

                /* Drop a frame if falling noticeably behind (helps 1.5x / 2.0x speed) */
                time_t now = time(NULL);
                double wall_dt = difftime(now, sync_wall);
                if (wall_dt >= 1.0) {
                    double expected_vid = sync_vid + wall_dt * speed;
                    double drift = expected_vid - cur_time; /* positive = lagging behind */

                    if (drift > 0.35) {
                        plm_frame_t *skip = plm_decode_video(plm);
                        if (skip) {
                            frame = skip;
                            cur_time = frame->time;
                        }
                    }

                    /* Gently refine estimated decode cost per frame */
                    est_decode_ms += drift * 8.0;
                    if (est_decode_ms < 0.0) est_decode_ms = 0.0;
                    if (est_decode_ms > frame_ms) est_decode_ms = frame_ms;

                    sync_wall = now;
                    sync_vid = cur_time;
                }

                frame_to_rgb565(frame, video_buf);
                state_changed = true;
            }
        }

        if (state_changed || paused) {
            bool show_hud = hud_pinned || paused || (time(NULL) <= hud_until);
            memcpy(display_buf, video_buf, sizeof(display_buf));
            if (show_hud) {
                draw_hud(display_buf, fname, cur_time, duration, speed, paused);
            }
            lcd_blit(display_buf, SCR_320x240_565);
        }

        if (paused) {
            msleep(25);
        } else {
            int sleep_ms = (int)(frame_ms - est_decode_ms);
            if (sleep_ms > 0) {
                msleep((unsigned int)sleep_ms);
            }
        }
    }

    plm_destroy(plm);
    wait_key_release_all();
}

/* ==================== Built-In File Browser ==================== */

#define MAX_ENTRIES 128

typedef struct {
    char name[128];
    bool is_dir;
    uint32_t size_bytes;
} FileEntry;

static FileEntry entries[MAX_ENTRIES];

static int compare_entries(const void *a, const void *b) {
    const FileEntry *ea = (const FileEntry *)a;
    const FileEntry *eb = (const FileEntry *)b;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    return strcmp(ea->name, eb->name);
}

static int scan_directory(const char *dir_path) {
    int count = 0;
    if (strcmp(dir_path, "/documents") != 0 && strcmp(dir_path, "/") != 0) {
        strcpy(entries[count].name, "..");
        entries[count].is_dir = true;
        entries[count].size_bytes = 0;
        count++;
    }

    DIR *dir = opendir(dir_path);
    if (!dir) return count;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL && count < MAX_ENTRIES) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);

        struct stat st;
        if (stat(full, &st) != 0) continue;

        bool is_dir = S_ISDIR(st.st_mode);
        if (!is_dir && !ends_with_ci(de->d_name, ".mpg.tns")) {
            continue;
        }

        strncpy(entries[count].name, de->d_name, sizeof(entries[count].name) - 1);
        entries[count].name[sizeof(entries[count].name) - 1] = '\0';
        entries[count].is_dir = is_dir;
        entries[count].size_bytes = (uint32_t)st.st_size;
        count++;
    }
    closedir(dir);

    int sort_start = (count > 0 && strcmp(entries[0].name, "..") == 0) ? 1 : 0;
    if (count - sort_start > 1) {
        qsort(&entries[sort_start], (size_t)(count - sort_start), sizeof(FileEntry), compare_entries);
    }
    return count;
}

static void render_browser(const char *dir_path, int count, int selected, int scroll) {
    fill_rect(display_buf, 0, 0, SCREEN_W, SCREEN_H, RGB565(18, 20, 26));

    /* Header */
    fill_rect(display_buf, 0, 0, SCREEN_W, 24, RGB565(28, 34, 46));
    draw_text(display_buf, 8, 8, "TI VIDEO PLAYER", COL_ACCENT, 20);
    draw_text(display_buf, 118, 8, dir_path, COL_GRAY, 32);

    const int visible = 11;
    const int row_h = 17;
    const int start_y = 30;

    if (count == 0) {
        draw_text(display_buf, 14, 96,  "NO .MPG.TNS VIDEOS FOUND HERE.", COL_WHITE, 46);
        draw_text(display_buf, 14, 114, "DROP VIDEOS INTO GITHUB /VIDEOS", COL_GRAY, 46);
        draw_text(display_buf, 14, 128, "AND COPY .MPG.TNS VIA N-LINK.", COL_GRAY, 46);
    } else {
        for (int i = 0; i < visible && (scroll + i) < count; i++) {
            int idx = scroll + i;
            int y = start_y + i * row_h;

            if (idx == selected) {
                fill_rect(display_buf, 4, y - 2, SCREEN_W - 8, row_h - 1, COL_SELECT);
            }

            if (entries[idx].is_dir) {
                draw_text(display_buf, 10, y + 3, "[DIR]", COL_FOLDER, 6);
                draw_text(display_buf, 46, y + 3, entries[idx].name, COL_WHITE, 42);
            } else {
                draw_text(display_buf, 10, y + 3, entries[idx].name, COL_WHITE, 38);
                char sz[16];
                if (entries[idx].size_bytes >= 1024 * 1024) {
                    unsigned int mb10 = (unsigned int)((entries[idx].size_bytes * 10ULL) / (1024ULL * 1024ULL));
                    snprintf(sz, sizeof(sz), "%u.%uMB", mb10 / 10, mb10 % 10);
                } else {
                    snprintf(sz, sizeof(sz), "%uKB", (unsigned int)(entries[idx].size_bytes / 1024U));
                }
                draw_text(display_buf, SCREEN_W - (int)strlen(sz) * 6 - 10, y + 3, sz, COL_ACCENT, 10);
            }
        }
    }

    /* Footer */
    fill_rect(display_buf, 0, SCREEN_H - 18, SCREEN_W, 18, RGB565(28, 34, 46));
    draw_text(display_buf, 8, SCREEN_H - 12, "UP/DN:MOVE  ENTER:OPEN  DEL:UP  ESC:QUIT", COL_GRAY, 50);

    lcd_blit(display_buf, SCR_320x240_565);
}

static void run_file_browser(void) {
    char cur_dir[512] = "/documents";
    int count = scan_directory(cur_dir);
    int selected = 0;
    int scroll = 0;
    const int visible = 11;

    render_browser(cur_dir, count, selected, scroll);

    bool prev_up = true, prev_down = true, prev_enter = true, prev_del = true, prev_esc = true;

    while (1) {
        bool k_up    = isKeyPressed(KEY_NSPIRE_UP);
        bool k_down  = isKeyPressed(KEY_NSPIRE_DOWN);
        bool k_enter = isKeyPressed(KEY_NSPIRE_ENTER) || isKeyPressed(KEY_NSPIRE_RIGHT);
        bool k_del   = isKeyPressed(KEY_NSPIRE_DEL) || isKeyPressed(KEY_NSPIRE_LEFT);
        bool k_esc   = isKeyPressed(KEY_NSPIRE_ESC);

        bool dirty = false;

        if (k_esc && !prev_esc) {
            break;
        }
        if (k_up && !prev_up && count > 0) {
            if (selected > 0) selected--;
            if (selected < scroll) scroll = selected;
            dirty = true;
        }
        if (k_down && !prev_down && count > 0) {
            if (selected < count - 1) selected++;
            if (selected >= scroll + visible) scroll = selected - visible + 1;
            dirty = true;
        }
        if (k_del && !prev_del && strcmp(cur_dir, "/documents") != 0) {
            char *slash = strrchr(cur_dir, '/');
            if (slash && slash != cur_dir) {
                *slash = '\0';
            }
            count = scan_directory(cur_dir);
            selected = 0;
            scroll = 0;
            dirty = true;
        }
        if (k_enter && !prev_enter && count > 0) {
            FileEntry *e = &entries[selected];
            if (e->is_dir) {
                if (strcmp(e->name, "..") == 0) {
                    char *slash = strrchr(cur_dir, '/');
                    if (slash && slash != cur_dir) *slash = '\0';
                } else {
                    size_t len = strlen(cur_dir);
                    snprintf(cur_dir + len, sizeof(cur_dir) - len, "/%s", e->name);
                }
                count = scan_directory(cur_dir);
                selected = 0;
                scroll = 0;
                dirty = true;
            } else {
                char filepath[640];
                snprintf(filepath, sizeof(filepath), "%s/%s", cur_dir, e->name);
                wait_key_release_all();
                play_video(filepath);
                dirty = true;
            }
        }

        prev_up    = k_up;
        prev_down  = k_down;
        prev_enter = k_enter;
        prev_del   = k_del;
        prev_esc   = k_esc;

        if (dirty) {
            render_browser(cur_dir, count, selected, scroll);
        }
        msleep(20);
    }
}

int main(int argc, char **argv) {
    if (!has_colors) return 0;

    /* Register .mpg.tns association so videos can also open straight from My Documents */
    cfg_register_fileext("mpg", "vidplayer");

    init_yuv_tables();
    lcd_init(SCR_320x240_565);

    if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
        play_video(argv[1]);
    } else {
        run_file_browser();
    }

    lcd_init(SCR_TYPE_INVALID);
    return 0;
}