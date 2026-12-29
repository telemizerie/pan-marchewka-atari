#include <atari.h>
#include <peekpoke.h>
#include <string.h>

#define SCR_W 40
#define SCR_H 24
#define GRAVITY 1
#define JUMP_VEL -5
#define MAX_ENEMIES 4

/* Wyrównany bufor na zestaw znaków (1024 B) i PMG (2048 B dla single-line resolution) */
#pragma bss-name (push, "ZEROPAGE")
#pragma bss-name (pop)

#define CHARSET_RAM  0x6000u  /* wielokrotność 1 KB */
#define PMG_BASE     0x6800u  /* wielokrotność 2 KB (single-line) */
#define PMG_P0       (PMG_BASE + 0x0300u)
#define PMG_M0       (PMG_BASE + 0x0200u)

enum {
    SFX_NONE = 0,
    SFX_JUMP,
    SFX_PEA,
    SFX_ONION,
    SFX_HIT,
    SFX_HURT,
    SFX_WIN
};

typedef struct {
    int x;
    int y;
    int dir;
    unsigned char type;      /* 0 = czosnek, 1 = por */
    unsigned char alive;
    unsigned char move_div;
} Enemy;

static unsigned char *screen;
static Enemy enemies[MAX_ENEMIES];

static int px, py, vx, vy;
static unsigned char on_ground, crouching, facing, invuln, hp;
static unsigned int score;
static unsigned char onions_left, game_state;

static int bx, by, bdir;
static unsigned char bactive;

/* Stan audio POKEY */
static unsigned char sfx_chan1_id = SFX_NONE;
static unsigned char sfx_chan1_step = 0;
static unsigned char sfx_chan1_hold = 0;
static unsigned char sfx_chan2_timer = 0;
static unsigned char bgm_idx = 0;
static unsigned char bgm_tick = 0;

static const unsigned char bgm_notes[16] = {
    120, 120, 96, 120, 80, 0, 96, 108,
    120, 120, 96, 120, 72, 0, 80, 0
};

/* Bitmapy 8x8 do podmiany w zestawie znaków */
static const unsigned char glyph_onion[8] = {
    0x18, 0x3C, 0x7E, 0xFF, 0xFF, 0x7E, 0x3C, 0x18
};

static const unsigned char glyph_brick[8] = {
    0xFF, 0x91, 0xFF, 0x12, 0xFF, 0x91, 0xFF, 0x00
};

static const unsigned char glyph_pea[8] = {
    0x00, 0x00, 0x18, 0x3C, 0x3C, 0x18, 0x00, 0x00
};

/* Sprite PMG dla Pana Marchewki (14 bajtów) */
static const unsigned char pmg_carrot_stand[14] = {
    0x18, 0x3C, 0x18, 0x3C, 0x7E, 0x7E, 0x7E,
    0x7E, 0x3C, 0x3C, 0x18, 0x18, 0x08, 0x00
};

static const unsigned char pmg_carrot_crouch[8] = {
    0x00, 0x00, 0x3C, 0x7E, 0x7E, 0x3C, 0x18, 0x00
};

static unsigned char sc(unsigned char c) {
    if (c >= 32 && c < 96) return (unsigned char)(c - 32);
    return 0;
}

static void init_charset_and_pmg(void) {
    /* Kopia ROM charsetu (0xE000) do RAM i podmiana wybranych znaków */
    memcpy((void *)CHARSET_RAM, (const void *)0xE000u, 1024);
    memcpy((void *)(CHARSET_RAM + sc('O') * 8u), glyph_onion, 8);
    memcpy((void *)(CHARSET_RAM + sc('=') * 8u), glyph_brick, 8);
    memcpy((void *)(CHARSET_RAM + sc('*') * 8u), glyph_pea, 8);

    POKE(756, (unsigned char)(CHARSET_RAM >> 8)); /* CHBAS */

    /* Inicjalizacja PMG (single-line) */
    memset((void *)PMG_BASE, 0, 2048);
    POKE(0xD407, (unsigned char)(PMG_BASE >> 8)); /* PMBASE */
    POKE(0xD01D, 0x03); /* GRACTL: gracze + pociski */
    POKE(559, (unsigned char)(PEEK(559) | 0x3C)); /* SDMCTL: DMA graczy/pocisków + normalny ekran */

    POKE(704, 0x28); /* PCOLR0: pomarańczowy (Marchewka) */
    POKE(708, 0xC6); /* PCOLR4/missile: zielony (groszek) */
}

