/* WiiU-PORT-LAB: "Mods and camera" of the port's options (options_menu.inc draws it): what the PC port's window has
 * under F1 > Mods (gs/mods_ui.cpp), with a pad. The scripts are the PC's own, from the SD card's bt4/mods (mods.c): a
 * folder with a mod.lua added there is listed too. GPL-3.0 (the lab's), AGPL-3.0 with the decomp.
 *
 * io_rt.c calls optmods_* from the pads' thread, with numbers only; the list is guarded by Mods_Lock.
 */
#define OM_ROWS 6 /* rows on the screen at once (options_menu.inc) */
enum { OM_UP = 1, OM_DOWN = 2, OM_LEFT = 4, OM_RIGHT = 8, OM_OK = 16, OM_BACK = 32 };

typedef struct OmText { const char *folder, *id, *es, *esTip; } OmText; /* id NULL: the mod's name and what it does */
static const OmText kOmText[] = {
    {"modern_camera", NULL, "Cámara moderna", "Distancia, altura y zoom a tu gusto, inercia y sacudida con los golpes."},
    {"modern_camera", "lag", "Inercia", "0: la cámara del juego. 100: la que más tarda en alcanzar al luchador."},
    {"modern_camera", "tilt", "Inclinación en los giros", "Cuánto se ladea la cámara en los giros rápidos."},
    {"modern_camera", "react", "Reacción a los golpes", "La sacudida al dar o recibir un golpe."},
    {"modern_camera", "distance", "Distancia", "Más lejos (+) o más cerca (-) que la cámara del juego."},
    {"modern_camera", "height", "Altura", "Más alta (+) o más baja (-) que la cámara del juego."},
    {"modern_camera", "zoom", "Zoom", "100: el del juego. Menos: se ve más escenario."},
    {"modern_look", NULL, "Aspecto anime", "Sombras de anime, borde de luz y energía más brillante. Baja los FPS: de 29 a unos 23."},
    {"modern_look", "shading", "Sombreado anime", "Sombras de color con el borde suave en los luchadores."},
    {"modern_look", "rim", "Borde de luz", "Luz en el contorno de los luchadores. Es lo que más FPS cuesta."},
    {"modern_look", "rim_colour", "Color del borde", "El color de la luz del contorno."},
    {"modern_look", "energy", "Energía más brillante", "Ataques de ki, rayos y chispas más intensos."},
    {"skill_list", NULL, "Lista de técnicas", "Tus técnicas y sus botones mientras cargas ki. Con B eliges su tamaño."},
    {"skill_list", "size", "Tamaño", "Cinco tamaños. La mediana es la recomendada para el GamePad."},
    {"skill_list", "always", "Siempre visible", "La lista todo el tiempo, no solo al cargar."},
    {"skill_list", "buttons", "Mostrar botones", "Los botones de cada técnica, a su lado."}};
/* not listed: what the port has of its own (the HUDs), what this renderer has not (two views) and the two examples */
static const char *const kOmHidden[] = {"modern_hud", "split_screen", "example_hud", "example_camera"};
/* settings that only the PC's SDL GPU renderer draws (mods.h, ModsLook) */
static const char *const kOmNoSetting[] = {"vivid", "ambient", "energy_light"};

static volatile int sOmPage; /* 0 none, 1 the list, 2 one mod's settings */
static volatile int sOmCur, sOmMod, sOmListCur;

