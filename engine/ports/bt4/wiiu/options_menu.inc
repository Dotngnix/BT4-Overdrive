/* WiiU-PORT-LAB: the port's own options, over whatever is on the screen (+ and - together: io_rt.c, which has the
 * cursor, the choices and the pads while it is open). Only drawn here, with the modern menus' letters
 * (menu_modern.inc). GPL-3.0 (the lab's), AGPL-3.0 with the decomp.
 */
extern int iort_options_open(void), iort_options_cur(void), iort_fps_on(void), iort_scale(void); /* (iort_hud_style: hud_modern.inc) */
extern int PortMenuModern_On(void), PortUnlock_Get(void);

static int sOptions; /* open, as this picture began: the drawing of one picture does not see it change */

static void options_append(int target)
{
    enum { FPS, UI, HUD, SCALE_, MODS, UNLOCK, ROWS }; /* io_rt.c's OPT_* */
    static const char *const kName[2][ROWS] = {
        {"Contador de FPS", "Interfaz de menús", "Barras de pelea", "Resolución de la pelea", "Mods y cámara", "Desbloquear todo"},
        {"FPS counter", "Menu interface", "Fight HUD", "Fight resolution", "Mods and camera", "Unlock everything"}};
    static const char *const kOnOff[2][2] = {{"Desactivado", "Activado"}, {"Off", "On"}};
    static const char *const kMenus[2][2] = {{"Clásica", "Nueva"}, {"Classic", "New"}};
    static const char *const kHud[2][HUD_STYLES] = {{"Originales", "Modernas", "Largas", "Compactas", "Arena", "Rastreador"},
                                                     {"Original", "Modern", "Long bars", "Compact", "Arena", "Scouter"}};
    static const char *const kDesc[2][ROWS] = {
        {"Las imágenes por segundo, arriba a la izquierda.", "Los menús: los nuevos o los del juego original.",
         NULL, NULL, "La cámara de la pelea y los mods de la carpeta bt4/mods de la SD.",
         "Personajes, mapas, música y objetos al 100 %. Conserva tu progreso y no se puede deshacer."},
        {"The pictures per second, at the top left.", "The menus: the new ones or the original game's.",
         NULL, NULL, "The fight's camera and the mods of the SD card's bt4/mods folder.",
         "Characters, stages, music and items at 100 %. Keeps your progress and cannot be undone."}};
    static const char *const kHudDesc[2][HUD_STYLES] = {
        {"Las barras del juego original.", "Barras curvas con el retrato difuminado.", "Barras largas con marco, de la esquina al reloj.",
         "Pequeñas y sin marco: dejan libre la imagen.", "Inclinadas y gruesas, con un color para cada lado.",
         "La vida en un anillo alrededor del retrato y en cifras, como en un rastreador."},
        {"The original game's gauges.", "Curved bars and a soft portrait.", "Long framed bars, from the corner to the timer.",
         "Small and unframed: they leave the picture free.", "Slanted and thick, with a colour for each side.",
         "The health as a ring round the portrait and in figures, as on a scouter."}};
    /* (the console's story fights, 2026-12-24: 100 % the steady 30, 125 % 22 to 30, 150 % 17 to 30) */
    static const char *const kScaleDesc[2][3] = {
        {"Recomendada: la del juego, 30 FPS estables.", "Más nítida: cerca de 30 FPS, con bajadas en las peleas cargadas.",
         "La más nítida: entre 17 y 30 FPS según la pelea."},
        {"Recommended: the game's own, a steady 30 FPS.", "Sharper: close to 30 FPS, with drops in busy fights.",
         "The sharpest: 17 to 30 FPS, depending on the fight."}};
    static const char *const kUnlock[2][4] = {{"Pulsa B", "¿Seguro? B otra vez", "En el menú principal", "Hecho"},
                                              {"Press B", "Sure? B again", "At the main menu", "Done"}};
    static char scale[24]; /* (queued text is drawn later) */
    static float openedAt, barY;
    static int was;
    static OmView view; /* (its text is drawn at the end) */
    static int wasPage;
    const float w = 1040.0f, h = 874.0f, row = 78.0f;
    float now = (float)SDL_GetTicks() / 1000.0f, x, y, a, hx;
    int lang, cur, hud, i, page, rows;

    if (!sOptions || target < 0 || !mf_load() || gsDrawCount + 8 >= MAX_DRAWS || gsVertCount + 6000 >= MAX_VERTS) {
        was = 0;
        return;
    }
    lang = Port_GameProfileEnglish() ? 1 : 0;
    cur = iort_options_cur() % ROWS;
    rows = ROWS;
    page = optmods_page();
    if (page) {
        om_view(&view, lang);
        cur = view.cur - view.top;
        rows = view.rows;
    }
    hud = iort_hud_style() % HUD_STYLES;
    sUW = 1080.0f * (float)Port_PageAspectMilli() / 1000.0f;
    sUy = HUD_PIC_H / 1080.0f;
    sUx = HUD_PIC_W / sUW;
    x = (sUW - w) * 0.5f;
    y = (1080.0f - h) * 0.5f;
    if (!was) {
        openedAt = now;
    }
    if (!was || page != wasPage) {
        barY = (float)cur;
    }
    was = 1;
    wasPage = page;
    barY += ((float)cur - barY) * 0.45f;
    a = m_clamp01((now - openedAt) / 0.15f);

    memset(&sHudDraw, 0, sizeof(sHudDraw));
    sHudDraw.target = target;
    sHudDraw.tex = white_tex();
    sHudDraw.pipeline = pipe_get(1u | 2u << 1 | 4u << 4 | 1u << 10 | 0u << 13 | 7u << 16 | 1u << 23); /* as hud_append */
    sHudVtx0 = gsVertCount;
    sHudOk = 1;
    hud_clip(0, 0, 0, 0, 0);
    sUA = a;
    sUTextN = 0;

    u_rect(0.0f, 0.0f, sUW, 1080.0f, u_rgba(0, 0, 0, 0.5f));
    u_rect4(x, y, x + w, y + h, u_rgba(16, 28, 60, 0.97f), u_rgba(16, 28, 60, 0.97f), u_rgba(5, 8, 20, 0.97f), u_rgba(5, 8, 20, 0.97f));
    u_rect(x, y, x + w, y + 6.0f, u_rgba(255, 140, 30, 1.0f));
    u_text_sh(page ? view.title : lang ? "BT4 OVERDRIVE OPTIONS" : "OPCIONES DE BT4 OVERDRIVE", x + 48.0f, y + 30.0f, MF_TITLE, 60.0f, 1.5f, 0,
              u_rgba(255, 255, 255, 1.0f), 3.0f);
    if (rows > 0) {
        float top = y + 136.0f + barY * row;
        u_rect4(x + 24.0f, top, x + w - 24.0f, top + row - 8.0f, u_rgba(255, 128, 24, 0.95f), u_rgba(255, 150, 40, 0.25f),
                u_rgba(255, 150, 40, 0.25f), u_rgba(225, 84, 8, 0.95f));
    }
    snprintf(scale, sizeof(scale), "%d %%  (%d x %d)", iort_scale(), 512 * iort_scale() / 100, 448 * iort_scale() / 100);
    for (i = 0; i < rows; i++) {
        float ty = y + 136.0f + (float)i * row + 11.0f, vx = x + w - 88.0f;
        const char *v = page ? view.value[i] : i == MODS ? lang ? "Press B" : "Pulsa B" : i == FPS ? kOnOff[lang][iort_fps_on() != 0] : i == UI ? kMenus[lang][PortMenuModern_On() != 0] :
                        i == HUD ? kHud[lang][hud] : i == SCALE_ ? scale : kUnlock[lang][PortUnlock_Get() & 3];
        unsigned c = i == cur ? u_rgba(255, 255, 255, 1.0f) : u_rgba(220, 228, 245, 0.75f);
        u_text_sh(page ? view.name[i] : kName[lang][i], x + 48.0f, ty, MF_ITEM, 38.0f, 0.5f, 0, c, 2.5f);
        u_text_sh(v, vx, ty + 2.0f, MF_BODY, 36.0f, 0.0f, 2, c, 2.0f);
        if (i == cur && (page ? view.arrows[i] : i != UNLOCK && i != MODS)) { /* left and right change it */
            float cy = y + 136.0f + (float)i * row + (row - 8.0f) * 0.5f, lx = vx - u_text_w(v, MF_BODY, 36.0f, 0.0f) - 18.0f, rx = vx + 18.0f;
            unsigned tc = u_rgba(255, 226, 140, 1.0f);
            hud_tri(UX(lx), UY(cy - 10.0f), tc, UX(lx), UY(cy + 10.0f), tc, UX(lx - 14.0f), UY(cy), tc);
            hud_tri(UX(rx), UY(cy - 10.0f), tc, UX(rx), UY(cy + 10.0f), tc, UX(rx + 14.0f), UY(cy), tc);
        }
    }
    mm_desc(page ? view.desc : cur == HUD ? kHudDesc[lang][hud] : cur == SCALE_ ? iort_scale() < 100 ? lang ? "Softer picture; the lightest for the console." :
            "Imagen más suave; la más ligera para la consola." : kScaleDesc[lang][iort_scale() > 125 ? 2 : iort_scale() > 100] : kDesc[lang][cur],
             x + 48.0f, y + 624.0f, w - 96.0f, 30.0f, u_rgba(225, 232, 246, 0.95f));
    u_rect(x + 48.0f, y + h - 158.0f, x + w - 48.0f, y + h - 156.0f, u_rgba(255, 255, 255, 0.18f));
    u_text_sh("Ported By Dotnginx  ·  github.com/Dotngnix/BT4-Overdrive", x + w * 0.5f, y + h - 142.0f, MF_ITEM, 28.0f, 0.5f, 1,
              u_rgba(255, 214, 110, 1.0f), 2.0f);
    hx = x + 48.0f;
    hx += mm_hint(hx, y + h - 70.0f, "B", page == 1 ? lang ? "Settings" : "Ajustes" : lang ? "Change" : "Cambiar");
    mm_hint(hx, y + h - 70.0f, "X", page ? lang ? "Back" : "Volver" : lang ? "Close" : "Cerrar");

    hud_flush();
    u_text_draw();
    sUA = 1.0f;
}