static void update_pmg(void) {
    unsigned char i;
    unsigned char *dst = (unsigned char *)(PMG_P0 + 24u + (unsigned int)(py * 4));
    const unsigned char *src = crouching ? pmg_carrot_crouch : pmg_carrot_stand;
    unsigned char rows = crouching ? 8 : 14;

    memset((void *)(PMG_P0 + 24u), 0, 180);
    memset((void *)(PMG_M0 + 24u), 0, 180);

    if (game_state == 0 && (invuln == 0 || (invuln & 2) == 0)) {
        for (i = 0; i < rows; ++i) {
            dst[i] = src[i];
        }
        POKE(0xD000, (unsigned char)(48 + px * 4)); /* HPOSP0 */
    } else {
        POKE(0xD000, 0);
    }

    if (bactive && by >= 2 && by < SCR_H) {
        unsigned char *mdst = (unsigned char *)(PMG_M0 + 24u + (unsigned int)(by * 4));
        mdst[0] = 0x03;
        mdst[1] = 0x03;
        POKE(0xD004, (unsigned char)(48 + bx * 4)); /* HPOSM0 */
    } else {
        POKE(0xD004, 0);
    }
}

static void pokey_init_audio(void) {
    POKE(0xD208, 0x00);
    POKE(0xD201, 0x00);
    POKE(0xD203, 0x00);
    POKE(0xD205, 0x00);
    POKE(0xD207, 0x00);
    sfx_chan1_id = SFX_NONE;
    sfx_chan2_timer = 0;
    bgm_idx = 0;
    bgm_tick = 0;
}

static void sfx_trigger(unsigned char id) {
    if (id == SFX_HURT) {
        POKE(0xD202, 230);
        POKE(0xD203, 0x0C);
        sfx_chan2_timer = 14;
        return;
    }
    sfx_chan1_id = id;
    sfx_chan1_step = 0;
    sfx_chan1_hold = 1;
}

static void audio_update(unsigned char music_on) {
    if (sfx_chan1_id != SFX_NONE) {
        if (--sfx_chan1_hold == 0) {
            switch (sfx_chan1_id) {
                case SFX_JUMP:
                    if (sfx_chan1_step < 6) {
                        POKE(0xD200, (unsigned char)(110 - sfx_chan1_step * 9));
                        POKE(0xD201, 0xA8);
                        sfx_chan1_hold = 2;
                        sfx_chan1_step++;
                    } else {
                        POKE(0xD201, 0x00);
                        sfx_chan1_id = SFX_NONE;
                    }
                    break;
                case SFX_PEA:
                    if (sfx_chan1_step < 3) {
                        POKE(0xD200, (unsigned char)(36 + sfx_chan1_step * 12));
                        POKE(0xD201, 0xA7);
                        sfx_chan1_hold = 1;
                        sfx_chan1_step++;
                    } else {
                        POKE(0xD201, 0x00);
                        sfx_chan1_id = SFX_NONE;
                    }
                    break;
                case SFX_ONION:
                    if (sfx_chan1_step < 2) {
                        POKE(0xD200, (sfx_chan1_step == 0) ? 64 : 44);
                        POKE(0xD201, 0xA9);
                        sfx_chan1_hold = 3;
                        sfx_chan1_step++;
                    } else {
                        POKE(0xD201, 0x00);
                        sfx_chan1_id = SFX_NONE;
                    }
                    break;
                case SFX_HIT:
                    if (sfx_chan1_step < 4) {
                        POKE(0xD200, (unsigned char)(80 + sfx_chan1_step * 25));
                        POKE(0xD201, 0x88);
                        sfx_chan1_hold = 2;
                        sfx_chan1_step++;
                    } else {
                        POKE(0xD201, 0x00);
                        sfx_chan1_id = SFX_NONE;
                    }
                    break;
                case SFX_WIN:
                    if (sfx_chan1_step < 4) {
                        static const unsigned char win_f[4] = {96, 80, 64, 48};
                        POKE(0xD200, win_f[sfx_chan1_step]);
                        POKE(0xD201, 0xAA);
                        sfx_chan1_hold = 6;
                        sfx_chan1_step++;
                    } else {
                        POKE(0xD201, 0x00);
                        sfx_chan1_id = SFX_NONE;
                    }
                    break;
            }
        }
    }

    if (sfx_chan2_timer > 0 && --sfx_chan2_timer == 0) {
        POKE(0xD203, 0x00);
    }

    if (!music_on) {
        POKE(0xD205, 0x00);
        return;
    }

    if (++bgm_tick >= 9) {
        unsigned char note = bgm_notes[bgm_idx];
        bgm_tick = 0;
        bgm_idx = (unsigned char)((bgm_idx + 1) & 15);
        if (note == 0) {
            POKE(0xD205, 0x00);
        } else {
            POKE(0xD204, note);
            POKE(0xD205, 0xA3);
        }
    }
}