static const OmText *om_text(const char *folder, const char *id)
{
    unsigned i;
    for (i = 0; i < sizeof(kOmText) / sizeof(kOmText[0]); i++) {
        if (strcmp(kOmText[i].folder, folder) == 0 &&
            (id == NULL ? kOmText[i].id == NULL : kOmText[i].id != NULL && strcmp(kOmText[i].id, id) == 0)) {
            return &kOmText[i];
        }
    }
    return NULL;
}
static int om_hidden(const ModsInfo *m)
{
    unsigned i;
    for (i = 0; i < sizeof(kOmHidden) / sizeof(kOmHidden[0]); i++) {
        if (strcmp(m->folder, kOmHidden[i]) == 0) return 1;
    }
    return 0;
}
static int om_set_hidden(const ModsInfo *m, const ModsSetting *s)
{
    unsigned i;
    for (i = 0; strcmp(m->folder, "modern_look") == 0 && i < sizeof(kOmNoSetting) / sizeof(kOmNoSetting[0]); i++) {
        if (strcmp(s->id, kOmNoSetting[i]) == 0) return 1;
    }
    return 0;
}
/* row -> the n-th mod or setting listed, or -1; with row -1, how many there are (all under the lock) */
static int om_mod(int row)
{
    int i, n = 0;
    for (i = 0; i < Mods_Count(); i++) {
        if (!om_hidden(Mods_Info(i)) && n++ == row) return i;
    }
    return row < 0 ? n : -1;
}
static int om_set(const ModsInfo *m, int row)
{
    int i, n = 0;
    for (i = 0; i < m->settings; i++) {
        if (!om_set_hidden(m, &m->set[i]) && n++ == row) return i;
    }
    return row < 0 ? n : -1;
}

/* the skill list's sizes, by name (asked for by the user, to compare them) */
#define OM_SIZES 5
static const int kOmSize[OM_SIZES] = {40, 50, 65, 80, 100};
static const char *const kOmSizeName[2][OM_SIZES] = {{"Mini", "Pequeña", "Mediana", "Grande", "Original"},
                                                     {"Mini", "Small", "Medium", "Large", "Original"}};
static int om_is_size(const ModsInfo *m, const ModsSetting *s)
{
    return strcmp(m->folder, "skill_list") == 0 && strcmp(s->id, "size") == 0;
}
static int om_size_at(const ModsSetting *s) /* the nearest one */
{
    int i, best = 0;
    for (i = 1; i < OM_SIZES; i++) {
        if (abs(kOmSize[i] - (int)s->value) < abs(kOmSize[best] - (int)s->value)) best = i;
    }
    return best;
}

/* one press's change: the slider's own step, or a twentieth of its length when that is longer */
static void om_step(ModsSetting *s, int by)
{
    double v = s->value;
    if (s->kind == MODS_SET_SLIDER) {
        double step = s->step > 0.0 ? s->step : (s->max - s->min) / 20.0;
        if (step * 20.0 < s->max - s->min) {
            step = step * (double)(int)((s->max - s->min) / (step * 20.0) + 0.999);
        }
        v += step * by;
        v = v < s->min ? s->min : v > s->max ? s->max : v;
    } else {
        v += by;
        v = v < s->min ? s->max : v > s->max ? s->min : v;
    }
    s->value = v;
}