static void clear_screen(void) {
    memset(screen, 0, (unsigned int)SCR_W * SCR_H);
}

static void draw_text(unsigned char x, unsigned char y, const char *s) {
    unsigned int idx = (unsigned int)y * SCR_W + x;
    while (*s) screen[idx++] = sc((unsigned char)*s++);
}

static void draw_uint(unsigned char x, unsigned char y, unsigned int val) {
    char buf[6];
    signed char i = 4;
    buf[5] = '\0';
    if (val == 0) {
        draw_text(x, y, "0");
        return;
    }
    while (val > 0 && i >= 0) {
        buf[i--] = (char)('0' + (val % 10));
        val /= 10;
    }
    draw_text(x, y, &buf[i + 1]);
}

static void build_level(void) {
    unsigned char x;
    clear_screen();

    for (x = 0; x < SCR_W; ++x) {
        screen[21 * SCR_W + x] = sc('=');
        screen[22 * SCR_W + x] = sc('#');
    }
    for (x = 6; x <= 14; ++x)  screen[17 * SCR_W + x] = sc('=');
    for (x = 20; x <= 29; ++x) screen[14 * SCR_W + x] = sc('=');
    for (x = 12; x <= 21; ++x) screen[10 * SCR_W + x] = sc('=');

    screen[20 * SCR_W + 17] = sc('O');
    screen[16 * SCR_W + 10] = sc('O');
    screen[13 * SCR_W + 25] = sc('O');
    screen[9  * SCR_W + 16] = sc('O');
    screen[20 * SCR_W + 35] = sc('O');
    onions_left = 5;

    enemies[0] = (Enemy){22, 20, -1, 0, 1, 4};
    enemies[1] = (Enemy){34, 20, -1, 0, 1, 3};
    enemies[2] = (Enemy){26, 13, -1, 1, 1, 6};
    enemies[3] = (Enemy){18,  9,  1, 1, 1, 7};
}

static void reset_game(void) {
    px = 3; py = 20; vx = 0; vy = 0;
    on_ground = 0; crouching = 0; facing = 1;
    invuln = 0; hp = 3; score = 0; game_state = 0;
    bactive = 0; bx = 0; by = 0; bdir = 1;
    pokey_init_audio();
    build_level();
}

static unsigned char is_solid(int x, int y) {
    unsigned char ch;
    if (x < 0 || x >= SCR_W || y < 2 || y >= SCR_H) return 1;
    ch = screen[(unsigned int)y * SCR_W + (unsigned int)x];
    return (ch == sc('=') || ch == sc('#'));
}

static void read_input(void) {
    unsigned char st = OS.stick0;
    unsigned char tr = OS.strig0;

    vx = 0;
    crouching = 0;
    if ((st & 0x08) == 0) { vx = -1; facing = 0; }
    if ((st & 0x04) == 0) { vx =  1; facing = 1; }
    if ((st & 0x02) == 0) { crouching = 1; vx = 0; }
    if ((st & 0x01) == 0 && on_ground && !crouching) {
        vy = JUMP_VEL;
        on_ground = 0;
        sfx_trigger(SFX_JUMP);
    }
    if (tr == 0 && !bactive) {
        bactive = 1;
        bdir = facing ? 1 : -1;
        bx = px + bdir;
        by = crouching ? py : (py - 1);
        if (by < 2) by = py;
        sfx_trigger(SFX_PEA);
    }
}

static void damage_player(void) {
    if (invuln > 0) return;
    if (hp > 0) hp--;
    invuln = 45;
    sfx_trigger(SFX_HURT);
    if (hp == 0) {
        game_state = 2;
    } else {
        px = 3; py = 20; vy = 0;
    }
}

static void update_player(void) {
    int nx = px + vx, ny;
    unsigned char cell;

    if (invuln > 0) invuln--;
    if (!is_solid(nx, py)) px = nx;

    vy += GRAVITY;
    if (vy > 3) vy = 3;
    ny = py + vy;

    if (vy >= 0 && is_solid(px, ny)) {
        while (!is_solid(px, py + 1)) py++;
        vy = 0;
        on_ground = 1;
    } else if (vy < 0 && is_solid(px, ny)) {
        vy = 0;
    } else {
        py = ny;
        on_ground = 0;
    }

    cell = screen[(unsigned int)py * SCR_W + (unsigned int)px];
    if (cell == sc('O')) {
        screen[(unsigned int)py * SCR_W + (unsigned int)px] = 0;
        score += 100;
        if (onions_left > 0) onions_left--;
        sfx_trigger(SFX_ONION);
        if (onions_left == 0) {
            game_state = 1;
            sfx_trigger(SFX_WIN);
        }
    }
}