int optmods_page(void) { return sOmPage; }
void optmods_open(int open)
{
    sOmPage = open != 0;
    sOmCur = sOmListCur = 0;
}
void optmods_key(int hit)
{
    int n;
    Mods_Lock();
    if (sOmPage == 1) {
        n = om_mod(-1);
        if (hit & OM_BACK) {
            sOmPage = 0;
        } else if (n > 0) {
            int i = om_mod(sOmCur % n);
            if (hit & (OM_UP | OM_DOWN)) {
                sOmCur = (sOmCur % n + (hit & OM_UP ? n - 1 : 1)) % n;
            } else if (hit & (OM_LEFT | OM_RIGHT)) {
                Mods_Info(i)->enabled = !Mods_Info(i)->enabled;
                Mods_SettingChanged();
            } else if ((hit & OM_OK) && om_set(Mods_Info(i), -1) > 0) {
                sOmMod = i;
                sOmListCur = sOmCur;
                sOmCur = 0;
                sOmPage = 2;
            }
        }
    } else if (sOmPage == 2) {
        if ((hit & OM_BACK) || sOmMod >= Mods_Count()) {
            sOmPage = 1;
            sOmCur = sOmListCur;
        } else {
            ModsInfo *m = Mods_Info(sOmMod);
            n = om_set(m, -1) + 1; /* (the last: as they were) */
            if (hit & (OM_UP | OM_DOWN)) {
                sOmCur = (sOmCur % n + (hit & OM_UP ? n - 1 : 1)) % n;
            } else if (hit & (OM_LEFT | OM_RIGHT | OM_OK)) {
                int k = om_set(m, sOmCur);
                if (k >= 0) {
                    if (om_is_size(m, &m->set[k])) {
                        m->set[k].value = kOmSize[(om_size_at(&m->set[k]) + (hit & OM_LEFT ? OM_SIZES - 1 : 1)) % OM_SIZES];
                    } else {
                        om_step(&m->set[k], hit & OM_LEFT ? -1 : 1);
                    }
                    Mods_SettingChanged();
                } else if (hit & OM_OK) {
                    for (k = 0; k < m->settings; k++) m->set[k].value = m->set[k].def;
                    Mods_SettingChanged();
                }
            }
        }
    }
    Mods_Unlock();
}

/* what the page shows, copied under the lock (queued text is drawn after it is let go) */
typedef struct OmView {
    int rows, cur;                     /* on the screen, and the one under the cursor */
    int total, top;
    char title[64], desc[256];
    char name[OM_ROWS][64], value[OM_ROWS][40];
    unsigned char arrows[OM_ROWS];
} OmView;
static void om_view(OmView *v, int lang)
{
    static const char *const kOnOff[2][2] = {{"Desactivado", "Activado"}, {"Off", "On"}};
    static const char *const kRim[4] = {"Blanco cálido", "Blanco frío", "Dorado", "Cian"};
    ModsInfo *m = NULL;
    const OmText *t;
    int i;
    memset(v, 0, sizeof(*v));
    Mods_Lock();
    if (sOmPage == 2 && sOmMod < Mods_Count()) {
        m = Mods_Info(sOmMod);
    }
    v->total = m != NULL ? om_set(m, -1) + 1 : om_mod(-1);
    v->cur = v->total > 0 ? sOmCur % v->total : 0;
    v->top = v->cur >= OM_ROWS ? v->cur - OM_ROWS + 1 : 0;
    v->rows = v->total - v->top < OM_ROWS ? v->total - v->top : OM_ROWS;
    t = m != NULL && !lang ? om_text(m->folder, NULL) : NULL;
    snprintf(v->title, sizeof(v->title), "%s", m == NULL ? lang ? "MODS AND CAMERA" : "MODS Y CÁMARA" : t != NULL ? t->es : m->name);
    if (v->total == 0) {
        snprintf(v->desc, sizeof(v->desc), "%s", lang ? "No mods found: they go in the SD card's bt4/mods folder." :
                 "No se encontraron mods: van en la carpeta bt4/mods de la SD.");
    }
    for (i = 0; i < v->rows; i++) {
        int row = v->top + i;
        if (m == NULL) {
            const ModsInfo *q = Mods_Info(om_mod(row));
            t = lang ? NULL : om_text(q->folder, NULL);
            snprintf(v->name[i], sizeof(v->name[i]), "%s", t != NULL ? t->es : q->name);
            snprintf(v->value[i], sizeof(v->value[i]), "%s", q->enabled && q->error[0] ? lang ? "Stopped" : "Con error" : kOnOff[lang][q->enabled != 0]);
            v->arrows[i] = 1;
            if (row == v->cur) {
                snprintf(v->desc, sizeof(v->desc), "%s", q->enabled && q->error[0] ? q->error : t != NULL ? t->esTip : q->about);
            }
        } else {
            int k = om_set(m, row);
            const ModsSetting *s = k >= 0 ? &m->set[k] : NULL;
            t = s != NULL && !lang ? om_text(m->folder, s->id) : NULL;
            snprintf(v->name[i], sizeof(v->name[i]), "%s", s == NULL ? lang ? "Defaults" : "Restablecer" : t != NULL ? t->es : s->label);
            if (s == NULL) {
                snprintf(v->value[i], sizeof(v->value[i]), "%s", lang ? "Press B" : "Pulsa B");
            } else if (om_is_size(m, s)) {
                snprintf(v->value[i], sizeof(v->value[i]), "%s (%d %%)", kOmSizeName[lang][om_size_at(s)], (int)s->value);
            } else if (s->kind == MODS_SET_TOGGLE) {
                snprintf(v->value[i], sizeof(v->value[i]), "%s", kOnOff[lang][s->value != 0.0]);
            } else if (s->kind == MODS_SET_CHOICE) {
                int c = (int)s->value;
                snprintf(v->value[i], sizeof(v->value[i]), "%s", t != NULL && strcmp(s->id, "rim_colour") == 0 ? kRim[c & 3] : s->choice[c & 7]);
            } else if (s->value == (double)(int)s->value) {
                snprintf(v->value[i], sizeof(v->value[i]), "%d", (int)s->value);
            } else {
                int h = (int)(s->value * 100.0 + (s->value < 0.0 ? -0.5 : 0.5));
                snprintf(v->value[i], sizeof(v->value[i]), "%s%d.%02d", h < 0 ? "-" : "", abs(h) / 100, abs(h) % 100);
            }
            v->arrows[i] = s != NULL;
            if (row == v->cur) {
                snprintf(v->desc, sizeof(v->desc), "%s", s == NULL ? lang ? "Every setting of this mod as it came." :
                         "Todos los ajustes de este mod como venían." : t != NULL ? t->esTip : s->tip);
            }
        }
    }
    Mods_Unlock();
}

/* The text of the mods' HUD (hud_gx2.inc draws the shapes), with the menus' letters: over all their shapes. */
static void hud_mods_text(void)
{
    static char text[MODS_HUD_CHARS / 4];
    const float k = 1080.0f / (float)MODS_HUD_H; /* HUD units -> the menus' */
    float left = 0.0f, right = 0.0f;
    unsigned at = 0;
    int i;
    if (!mf_load()) {
        return;
    }
    sUW = sHud.w * k;
    sUy = HUD_PIC_H / 1080.0f;
    sUx = HUD_PIC_W / sUW;
    sUA = 1.0f;
    sUTextN = 0;
    for (i = 0; i < sHud.count; i++) {
        const ModsCmd *c = &sHud.cmd[i];
        float px, w, x, y;
        int face = MF_ITEM;
        if (c->kind != MODS_CMD_TEXT || c->at + c->n > MODS_HUD_CHARS || at + c->n + 1 > sizeof(text)) {
            continue;
        }
        memcpy(text + at, sHud.text + c->at, c->n);
        text[at + c->n] = '\0';
        px = c->f[2] * k;
        w = u_text_w(text + at, face, px, 0.0f);
        if (c->f[6] > 0.0f && w > c->f[6] * k) { /* (made smaller to fit) */
            px *= c->f[6] * k / w;
            w = c->f[6] * k;
        }
        x = c->f[0] * k;
        x = c->flags & MODS_F_AFTER ? right + x : c->flags & MODS_F_BEFORE ? left - x - w :
            c->align == 1 ? x - w * 0.5f : c->align == 2 ? x - w : x;
        y = c->f[1] * k - (c->flags & MODS_F_BASELINE ? px * 0.8f : 0.0f);
        left = x;
        right = x + w;
        u_text_sh(text + at, x, y, face, px, 0.0f, 0, c->color, (c->color2 | c->color3) & 0xFF ? 2.5f : 0.0f);
        at += c->n + 1;
    }
    u_text_draw();
}