static void update_pea(void) {
    unsigned char i;
    if (!bactive) return;
    bx += bdir;
    if (bx < 0 || bx >= SCR_W || is_solid(bx, by)) {
        bactive = 0;
        return;
    }
    for (i = 0; i < MAX_ENEMIES; ++i) {
        Enemy *e = &enemies[i];
        if (!e->alive) continue;
        if (bx == e->x && (by == e->y || (e->type == 1 && by == e->y - 1))) {
            e->alive = 0;
            bactive = 0;
            score += (e->type == 1) ? 250 : 150;
            sfx_trigger(SFX_HIT);
            break;
        }
    }
}

static void update_enemies(unsigned char frame) {
    unsigned char i;
    for (i = 0; i < MAX_ENEMIES; ++i) {
        Enemy *e = &enemies[i];
        if (!e->alive) continue;
        if ((frame % e->move_div) == 0) {
            int next_x = e->x + e->dir;
            if (is_solid(next_x, e->y) || !is_solid(next_x, e->y + 1)) {
                e->dir = -e->dir;
            } else {
                e->x = next_x;
            }
        }
        if (px == e->x && (py == e->y || (!crouching && e->type == 1 && py == e->y - 1))) {
            damage_player();
        }
    }
}

static void render_hud(void) {
    unsigned char x;
    for (x = 0; x < SCR_W; ++x) {
        screen[x] = sc(' ');
        screen[SCR_W + x] = sc('-');
    }
    draw_text(1, 0, "P.MARCHEWKA");
    draw_text(14, 0, "PKT:"); draw_uint(18, 0, score);
    draw_text(25, 0, "CEB:"); draw_uint(29, 0, onions_left);
    draw_text(33, 0, "HP:");  draw_uint(36, 0, hp);
}

static void render_dynamic(void) {
    unsigned char i;
    render_hud();
    for (i = 0; i < MAX_ENEMIES; ++i) {
        Enemy *e = &enemies[i];
        if (!e->alive) continue;
        if (e->type == 0) {
            screen[(unsigned int)e->y * SCR_W + (unsigned int)e->x] = sc('c');
        } else {
            if (e->y - 1 >= 2) screen[(unsigned int)(e->y - 1) * SCR_W + (unsigned int)e->x] = sc('p');
            screen[(unsigned int)e->y * SCR_W + (unsigned int)e->x] = sc('P');
        }
    }
    update_pmg();
}

static void clear_dynamic(void) {
    unsigned char i;
    for (i = 0; i < MAX_ENEMIES; ++i) {
        Enemy *e = &enemies[i];
        if (!e->alive) continue;
        if (e->type == 1 && e->y - 1 >= 2) {
            screen[(unsigned int)(e->y - 1) * SCR_W + (unsigned int)e->x] = 0;
        }
        screen[(unsigned int)e->y * SCR_W + (unsigned int)e->x] = 0;
    }
}

static void draw_overlay(const char *title) {
    clear_screen();
    render_hud();
    draw_text(10, 10, title);
    draw_text(7, 13, "NACISNIJ FIRE ABY ZAGRAC");
}

int main(void) {
    unsigned char frame;
    unsigned char prev_fire = 1;

    screen = (unsigned char *)PEEKW(88);
    POKE(710, 0x82);
    POKE(712, 0x00);
    POKE(709, 0x0E);

    init_charset_and_pmg();
    reset_game();

    while (1) {
        unsigned char fire_now = OS.strig0;

        frame = PEEK(20);
        while (frame == PEEK(20)) {}
        frame = PEEK(20);

        audio_update(game_state == 0);

        if (game_state == 0) {
            clear_dynamic();
            read_input();
            update_player();
            update_pea();
            update_enemies(frame);
            render_dynamic();
        } else if (game_state == 1) {
            draw_overlay("WYGRANA! ZEBRANO CEBULE");
            if (fire_now == 0 && prev_fire == 1) reset_game();
        } else {
            draw_overlay("KONIEC GRY - PORAZKA");
            if (fire_now == 0 && prev_fire == 1) reset_game();
        }

        prev_fire = fire_now;
    }
}
