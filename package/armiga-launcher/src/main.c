/* =============================================================================
 * armiga-launcher — Launcher del sistema armiga para Anbernic RG40XX H
 *
 * Autor:    Vince
 * Proyecto: armiga (https://github.com/amigagamesplus/armiga)
 * Licencia: GPLv3
 * =============================================================================
 */

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <SDL3_image/SDL_image.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/statvfs.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <linux/kd.h>
#include <linux/fb.h>
#include <sys/mman.h>
#include "logo.h"

/* Limpia /dev/fb0 a negro. Necesario porque S05splash pinta el splash
 * "armiga" en el framebuffer legacy (fbcon) UNA sola vez en el boot y
 * nunca se vuelve a tocar. Mientras el launcher tiene el DRM master
 * (SDL) no se ve, pero cada vez que se suelta el master (SDL_Quit()
 * antes de un execl, y de nuevo cuando el proceso siguiente -p.ej.
 * RetroArch- hace su propio setup antes de tomar el DRM) el kernel cae
 * momentaneamente al contenido de fbcon, que sigue siendo el splash
 * "armiga" del arranque -> parpadeo doble del logo antes de que se
 * abra RetroArch. Se limpia una vez aqui, justo tras SDL_Quit(), y
 * queda en negro (persistente en memoria) hasta el proximo boot, que
 * S05splash lo repinta de nuevo. */
static void clear_fb0(void)
{
    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) return;
    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) < 0 ||
        ioctl(fd, FBIOGET_FSCREENINFO, &finfo) < 0) {
        close(fd);
        return;
    }
    size_t fbsize = finfo.smem_len;
    unsigned char *fbmem = mmap(NULL, fbsize, PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd, 0);
    if (fbmem != MAP_FAILED) {
        memset(fbmem, 0, fbsize);
        munmap(fbmem, fbsize);
    }
    close(fd);
}

/* strncpy no garantiza null-terminacion si src >= sz; este helper si */
static void safe_copy(char *dst, const char *src, size_t sz) {
    /* Antes usaba strncpy(), que rellena con ceros el resto del buffer
     * hasta sz-1 aunque src sea mucho mas corto que sz (comun en este
     * fichero: copiar una cadena de 5 caracteres a un buffer de 512).
     * memcpy() de la longitud real evita esas escrituras inutiles. */
    if (!dst || sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strlen(src);
    if (len >= sz) len = sz - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

#define SCREEN_W  640
#define SCREEN_H  480

#define FONT_PATH    "/usr/share/armiga/fonts/JetBrainsMonoNL-ExtraBold.ttf"
#define FONT_PATH_BOLD "/usr/share/armiga/fonts/InterUI-Bold.ttf"
#define FONT_STATUSBAR 16
#define FONT_BADGE 12
#define FONT_MED     13
#define FONT_SM      12
#define FONT_XS      9
/* Altura absoluta comun de los indicadores "mas arriba/abajo" de listas
 * con scroll (Settings, Tema, Timezone): antes cada pantalla la derivaba
 * de su propio y0/item_h/visible, que difieren entre si, asi que aunque
 * la formula relativa fuera identica el resultado en pixeles no lo era
 * (el de Timezone quedaba varios px mas abajo que el de Settings). Fijar
 * el mismo valor absoluto en las tres garantiza que se vean a la misma
 * altura sin importar cuantas filas quepan en cada pantalla. */
#define LIST_MORE_ABOVE_Y 48.0f
#define LIST_MORE_BELOW_Y 418.0f
#define FONT_XSM     10
#define FONT_LG      28

#define COL_BG       {15, 31, 24, 255}
#define COL_CREAM    {231, 239, 231, 255} /* usado antes bajo 3 nombres distintos (GREEN/DKGREEN/GRAY) con el mismo valor */
#define COL_WHITE    {220, 220, 220, 255}
#define COL_SEL_BG   {183, 221, 91, 255}
#define COL_RED      {200,  40,  40, 255}
#define COL_GOLD     {27, 39, 8, 255}
#define COL_KEY_BG   { 22,  22,  22, 255}
#define COL_ROW_BG   {28, 52, 40, 255}
#define COL_DEADZONE {40, 65, 50, 255}
#define THEME_COUNT 12
/* Estructura de tema: acento/texto + fondo general + rojo de alerta,
 * segun lo acordado (no cubre colores de datos como RGB de LEDs). */
typedef struct {
    SDL_Color bg;             /* fondo general de la interfaz */
    SDL_Color accent;         /* acento principal / fondo de seleccion */
    SDL_Color text_on_accent; /* texto oscuro sobre el acento */
    SDL_Color text_light;     /* texto claro sobre fondo oscuro */
    SDL_Color row_bg;         /* fondo de fila/pildora secundaria */
    SDL_Color alert;          /* rojo de alerta/error */
} Theme;
static const char *THEME_NAMES[THEME_COUNT][2] = {
    {"Lima",              "Lime"},
    {"Ambar",             "Amber"},
    {"Cian / Hielo",      "Cyan / Ice"},
    {"Magenta",           "Magenta"},
    {"Carmesi",           "Crimson"},
    {"Fosforo verde",     "Green phosphor"},
    {"Monocromo / Plata", "Monochrome / Silver"},
    {"Workbench 1.3",     "Workbench 1.3"},
    {"Workbench 3.1",     "Workbench 3.1"},
    {"Kickstart Purpura", "Kickstart Purple"},
    {"Marino Pastel",     "Pastel Navy"},
    {"Teal / Marfil",     "Teal / Ivory"},
};
static const Theme THEMES[THEME_COUNT] = {
    /* 1. Lima (original) */
    { {15, 31, 24, 255}, {183, 221, 91, 255}, {27, 39, 8, 255}, {231, 239, 231, 255}, {28, 52, 40, 255}, {200, 40, 40, 255} },
    /* 2. Ambar */
    { {20, 14, 8, 255}, {230, 150, 40, 255}, {40, 24, 4, 255}, {240, 225, 200, 255}, {45, 32, 18, 255}, {210, 60, 40, 255} },
    /* 3. Cian / Hielo */
    { {10, 18, 28, 255}, {70, 200, 220, 255}, {6, 20, 28, 255}, {220, 240, 245, 255}, {18, 34, 48, 255}, {220, 70, 70, 255} },
    /* 4. Magenta */
    { {22, 10, 28, 255}, {230, 80, 180, 255}, {35, 8, 26, 255}, {245, 230, 240, 255}, {40, 18, 46, 255}, {230, 60, 90, 255} },
    /* 5. Carmesi */
    { {26, 10, 10, 255}, {220, 70, 60, 255}, {35, 10, 8, 255}, {240, 220, 210, 255}, {46, 20, 18, 255}, {230, 170, 40, 255} },
    /* 6. Fosforo verde */
    { {8, 8, 8, 255}, {80, 255, 120, 255}, {8, 8, 8, 255}, {200, 255, 210, 255}, {20, 26, 20, 255}, {255, 90, 60, 255} },
    /* 7. Monocromo / Plata */
    { {20, 20, 20, 255}, {216, 216, 216, 255}, {24, 24, 24, 255}, {232, 232, 232, 255}, {36, 36, 36, 255}, {220, 80, 80, 255} },
    /* 8. Workbench 1.3 (Amiga 500/2000, 1987) */
    { {0, 85, 170, 255}, {255, 170, 0, 255}, {0, 0, 0, 255}, {255, 255, 255, 255}, {20, 70, 140, 255}, {220, 60, 40, 255} },
    /* 9. Workbench 3.1 (Amiga 1200/4000, 1993) */
    { {160, 160, 160, 255}, {0, 85, 170, 255}, {255, 255, 255, 255}, {0, 0, 0, 255}, {200, 200, 200, 255}, {200, 40, 40, 255} },
    /* 10. Kickstart Purple (pantalla de insercion de disquete) */
    { {42, 22, 53, 255}, {255, 255, 238, 255}, {26, 12, 32, 255}, {229, 168, 35, 255}, {60, 34, 74, 255}, {225, 70, 90, 255} },
    /* 11. Marino Pastel (azul marino oscuro, texto azul pastel, acento naranja) */
    { {18, 28, 56, 255}, {255, 166, 100, 255}, {20, 28, 52, 255}, {208, 222, 246, 255}, {32, 46, 84, 255}, {232, 90, 110, 255} },
    /* 12. Teal / Marfil (fondo teal, texto marfil, acento naranja) */
    { {15, 118, 110, 255}, {249, 115, 22, 255}, {8, 40, 38, 255}, {255, 251, 235, 255}, {11, 92, 86, 255}, {255, 90, 90, 255} },
};
static Theme g_theme; /* tema activo, fijado en main() tras leer config */


typedef enum {
    STATE_MENU,
    STATE_DEVMODE,
    STATE_CONFIRM,
    STATE_SYSINFO,
    STATE_UPDATE,
    STATE_SETTINGS,
    STATE_WIFI_CONFIG,
    STATE_KEYBOARD,
    STATE_BACKUP_MENU,
    STATE_BACKUP_LIST,
    STATE_LED_CONFIG,
    STATE_TIMEZONE_CONFIG,
    STATE_SCREENDIM_CONFIG,
    STATE_BRIGHTNESS_CONFIG,
    STATE_PERF_CONFIG,
    STATE_THEME_CONFIG,
    STATE_GAME_LIST,
    STATE_BLUETOOTH_CONFIG,
    STATE_AREXX_LIST,
    STATE_AREXX_RUN,
    STATE_CONTROLLER_TEST,
    STATE_SHOTS
} AppState;

typedef enum {
    EXEC_NONE,
    EXEC_SHELL,        /* "Apagar dispositivo" del menu principal: hereda stdio actual (SSH o consola) */
    EXEC_DEV_TERMINAL, /* "Terminal" del modo dev: fuerza consola local /dev/tty0 */
    EXEC_DEV_BTOP,     /* "btop" del modo dev: fuerza consola local /dev/tty0 */
    EXEC_REBOOT,
    EXEC_SHUTDOWN
} ExecRequest;

#define ACTION_NONE    0
#define ACTION_ROMS    1
#define ACTION_UPDATE  2
#define ACTION_INFO    3
#define ACTION_AREXX   4
#define ACTION_SETTINGS 5
#define ACTION_SHELL   6
#define ACTION_REBOOT  7
#define ACTION_GAMES   8
#define ACTION_SHOTS   9

#define KB_ROWS 4
#define KB_MAX_COLS 10
/* Filas de letras, min y mayus intercambiables por modo. Los indices de
   fila/columna coinciden entre minusculas, mayusculas y numeros/simbolos
   para que la navegacion no salte al cambiar de modo. */
static const char *KB_LOWER[KB_ROWS][KB_MAX_COLS] = {
    {"q","w","e","r","t","y","u","i","o","p"},
    {"a","s","d","f","g","h","j","k","l","ñ"},
    {"z","x","c","v","b","n","m","-","_", NULL},
    {" ", NULL},
};
static const char *KB_UPPER[KB_ROWS][KB_MAX_COLS] = {
    {"Q","W","E","R","T","Y","U","I","O","P"},
    {"A","S","D","F","G","H","J","K","L","Ñ"},
    {"Z","X","C","V","B","N","M","-","_", NULL},
    {" ", NULL},
};
static const char *KB_SYMBOLS[KB_ROWS][KB_MAX_COLS] = {
    {"1","2","3","4","5","6","7","8","9","0"},
    {"!","@","#","$","%","^","&","*","(", ")"},
    {".",",","/","\\",":",";","+","=", NULL, NULL},
    {" ", NULL},
};
#define KB_MODE_LOWER   0
#define KB_MODE_UPPER   1
#define KB_MODE_SYMBOLS 2

static const char *kb_key_at(int mode, int row, int col)
{
    if (row < 0 || row >= KB_ROWS || col < 0 || col >= KB_MAX_COLS) return NULL;
    if (mode == KB_MODE_UPPER)   return KB_UPPER[row][col];
    if (mode == KB_MODE_SYMBOLS) return KB_SYMBOLS[row][col];
    return KB_LOWER[row][col];
}
static int kb_row_len(int mode, int row)
{
    int c = 0;
    while (c < KB_MAX_COLS && kb_key_at(mode, row, c) != NULL) c++;
    return c;
}

static const char *MENU_ICONS[] = {
    "[>]",
    "[~]",
    "[i]",
    "[#]",
    "[O]",
};

static const char *MENU_ITEMS[][2] = {
    {"Catálogo Amiga", "Amiga Catalog"},
    {"RetroArch", "RetroArch"},
    {"Capturas", "Screenshots"},
    {"Actualización",    "System Update"},
    {"Diagnóstico del sistema",     "System Diagnostics"},
    {"ARexx Scripts",               "ARexx Scripts"},
    {"Configuración",               "Settings"},
    {"Apagar dispositivo",          "Power Off"},
};
static const char *MENU_DESC[][2] = {
    {"Tu biblioteca con nombres,\n" "datos y caratulas.",
     "Your library with names,\n" "details and cover art."},
    {"Abre RetroArch directamente\n" "con su menu completo.",
     "Open RetroArch directly\n" "with its full menu."},
    {"Revisa las capturas de\n" "pantalla de RetroArch.",
     "Browse your RetroArch\n" "screenshots."},
    {"Descarga e instala la\n" "ultima version de armiga.",
     "Download and install the\n" "latest version of armiga."},
    {"Revisa el estado del\n" "hardware y el sistema.",
     "Check the status of the\n" "hardware and system."},
    {"Scripts del sistema para\n" "tareas y comodidades extra.",
     "System scripts for extra\n" "tasks and conveniences."},
    {"Ajustes del sistema:\n" "red inalambrica y mas.",
     "System settings:\n" "wireless network and more."},
    {"Apaga o reinicia el\n" "dispositivo de forma segura.",
     "Shut down or restart the\n" "device safely."},
};
#define MENU_COUNT 8
/* Accion e icono (indice en menu_icon_tex) por entrada del menu principal.
 * Desacopla el orden visual del menu de los numeros de accion/icono. */
static const int MENU_ACTIONS[MENU_COUNT] = {
    ACTION_GAMES, ACTION_ROMS, ACTION_SHOTS, ACTION_UPDATE, ACTION_INFO,
    ACTION_AREXX, ACTION_SETTINGS, ACTION_SHELL
};
static const int MENU_ICON_IDX[MENU_COUNT] = { 7, 0, 8, 1, 2, 3, 4, 5 };

static const char *SETTINGS_MENU_ITEMS[][2] = {
    {"Red inalámbrica",             "Wireless Network"},
    {"Copia de seguridad",          "Backup"},
    {"LED RGB analógicos",          "Analog Stick LEDs"},
    {"Zona horaria",                "Time Zone"},
    {"Ahorro de pantalla",          "Screen Dimming"},
    {"Calibrado de pantalla",       "Screen Calibration"},
    {"SSH",                         "SSH"},
    {"Samba (\\\\armiga)",           "Samba (\\\\armiga)"},
    {"Rendimiento",                 "Performance"},
    {"Bluetooth",                   "Bluetooth"},
    {"Frecuencia de refresco",       "Refresh Rate"},
    {"Restablecer valores de fábrica", "Factory reset"},
    {"Test de mando",                "Controller Test"},
    {"Tema",                          "Theme"},
};
#define SETTINGS_MENU_COUNT 14
#define SETTINGS_ITEM_THEME 13
#define SETTINGS_ACTION_FACTORY_RESET 11
#define BACKUP_ACTION_RESTORE 12
#define BACKUP_ACTION_DELETE 13
#define MENU_ACTION_POWER 100 /* valor fuera de cualquier rango de indices de menu, para evitar colision con confirm_target de otros contextos */
#define SETTINGS_ITEM_CONTROLLER_TEST 12

/* Tiempos de inactividad seleccionables, en segundos. 0 = Nunca. */
static const int DIM_TIMEOUT_OPTIONS[] = {0, 60, 300, 600, 900, 1800, 3600};
static const char *DIM_TIMEOUT_LABELS[][2] = {
    {"Nunca",     "Never"},
    {"1 minuto",  "1 minute"},
    {"5 minutos", "5 minutes"},
    {"10 minutos","10 minutes"},
    {"15 minutos","15 minutes"},
    {"30 minutos","30 minutes"},
    {"60 minutos","60 minutes"},
};
#define DIM_TIMEOUT_COUNT (int)(sizeof(DIM_TIMEOUT_OPTIONS) / sizeof(DIM_TIMEOUT_OPTIONS[0]))
#define DIM_BACKLIGHT_PATH "/sys/class/backlight/backlight/brightness"
#define DIM_BACKLIGHT_MAX_PATH "/sys/class/backlight/backlight/max_brightness"

typedef struct {
    const char *tz_name;    /* nombre IANA, usado como valor TZ real */
    const char *label[2];   /* etiqueta mostrada, es/en */
} TimezoneEntry;

static const TimezoneEntry TIMEZONE_LIST[] = {
    {"Europe/Madrid",              {"Madrid",        "Madrid"}},
    {"Europe/London",               {"Londres",       "London"}},
    {"Europe/Berlin",               {"Berlín",        "Berlin"}},
    {"Europe/Moscow",               {"Moscú",         "Moscow"}},
    {"America/New_York",            {"Nueva York",    "New York"}},
    {"America/Chicago",             {"Chicago",       "Chicago"}},
    {"America/Denver",              {"Denver",        "Denver"}},
    {"America/Los_Angeles",         {"Los Ángeles",   "Los Angeles"}},
    {"America/Mexico_City",         {"Ciudad de México", "Mexico City"}},
    {"America/Sao_Paulo",           {"São Paulo",     "Sao Paulo"}},
    {"America/Argentina/Buenos_Aires", {"Buenos Aires", "Buenos Aires"}},
    {"Asia/Dubai",                  {"Dubái",         "Dubai"}},
    {"Asia/Kolkata",                {"Bombay",        "Mumbai"}},
    {"Asia/Shanghai",               {"Shanghái",      "Shanghai"}},
    {"Asia/Tokyo",                  {"Tokio",         "Tokyo"}},
    {"Asia/Seoul",                  {"Seúl",          "Seoul"}},
    {"Australia/Sydney",            {"Sídney",        "Sydney"}},
    {"Pacific/Auckland",            {"Auckland",      "Auckland"}},
    {"Africa/Cairo",                {"El Cairo",      "Cairo"}},
    {"UTC",                         {"UTC (sin ajuste)", "UTC (no offset)"}},
};
#define TIMEZONE_LIST_COUNT (int)(sizeof(TIMEZONE_LIST) / sizeof(TIMEZONE_LIST[0]))

static const char *BACKUP_MENU_ITEMS[][2] = {
    {"Crear nueva copia",           "Create new backup"},
    {"Restaurar copia",             "Restore backup"},
};
#define BACKUP_MENU_COUNT 2

#define DEV_ACTION_TERMINAL 0
#define DEV_ACTION_BTOP     1
#define DEV_ACTION_REBOOT   2
#define DEV_ACTION_SHUTDOWN 3
#define DEV_ACTION_FPS_TOGGLE 4

static const char *DEV_MENU_ITEMS[] = {
    "Terminal",
    "btop",
    "Reboot",
    "Shutdown",
    "FPS Counter",
};
#define DEV_MENU_COUNT 5

/* SDL button indices del H700 (confirmados en hardware, no kernel/evdev) */
#define BTN_SDL_B      1
#define BTN_SDL_A      0
#define BTN_SDL_L1     4
#define BTN_SDL_R1     5
#define BTN_SDL_R2     7 /* verificado empiricamente en hardware (evtest + Controller Test) */
#define BTN_SDL_SELECT 8
#define BTN_SDL_START  9
#define BTN_SDL_X      2
#define BTN_SDL_MODE   10
#define DIAG_RESULT    "/tmp/armiga-diag.last" /* stdout de armiga-diag: ruta del informe */

#define DEVMODE_HOLD_MS 3000

#define ARMIGA_CONFIG_PATH "/media/amiga_data/armiga.cfg"
typedef enum { LANG_ES = 0, LANG_EN = 1 } Lang;
static Lang current_lang = LANG_ES;
static const char *tr(const char *es, const char *en)
{
    return (current_lang == LANG_EN) ? en : es;
}

/* Cache en RAM de armiga.cfg para valores leidos en el bucle de render
 * (PERF_PROFILE, SSH_ENABLED). Poblada una vez al arrancar via config_load();
 * los save_* existentes deben actualizar los campos correspondientes tras
 * escribir a disco, para no depender de releer. */
#define GAMMA_STEP 4
#define GAMMA_MAX 24
#define PANEL_CMD_PATH "/sys/kernel/debug/panel-mipi/spi0.0/commands"
typedef struct {
    int perf_profile;
    int ssh_enabled;
    int dim_timeout_sec;
    int dim_percent;
    int brightness_pct;
    int volume_pct;
    int refresh_hz;
    int bt_enabled;
    int wifi_enabled;
    int samba_enabled;
    int theme_index;
    int click_sound_enabled;
    int gamma_offset;
} AppConfigCache;
static AppConfigCache g_cfg = {
    .perf_profile = 1, .ssh_enabled = 1,
    .dim_timeout_sec = 0, .dim_percent = 20,
    .brightness_pct = 80, .volume_pct = 80,
    .refresh_hz = 0, .bt_enabled = 1, .wifi_enabled = 1,
    .samba_enabled = 1, .theme_index = 0, .click_sound_enabled = 1,
};

/* Unica lectura de disco de armiga.cfg al arrancar: puebla g_cfg completo.
 * Todos los read_* de mas abajo devuelven directamente el campo cacheado
 * en vez de reabrir el fichero -- las lecturas en caliente (llamadas desde
 * el bucle de render/input) pasan a ser 0 accesos a disco. Los save_*
 * siguen escribiendo a disco de forma atomica (config_set_kv_multi, ya
 * existente: temp+fsync+rename) y actualizan el campo correspondiente de
 * g_cfg tras escribir, para no depender de releer. */
static void config_load(void)
{
    FILE *f = fopen(ARMIGA_CONFIG_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[32], val[96];
        if (sscanf(line, "%31[^=]=%95s", key, val) == 2) {
            if (!strcmp(key, "PERF_PROFILE")) g_cfg.perf_profile = atoi(val);
            else if (!strcmp(key, "SSH_ENABLED")) g_cfg.ssh_enabled = atoi(val);
            else if (!strcmp(key, "DIM_TIMEOUT")) g_cfg.dim_timeout_sec = atoi(val);
            else if (!strcmp(key, "DIM_PERCENT")) g_cfg.dim_percent = atoi(val);
            else if (!strcmp(key, "BRIGHTNESS_PCT")) g_cfg.brightness_pct = atoi(val);
            else if (!strcmp(key, "VOLUME_PCT")) g_cfg.volume_pct = atoi(val);
            else if (!strcmp(key, "REFRESH_HZ")) g_cfg.refresh_hz = atoi(val);
            else if (!strcmp(key, "REFRESH_120HZ")) { if (!g_cfg.refresh_hz && atoi(val)) g_cfg.refresh_hz = 120; }
            else if (!strcmp(key, "BT_ENABLED")) g_cfg.bt_enabled = atoi(val);
            else if (!strcmp(key, "WIFI_ENABLED")) g_cfg.wifi_enabled = atoi(val);
            else if (!strcmp(key, "SAMBA_ENABLED")) g_cfg.samba_enabled = atoi(val);
            else if (!strcmp(key, "THEME_INDEX")) g_cfg.theme_index = atoi(val);
            else if (!strcmp(key, "CLICK_SOUND_ENABLED")) g_cfg.click_sound_enabled = atoi(val);
            else if (!strcmp(key, "GAMMA_OFFSET")) g_cfg.gamma_offset = atoi(val);
        }
    }
    fclose(f);
    if (g_cfg.perf_profile < 0 || g_cfg.perf_profile > 2) g_cfg.perf_profile = 1;
    g_cfg.ssh_enabled = g_cfg.ssh_enabled ? 1 : 0;
    if (g_cfg.brightness_pct < 5) g_cfg.brightness_pct = 5;
    if (g_cfg.brightness_pct > 100) g_cfg.brightness_pct = 100;
    if (g_cfg.volume_pct < 0) g_cfg.volume_pct = 0;
    if (g_cfg.volume_pct > 100) g_cfg.volume_pct = 100;
    if (g_cfg.refresh_hz != 50 && g_cfg.refresh_hz != 100 && g_cfg.refresh_hz != 120) g_cfg.refresh_hz = 60;
    g_cfg.bt_enabled = g_cfg.bt_enabled ? 1 : 0;
    g_cfg.wifi_enabled = g_cfg.wifi_enabled ? 1 : 0;
    g_cfg.samba_enabled = g_cfg.samba_enabled ? 1 : 0;
    if (g_cfg.gamma_offset < -GAMMA_MAX) g_cfg.gamma_offset = -GAMMA_MAX;
    if (g_cfg.gamma_offset > GAMMA_MAX) g_cfg.gamma_offset = GAMMA_MAX;
    g_cfg.gamma_offset = (g_cfg.gamma_offset / GAMMA_STEP) * GAMMA_STEP;
    if (g_cfg.theme_index < 0 || g_cfg.theme_index >= THEME_COUNT) g_cfg.theme_index = 0;
    g_cfg.click_sound_enabled = g_cfg.click_sound_enabled ? 1 : 0;
}

#define LOCAL_CONSOLE_PATH "/dev/tty0"

/* Redirige stdin/stdout/stderr a la consola local (pantalla+teclado del
 * dispositivo), en vez de heredar los descriptores actuales (que si el
 * launcher se lanzo por SSH, serian los de esa sesion remota). Necesario
 * para que Terminal/btop del modo desarrollador sean usables con un
 * teclado USB conectado directamente al Anbernic. */
static bool redirect_stdio_to_local_console(void)
{
    int fd = open(LOCAL_CONSOLE_PATH, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "armiga-launcher: no se pudo abrir %s: %s\n",
                LOCAL_CONSOLE_PATH, strerror(errno));
        return false;
    }
    /* Forzar tty0 como terminal de control de esta sesion. Sin esto,
     * la shell interactiva (/bin/sh -i) no tiene control de trabajos
     * ("can't access tty; job control turned off") tras el setsid -w
     * del wrapper, que desvincula al launcher de cualquier ctty previo. */
    if (ioctl(fd, TIOCSCTTY, 1) < 0) {
        fprintf(stderr, "armiga-launcher: TIOCSCTTY fallo: %s\n", strerror(errno));
    }
    dup2(fd, STDIN_FILENO);
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    /* SDL/DRM deja la consola en KD_GRAPHICS; sin esto el shell corre
     * pero no se ve nada en pantalla (cursor parpadeando, sin texto). */
    ioctl(fd, KDSETMODE, KD_TEXT);
    /* Limpiar residuos graficos previos (p.ej. armiga-splash) que
     * pudieran seguir en el framebuffer bajo el modo texto. */
    write(fd, "\033[2J\033[H", 7);
    /* El kernel arranca con vt.global_cursor_default=0 (cursor oculto
     * globalmente, para que el launcher grafico no muestre cursor de
     * texto de fondo). Lo reactivamos aqui solo para esta sesion de
     * terminal/btop; al volver al launcher (modo grafico via SDL/DRM)
     * el cursor de texto deja de ser relevante, no hace falta desactivarlo. */
    write(fd, "\033[?25h", 6);
    if (fd > STDERR_FILENO) close(fd);
    return true;
}

static void read_ip_address(char *buf, size_t bufsize)
{
    safe_copy(buf, "sin red", bufsize);
    struct ifaddrs *ifaddr, *ifa;
    if (getifaddrs(&ifaddr) == -1) return;
    for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
        if (ifa->ifa_addr->sa_family != AF_INET) continue;
        if (strcmp(ifa->ifa_name, "wlan0") != 0) continue;
        struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
        inet_ntop(AF_INET, &sa->sin_addr, buf, bufsize);
        break;
    }
    freeifaddrs(ifaddr);
}

static void read_uptime(char *buf, size_t bufsize)
{
    safe_copy(buf, "--", bufsize);
    FILE *f = fopen("/proc/uptime", "r");
    if (!f) return;
    double secs = 0.0;
    if (fscanf(f, "%lf", &secs) == 1) {
        int h = (int)(secs / 3600);
        int m = (int)(secs / 60) % 60;
        snprintf(buf, bufsize, "%dh %dm", h, m);
    }
    fclose(f);
}

static void read_ram_usage(char *buf, size_t bufsize)
{
    safe_copy(buf, "--", bufsize);
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return;
    long mem_total = -1, mem_avail = -1;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "MemTotal:", 9))     sscanf(line, "MemTotal: %ld", &mem_total);
        if (!strncmp(line, "MemAvailable:", 13)) sscanf(line, "MemAvailable: %ld", &mem_avail);
    }
    fclose(f);
    if (mem_total > 0 && mem_avail >= 0) {
        long used_mb = (mem_total - mem_avail) / 1024;
        long total_mb = mem_total / 1024;
        snprintf(buf, bufsize, "%ld/%ld MB", used_mb, total_mb);
    }
}

static void read_disk_usage(const char *path, char *buf, size_t bufsize)
{
    safe_copy(buf, "--", bufsize);
    struct statvfs st;
    if (statvfs(path, &st) != 0) return;
    unsigned long long total_mb = (unsigned long long)st.f_blocks * st.f_frsize / (1024 * 1024);
    unsigned long long free_mb  = (unsigned long long)st.f_bfree  * st.f_frsize / (1024 * 1024);
    unsigned long long used_mb  = total_mb - free_mb;
    snprintf(buf, bufsize, "%llu/%llu MB", used_mb, total_mb);
}

static void read_disk_free_short(const char *path, char *buf, size_t bufsize)
{
    safe_copy(buf, "--", bufsize);
    struct statvfs st;
    if (statvfs(path, &st) != 0) return;
    unsigned long long free_mb = (unsigned long long)st.f_bfree * st.f_frsize / (1024 * 1024);
    if (free_mb >= 1024) {
        snprintf(buf, bufsize, "%.1f GB", free_mb / 1024.0);
    } else {
        snprintf(buf, bufsize, "%llu MB", free_mb);
    }
}
static void read_cpu_temp(char *buf, size_t bufsize)
{
    safe_copy(buf, "--", bufsize);
    FILE *f = fopen("/sys/class/thermal/thermal_zone2/temp", "r"); /* cpu-thermal; zone0 es gpu-thermal */
    if (!f) return;
    int millideg = 0;
    if (fscanf(f, "%d", &millideg) == 1) {
        snprintf(buf, bufsize, "%.1f C", millideg / 1000.0);
    }
    fclose(f);
}

/* Guarda un BMP de la pantalla actual en /media/amiga_data/screenshots/.
 * Devuelve 0 en éxito, -1 en error. */
static int take_screenshot(SDL_Renderer *ren, int screen_w, int screen_h,
                            SDL_Surface *clean_frame)
{
    mkdir("/media/amiga_data/screenshots", 0755);

    /* Nombre de fichero con timestamp */
    time_t t = time(NULL);
    struct tm *lt = localtime(&t);
    char path[128];
    if (lt)
        strftime(path, sizeof(path),
                 "/media/amiga_data/screenshots/armiga_%Y%m%d_%H%M%S.bmp", lt);
    else
        snprintf(path, sizeof(path),
                 "/media/amiga_data/screenshots/armiga_%lu.bmp", (unsigned long)t);

    /* Usa el frame limpio (sin esquinas redondeadas) guardado justo antes
     * de dibujar draw_screen_corners en la ultima iteracion del bucle,
     * en vez de leer el backbuffer actual (que ya incluye las esquinas). */
    SDL_Surface *surf = clean_frame;
    bool owned = false;
    if (!surf) {
        surf = SDL_RenderReadPixels(ren, NULL);
        owned = true;
        if (!surf) return -1;
    }

    int ret = SDL_SaveBMP(surf, path) ? 0 : -1;
    if (owned) SDL_DestroySurface(surf);
    return ret;
}


/* ── Actualización OTA ────────────────────────────────────────────────────── */
#define GITHUB_API_URL "https://api.github.com/repos/amigagamesplus/armiga/releases"
#define UPDATE_DIR     "/media/amiga_data/update"
#define UPDATE_IMG     "/media/amiga_data/update/armiga.img.gz"
#define UPDATE_SHA256  "/media/amiga_data/update/armiga.img.gz.sha256"
#define UPDATE_FLAG    "/media/amiga_data/update/pending"

typedef enum {
    UPD_CHECKING,
    UPD_NO_UPDATE,
    UPD_CONFIRM,
    UPD_DOWNLOADING,
    UPD_VERIFYING,
    UPD_READY,
    UPD_ERROR
} UpdatePhase;

/* Compara versiones semánticas "1.0" vs "1.1" → -1/0/1 */
static int semver_cmp(const char *a, const char *b)
{
    int ma = 0, mi_a = 0, pa = 0;
    int mb = 0, mi_b = 0, pb = 0;
    if (a[0] == 'v' || a[0] == 'V') a++;
    if (b[0] == 'v' || b[0] == 'V') b++;
    sscanf(a, "%d.%d.%d", &ma, &mi_a, &pa);
    sscanf(b, "%d.%d.%d", &mb, &mi_b, &pb);
    if (ma != mb) return ma > mb ? 1 : -1;
    if (mi_a != mi_b) return mi_a > mi_b ? 1 : -1;
    if (pa != pb) return pa > pb ? 1 : -1;
    /* Misma X.Y.Z: la version sin sufijo (release final) es MAYOR que la
     * misma con sufijo de pre-release ("-beta", "-rc1"...). */
    const char *sa = strchr(a, '-');
    const char *sb = strchr(b, '-');
    if (!sa && sb) return 1;
    if (sa && !sb) return -1;
    if (sa && sb) { int c = strcmp(sa, sb); return c > 0 ? 1 : (c < 0 ? -1 : 0); }
    return 0;
}

/* Consulta GitHub API y devuelve versión+URL del asset.
 * Usa curl para peticiones HTTPS. Devuelve 0 si OK. */
/* PID del hijo curl para la consulta a la API de GitHub (async). */
static pid_t s_checkjson_pid = -1;
/* PID del hijo curl para la descarga del .sha256 (async, fase VERIFYING). */
static pid_t s_sha_pid = -1;
/* Datos del release mas reciente (API de GitHub): tamano exacto y SHA256 del
 * .img.gz y fecha de publicacion (AAAA-MM-DD). */
static long long s_upd_size = 0;
static char s_upd_digest[65] = "";
static char s_upd_published[16] = "";
/* Progreso de la descarga: bytes en disco, velocidad suavizada (B/s) y ETA (s, -1 = desconocido). */
static long long s_upd_bytes = 0;
static float s_upd_speed = 0.0f;
static int s_upd_eta = -1;
static Uint64 s_upd_sp_t = 0;
static long long s_upd_sp_b = 0;
#define CHECK_JSON_TMP "/tmp/armiga_release.json"
#define BG_CHECK_JSON_TMP "/tmp/armiga_bgcheck.json"
/* Lanza curl en background hacia out_path, sin pasar por shell (B01). */
static pid_t spawn_curl_to_file(const char *url, const char *out_path, const char *max_time_secs)
{
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); }
        execlp("curl", "curl", "-s", "--max-time", max_time_secs, "-L",
               "-o", out_path, url, (char *)NULL);
        _exit(127);
    }
    return pid;
}
/* Sondea un curl lanzado con spawn_curl_to_file. Devuelve: 0=en curso,
 * 1=completado con exito (fichero existe y pesa >= min_size_ok),
 * -1=error (proceso fallo o fichero vacio/ausente). */
static int poll_curl_pid(pid_t *pid_var, const char *out_path, long min_size_ok)
{
    if (*pid_var <= 0) return -1;
    int status = 0;
    pid_t r = waitpid(*pid_var, &status, WNOHANG);
    if (r == 0) return 0;
    *pid_var = -1;
    if (r > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        struct stat st;
        if (stat(out_path, &st) == 0 && st.st_size >= min_size_ok) return 1;
    }
    return -1;
}
/* Lanza en background la consulta a la API de GitHub (R01: permite animar
 * "Comprobando..." mientras se espera la respuesta de red). */
static void start_check_update_async(void)
{
    unlink(CHECK_JSON_TMP);
    s_checkjson_pid = spawn_curl_to_file(GITHUB_API_URL, CHECK_JSON_TMP, "10");
}
/* Parsea el JSON ya descargado por start_check_update_async(). Llamar solo
 * cuando poll_curl_pid() haya devuelto != 0 para el fetch. */
static int finish_check_update(const char *json_path, const char *current_ver,
                        char *new_ver, size_t new_ver_sz,
                        char *dl_url, size_t dl_url_sz,
                        char *sha_url, size_t sha_url_sz)
{
    safe_copy(new_ver, "", new_ver_sz);
    safe_copy(dl_url,  "", dl_url_sz);
    safe_copy(sha_url, "", sha_url_sz);
    s_upd_size = 0;
    s_upd_digest[0] = '\0';
    s_upd_published[0] = '\0';
    FILE *f = fopen(json_path, "r");
    if (!f) return -1;
    char line[512];
    char tag[32] = "";
    char asset_url[512] = "";
    char sha_asset_url[512] = "";
    bool in_assets = false;
    char last_name[128] = "";
    char published[16] = "";
    long long last_size = 0, asset_size = 0;
    char last_digest[72] = "", asset_digest[72] = "";
    while (fgets(line, sizeof(line), f)) {
        char *p;
        if ((p = strstr(line, "\"tag_name\""))) {
            sscanf(p, "\"tag_name\" : \"%31[^\"]\"", tag);
            if (!tag[0]) sscanf(p, "\"tag_name\":\"%31[^\"]\"", tag);
            if (!tag[0]) sscanf(p, "\"tag_name\": \"%31[^\"]\"", tag);
        }
        if (!in_assets && !published[0] && (p = strstr(line, "\"published_at\"")))
            sscanf(p, "\"published_at\"%*[ :]\"%10[^\"]\"", published);
        if (strstr(line, "\"assets\"")) in_assets = true;
        if (in_assets) {
            if ((p = strstr(line, "\"size\"")) && strchr(p, ':'))
                last_size = atoll(strchr(p, ':') + 1);
            if ((p = strstr(line, "\"digest\""))) {
                char *sh = strstr(p, "sha256:");
                last_digest[0] = '\0';
                if (sh) sscanf(sh + 7, "%64[0-9a-fA-F]", last_digest);
            }
            if ((p = strstr(line, "\"name\""))) {
                last_name[0] = '\0';
                last_size = 0;
                last_digest[0] = '\0';
                sscanf(p, "\"name\" : \"%127[^\"]\"", last_name);
                if (!last_name[0]) sscanf(p, "\"name\":\"%127[^\"]\"", last_name);
                if (!last_name[0]) sscanf(p, "\"name\": \"%127[^\"]\"", last_name);
            }
            if ((p = strstr(line, "\"browser_download_url\""))) {
                char url[512] = "";
                sscanf(p, "\"browser_download_url\" : \"%511[^\"]\"", url);
                if (!url[0]) sscanf(p, "\"browser_download_url\":\"%511[^\"]\"", url);
                if (!url[0]) sscanf(p, "\"browser_download_url\": \"%511[^\"]\"", url);
                if (strstr(last_name, ".img.gz") && !strstr(last_name, ".sha256")) {
                    safe_copy(asset_url, url, sizeof(asset_url));
                    asset_size = last_size;
                    safe_copy(asset_digest, last_digest, sizeof(asset_digest));
                }
                if (strstr(last_name, ".sha256"))
                    safe_copy(sha_asset_url, url, sizeof(sha_asset_url));
                if (asset_url[0] && sha_asset_url[0]) goto parse_done;
            }
        }
    }
    parse_done:
    fclose(f);
    unlink(json_path);
    if (!tag[0] || !asset_url[0]) return 0;
    s_upd_size = asset_size;
    safe_copy(s_upd_digest, asset_digest, sizeof(s_upd_digest));
    safe_copy(s_upd_published, published, sizeof(s_upd_published));
    const char *ver = tag;
    if (ver[0] == 'v') ver++;
    safe_copy(new_ver, ver, new_ver_sz);
    safe_copy(dl_url,  asset_url,     dl_url_sz);
    safe_copy(sha_url, sha_asset_url, sha_url_sz);
#ifdef ARMIGA_NOTES_TEST
    return 1;
#endif
    return semver_cmp(ver, current_ver) > 0 ? 1 : 0;
}

/* ===== Notas de la version (release-notes/<ver>.md) en la pantalla OTA ===== */
#define NOTES_TMP "/tmp/armiga_notes.md"
#define NOTES_MAX_LINES 96
typedef struct { char text[200]; unsigned char kind; } NoteLine; /* 0 texto, 1 titulo, 2 vineta, 3 continuacion de vineta */
static NoteLine s_note_lines[NOTES_MAX_LINES];
static int s_note_n = 0;
static int s_notes_state = 0; /* 0 sin pedir, 1 descargando, 2 descargadas, 3 listas, 4 no disponibles */
static pid_t s_notes_pid = -1;
static int s_notes_scroll = 0;
static Uint64 s_notes_next_tick = 0;

static void notes_start(const char *ver)
{
    char base[32];
    safe_copy(base, ver, sizeof(base));
    char *dash = strchr(base, '-');
    if (dash) *dash = '\0';
    char url[256];
    snprintf(url, sizeof(url),
             "https://raw.githubusercontent.com/amigagamesplus/armiga/v%s/release-notes/v%s.md", ver, base);
#ifdef ARMIGA_NOTES_TEST
    snprintf(url, sizeof(url),
             "https://raw.githubusercontent.com/amigagamesplus/armiga/v1.0.19-beta/release-notes/v1.0.19.md");
#endif
    unlink(NOTES_TMP);
    s_note_n = 0;
    s_notes_scroll = 0;
    pid_t pid = fork();
    if (pid < 0) { s_notes_state = 4; return; }
    if (pid == 0) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); }
        execlp("curl", "curl", "-s", "-f", "--max-time", "10", "-L", "-o", NOTES_TMP, url, (char *)NULL);
        _exit(127);
    }
    s_notes_pid = pid;
    s_notes_state = 1;
}

static void notes_poll(void)
{
    if (s_notes_state != 1) return;
    int r = poll_curl_pid(&s_notes_pid, NOTES_TMP, 1);
    if (r == 0) return;
    s_notes_state = (r > 0) ? 2 : 4;
}

/* Convierte el Markdown simple de las notas en lineas ya envueltas al ancho dado. */
static void notes_build(TTF_Font *f, float max_w)
{
    s_note_n = 0;
    FILE *fp = fopen(NOTES_TMP, "r");
    if (!fp) { s_notes_state = 4; return; }
    char raw[1024];
    bool last_blank = true;
    while (fgets(raw, sizeof(raw), fp) && s_note_n < NOTES_MAX_LINES) {
        size_t l = strlen(raw);
        while (l && (raw[l - 1] == '\n' || raw[l - 1] == '\r' || raw[l - 1] == ' ')) raw[--l] = '\0';
        char *p = raw;
        unsigned char kind = 0;
        float w_avail = max_w;
        if (*p == '#') {
            while (*p == '#') p++;
            while (*p == ' ') p++;
            kind = 1;
        } else if (p[0] == '-' && p[1] == ' ') {
            p += 2;
            kind = 2;
            w_avail = max_w - 14.0f;
        }
        char clean[1024];
        size_t k = 0;
        for (; *p && k < sizeof(clean) - 1; p++)
            if (*p != '`' && *p != '*') clean[k++] = *p;
        clean[k] = '\0';
        if (!clean[0]) {
            if (!last_blank && s_note_n < NOTES_MAX_LINES) {
                s_note_lines[s_note_n].text[0] = '\0';
                s_note_lines[s_note_n].kind = 0;
                s_note_n++;
            }
            last_blank = true;
            continue;
        }
        last_blank = false;
        char line[200] = "";
        char *save = NULL;
        char *word = strtok_r(clean, " ", &save);
        bool first = true;
        while (word && s_note_n < NOTES_MAX_LINES) {
            char cand[512];
            if (line[0]) snprintf(cand, sizeof(cand), "%s %s", line, word);
            else snprintf(cand, sizeof(cand), "%s", word);
            int tw = 0, th = 0;
            TTF_GetStringSize(f, cand, 0, &tw, &th);
            if ((float)tw > w_avail && line[0]) {
                safe_copy(s_note_lines[s_note_n].text, line, sizeof(s_note_lines[0].text));
                s_note_lines[s_note_n].kind = (kind == 2 && !first) ? 3 : kind;
                s_note_n++;
                first = false;
                snprintf(line, sizeof(line), "%s", word);
            } else {
                snprintf(line, sizeof(line), "%s", cand);
            }
            word = strtok_r(NULL, " ", &save);
        }
        if (line[0] && s_note_n < NOTES_MAX_LINES) {
            safe_copy(s_note_lines[s_note_n].text, line, sizeof(s_note_lines[0].text));
            s_note_lines[s_note_n].kind = (kind == 2 && !first) ? 3 : kind;
            s_note_n++;
        }
    }
    fclose(fp);
    while (s_note_n > 0 && s_note_lines[s_note_n - 1].text[0] == '\0') s_note_n--;
    s_notes_state = (s_note_n > 0) ? 3 : 4;
}

/* Descarga el .img.gz con progreso. Ejecuta curl en background y
 * monitoriza el fichero destino para actualizar la barra.
 *
 * Tolerancia a red inestable (WiFi de mano, cortes frecuentes):
 * - Si la URL coincide con el ultimo intento, NO se borra el .img.gz
 *   parcial: curl -C - retoma desde el byte ya descargado en vez de
 *   volver a empezar de 0. Solo se borra al cambiar de version/URL
 *   (nueva actualizacion) o tras verificar SHA256 con exito.
 * - --retry/--retry-delay/--connect-timeout dan margen a curl para
 *   recuperarse de cortes breves sin abortar el proceso entero. */
/* PID real del hijo curl (no via fichero, evita reciclado de PID). */
static pid_t s_curl_pid = -1;
static char s_last_download_url[512] = "";
static int download_update(const char *url, float *progress_out)
{
    mkdir(UPDATE_DIR, 0755);
    bool same_target = (strcmp(url, s_last_download_url) == 0);
    if (!same_target) {
        /* Nueva version/URL distinta a la del ultimo intento: descartar
         * cualquier descarga parcial previa, no es reanudable. */
        unlink(UPDATE_IMG);
        unlink(UPDATE_SHA256);
        safe_copy(s_last_download_url, url, sizeof(s_last_download_url));
    }
    s_curl_pid = -1;
    s_upd_bytes = 0;
    s_upd_speed = 0.0f;
    s_upd_eta = -1;
    s_upd_sp_t = 0;
    s_upd_sp_b = 0;

    pid_t pid = fork();
    if (pid < 0) return -1; /* fork fallo */
    if (pid == 0) {
        /* Hijo: redirige salida y ejecuta curl directamente, sin shell.
         * url llega como argv literal: sin interpolacion, sin riesgo de
         * inyeccion de comandos (B01). */
        int fd = open("/tmp/curl_progress", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); }
        execlp("curl", "curl", "-s", "-C", "-",
               "--retry", "3", "--retry-delay", "2",
               "--connect-timeout", "15", "--speed-limit", "1024", "--speed-time", "30", "-L",
               "-o", UPDATE_IMG, url, (char *)NULL);
        _exit(127); /* solo si execlp falla */
    }
    s_curl_pid = pid;
    *progress_out = 0.0f;
    return 0;
}

static float get_download_progress(const char *url)
{
    (void)url;
    if (s_curl_pid <= 0) return -1.0f; /* error */
    int status = 0;
    pid_t r = waitpid(s_curl_pid, &status, WNOHANG);
    bool running = (r == 0);
    if (!running) {
        s_curl_pid = -1;
        /* Verificar que el fichero existe y tiene tamaño, y que curl salio OK */
        struct stat st;
        bool curl_ok = (r > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        if (curl_ok && stat(UPDATE_IMG, &st) == 0 && st.st_size > 1024*1024) {
            s_upd_bytes = (long long)st.st_size;
            if (s_upd_size <= 0 || (long long)st.st_size == s_upd_size)
                return 1.0f; /* completado */
            if ((long long)st.st_size > s_upd_size)
                unlink(UPDATE_IMG); /* mas grande de lo esperado: corrupto, no reanudable */
        }
        return -1.0f; /* error */
    }

    /* Progreso real: bytes en disco / tamano exacto del asset (API de GitHub).
     * Nunca devuelve 0.0f: el bucle principal lo usa como "descarga no iniciada". */
    struct stat st;
    if (stat(UPDATE_IMG, &st) != 0) return 0.001f;
    s_upd_bytes = (long long)st.st_size;
    if (s_upd_size <= 0) return 0.001f;
    float pct = (float)((double)st.st_size / (double)s_upd_size);
    if (pct < 0.001f) pct = 0.001f;
    if (pct > 0.999f) pct = 0.999f;
    return pct;
}

/* ==== UPD VERIFY BEGIN ==== */
/* Verificacion del .img.gz: SHA-256 calculado en un proceso hijo (la interfaz no
 * se bloquea) que informa del progreso por una tuberia. El hash esperado sale del
 * campo "digest" de la API de GitHub; si no esta, del fichero .sha256. */
typedef struct { Uint32 h[8]; Uint64 len; Uint8 buf[64]; int n; } Sha256Ctx;
static const Uint32 sha256_k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};
#define SHA_ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha256_block(Sha256Ctx *c, const Uint8 *p)
{
    Uint32 w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((Uint32)p[4*i] << 24) | ((Uint32)p[4*i+1] << 16) | ((Uint32)p[4*i+2] << 8) | (Uint32)p[4*i+3];
    for (int i = 16; i < 64; i++) {
        Uint32 s0 = SHA_ROR(w[i-15], 7) ^ SHA_ROR(w[i-15], 18) ^ (w[i-15] >> 3);
        Uint32 s1 = SHA_ROR(w[i-2], 17) ^ SHA_ROR(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    Uint32 a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    Uint32 e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        Uint32 S1 = SHA_ROR(e, 6) ^ SHA_ROR(e, 11) ^ SHA_ROR(e, 25);
        Uint32 ch = (e & f) ^ (~e & g);
        Uint32 t1 = h + S1 + ch + sha256_k[i] + w[i];
        Uint32 S0 = SHA_ROR(a, 2) ^ SHA_ROR(a, 13) ^ SHA_ROR(a, 22);
        Uint32 mj = (a & b) ^ (a & cc) ^ (b & cc);
        Uint32 t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}
static void sha256_init(Sha256Ctx *c)
{
    static const Uint32 iv[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(c->h, iv, sizeof(iv));
    c->len = 0;
    c->n = 0;
}
static void sha256_update(Sha256Ctx *c, const Uint8 *p, size_t len)
{
    c->len += len;
    while (len > 0) {
        if (c->n == 0 && len >= 64) { sha256_block(c, p); p += 64; len -= 64; continue; }
        size_t take = 64 - (size_t)c->n;
        if (take > len) take = len;
        memcpy(c->buf + c->n, p, take);
        c->n += (int)take; p += take; len -= take;
        if (c->n == 64) { sha256_block(c, c->buf); c->n = 0; }
    }
}
static void sha256_final(Sha256Ctx *c, Uint8 out[32])
{
    Uint64 bits = c->len * 8;
    Uint8 pad = 0x80;
    sha256_update(c, &pad, 1);
    pad = 0;
    while (c->n != 56) sha256_update(c, &pad, 1);
    Uint8 lb[8];
    for (int i = 0; i < 8; i++) lb[i] = (Uint8)(bits >> (56 - 8 * i));
    sha256_update(c, lb, 8);
    for (int i = 0; i < 8; i++) {
        out[4*i]   = (Uint8)(c->h[i] >> 24);
        out[4*i+1] = (Uint8)(c->h[i] >> 16);
        out[4*i+2] = (Uint8)(c->h[i] >> 8);
        out[4*i+3] = (Uint8)(c->h[i]);
    }
}
typedef struct { long long done; int final; int err; Uint8 digest[32]; } VfyMsg;
static pid_t s_vfy_pid = -1;
static int s_vfy_fd = -1;
static long long s_vfy_done = 0;
static Uint64 s_vfy_t0 = 0;
static int s_vfy_phase = 0;          /* 0 sin iniciar, 1 bajando el .sha256, 2 calculando el hash, -1 error */
static char s_vfy_expected[65] = "";
static char s_vfy_got[65] = "";
static char s_vfy_src[8] = "";       /* origen del hash esperado: "api" o "file" */
static void vfy_hex(const Uint8 *d, char *out)
{
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { out[2*i] = hx[d[i] >> 4]; out[2*i+1] = hx[d[i] & 15]; }
    out[64] = '\0';
}
static void vfy_lower(char *s)
{
    for (; *s; s++) if (*s >= 'A' && *s <= 'F') *s = (char)(*s + 32);
}
static void vfy_cleanup(void)
{
    if (s_vfy_fd >= 0) { close(s_vfy_fd); s_vfy_fd = -1; }
    if (s_vfy_pid > 0) { kill(s_vfy_pid, SIGKILL); waitpid(s_vfy_pid, NULL, 0); s_vfy_pid = -1; }
}
static int verify_start(void)
{
    vfy_cleanup();
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        close(fds[0]);
        VfyMsg m;
        memset(&m, 0, sizeof(m));
        int fd = open(UPDATE_IMG, O_RDONLY);
        if (fd < 0) {
            m.final = 1; m.err = 1;
            if (write(fds[1], &m, sizeof(m)) < 0) { }
            _exit(1);
        }
        static Uint8 buf[262144];
        Sha256Ctx c;
        sha256_init(&c);
        ssize_t n;
        long long tot = 0;
        int k = 0;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            sha256_update(&c, buf, (size_t)n);
            tot += n;
            if (++k % 16 == 0) { m.done = tot; if (write(fds[1], &m, sizeof(m)) < 0) { } }
        }
        m.done = tot;
        m.final = 1;
        m.err = (n < 0);
        sha256_final(&c, m.digest);
        if (write(fds[1], &m, sizeof(m)) < 0) { }
        _exit(0);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    s_vfy_pid = pid;
    s_vfy_fd = fds[0];
    s_vfy_done = 0;
    s_vfy_t0 = SDL_GetTicks();
    s_vfy_got[0] = '\0';
    return 0;
}
/* 0 = en curso, 1 = terminado (s_vfy_got relleno), -1 = error de lectura */
static int verify_poll(void)
{
    if (s_vfy_fd < 0) return -1;
    VfyMsg m;
    ssize_t r;
    while ((r = read(s_vfy_fd, &m, sizeof(m))) == (ssize_t)sizeof(m)) {
        s_vfy_done = m.done;
        if (m.final) {
            vfy_hex(m.digest, s_vfy_got);
            int err = m.err;
            vfy_cleanup();
            return err ? -1 : 1;
        }
    }
    if (r == 0) { vfy_cleanup(); return -1; } /* el hijo murio sin mensaje final */
    return 0;
}
static void upd_log_line(const char *msg)
{
    FILE *f = fopen(UPDATE_DIR "/verify.log", "a");
    if (!f) return;
    char ts[40] = "";
    time_t t = time(NULL);
    struct tm *tmv = gmtime(&t);
    if (tmv) strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S UTC", tmv);
    fprintf(f, "%s: %s\n", ts, msg);
    fclose(f);
}
/* ==== UPD VERIFY END ==== */

static void write_update_flag(void)
{
    FILE *f = fopen(UPDATE_FLAG, "w");
    if (f) { fprintf(f, "pending\n"); fclose(f); }
}

static void apply_timezone(void)
{
    FILE *f = fopen(ARMIGA_CONFIG_PATH, "r");
    if (!f) return; /* sin config -> se queda en UTC (default del sistema) */

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[32], val[96];
        if (sscanf(line, "%31[^=]=%95s", key, val) == 2) {
            if (!strcmp(key, "TZ")) {
                setenv("TZ", val, 1);
                tzset();
            } else if (!strcmp(key, "LANG")) {
                current_lang = (!strcmp(val, "EN")) ? LANG_EN : LANG_ES;
            }
        }
    }
    fclose(f);
}
/* Escritura atomica generica de N claves en ARMIGA_CONFIG_PATH,
 * preservando el resto de lineas. Reemplaza el patron duplicado de las
 * 9 funciones save_*_config. Fichero temporal + fsync + rename evita
 * corrupcion de armiga.cfg si la consola se apaga a mitad de guardado. */
static void config_set_kv_multi(const char *keys[], const char *vals[], int count)
{
    char lines[32][128];
    int n = 0;
    FILE *f = fopen(ARMIGA_CONFIG_PATH, "r");
    if (f) {
        while (n < 32 && fgets(lines[n], sizeof(lines[n]), f)) {
            char line_key[32], line_val[96];
            bool skip = false;
            if (sscanf(lines[n], "%31[^=]=%95s", line_key, line_val) == 2) {
                for (int i = 0; i < count; i++) {
                    if (!strcmp(line_key, keys[i])) { skip = true; break; }
                }
            }
            if (skip) continue;
            n++;
        }
        fclose(f);
    }
    char tmp_path[160];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", ARMIGA_CONFIG_PATH);
    f = fopen(tmp_path, "w");
    if (!f) return;
    for (int i = 0; i < n; i++) fputs(lines[i], f);
    for (int i = 0; i < count; i++) fprintf(f, "%s=%s\n", keys[i], vals[i]);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    rename(tmp_path, ARMIGA_CONFIG_PATH);
}
static void config_set_kv(const char *key, const char *val)
{
    const char *keys[1] = { key };
    const char *vals[1] = { val };
    config_set_kv_multi(keys, vals, 1);
}
/* Guarda el idioma actual en armiga.cfg. */
static void save_lang_config(void)
{
    config_set_kv("LANG", (current_lang == LANG_EN) ? "EN" : "ES");
}
/* Lee el valor TZ actual de armiga.cfg (sin aplicarlo, solo para saber
 * cual esta activo, ej. al abrir el selector de zona horaria). */
static void read_current_tz(char *tz_name, size_t tz_sz)
{
    strncpy(tz_name, "UTC", tz_sz - 1);
    tz_name[tz_sz - 1] = 0;
    FILE *f = fopen(ARMIGA_CONFIG_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[32], val[96];
        if (sscanf(line, "%31[^=]=%95s", key, val) == 2 && !strcmp(key, "TZ")) {
            strncpy(tz_name, val, tz_sz - 1);
            tz_name[tz_sz - 1] = 0;
        }
    }
    fclose(f);
}
/* Guarda TZ en armiga.cfg. */
static void save_timezone_config(const char *tz_name)
{
    config_set_kv("TZ", tz_name);
}

static bool read_sysfs_str(const char *path, char *buf, size_t bufsize)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = (fgets(buf, (int)bufsize, f) != NULL);
    fclose(f);
    if (ok) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r')) {
            buf[--len] = '\0';
        }
    }
    return ok;
}

static bool read_sysfs_int(const char *path, int *out)
{
    char buf[16];
    if (!read_sysfs_str(path, buf, sizeof(buf))) return false;
    *out = atoi(buf);
    return true;
}

static bool s_status_charging = false;
static SDL_Texture *s_battery_charging_icon_tex = NULL;
static void update_status(char *time_str, size_t time_str_sz,
                          bool *wifi_up, int *battery_pct)
{
    time_t t = time(NULL);
    struct tm *lt = localtime(&t);
    if (lt) strftime(time_str, time_str_sz, "%H:%M", lt);
    else    strncpy(time_str, "--:--", time_str_sz);

    char operstate[16] = {0};
    *wifi_up = read_sysfs_str("/sys/class/net/wlan0/operstate", operstate, sizeof(operstate))
               && strncmp(operstate, "up", 2) == 0;

    int cap = -1;
    read_sysfs_int("/sys/class/power_supply/battery/capacity", &cap);
    *battery_pct = cap;

    char chg_status[16] = {0};
    s_status_charging = read_sysfs_str("/sys/class/power_supply/battery/status", chg_status, sizeof(chg_status))
                         && (strcmp(chg_status, "Charging") == 0 || strcmp(chg_status, "Full") == 0);
}

#define WIFI_CONF_PATH "/media/amiga_data/wifi.conf"
static void read_wifi_conf(char *ssid, size_t ssid_sz, char *password, size_t password_sz)
{
    safe_copy(ssid, "", ssid_sz);
    safe_copy(password, "", password_sz);
    FILE *f = fopen(WIFI_CONF_PATH, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "SSID=", 5))
            safe_copy(ssid, line + 5, ssid_sz);
        else if (!strncmp(line, "PASSWORD=", 9))
            safe_copy(password, line + 9, password_sz);
    }
    fclose(f);
}
static bool save_wifi_conf(const char *ssid, const char *password)
{
    FILE *f = fopen(WIFI_CONF_PATH, "w");
    if (!f) return false;
    fprintf(f, "SSID=%s\nPASSWORD=%s\n", ssid, password);
    fclose(f);
    return true;
}
static int read_max_brightness(void)
{
    FILE *f = fopen(DIM_BACKLIGHT_MAX_PATH, "r");
    if (!f) return 2499; /* fallback razonable si el sysfs no responde */
    int v = 2499;
    if (fscanf(f, "%d", &v) != 1) v = 2499;
    fclose(f);
    return v;
}
static int read_current_brightness(void)
{
    FILE *f = fopen(DIM_BACKLIGHT_PATH, "r");
    if (!f) return -1;
    int v = -1;
    if (fscanf(f, "%d", &v) != 1) v = -1;
    fclose(f);
    return v;
}
/* Cambia el gobernador de CPU en todos los cores. Usado al atenuar/
 * restaurar pantalla (ahorro de bateria durante inactividad). */
static void set_cpu_governor(const char *gov)
{
    for (int i = 0; i < 8; i++) {
        char path[80];
        snprintf(path, sizeof(path),
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", i);
        FILE *f = fopen(path, "w");
        if (!f) continue; /* ese core puede no existir, no es error */
        fprintf(f, "%s", gov);
        fclose(f);
    }
}
/* Escribe un valor en un fichero sysfs directamente (open/write/close),
 * evitando el fork+exec de /bin/sh que supone system("echo ... > ..."). */
static void write_sysfs_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return;
    ssize_t unused_result = write(fd, val, strlen(val));
    (void)unused_result;
    close(fd);
}
static void write_brightness(int value)
{
    FILE *f = fopen(DIM_BACKLIGHT_PATH, "w");
    if (!f) return;
    fprintf(f, "%d", value);
    fclose(f);
}
/* Lee DIM_TIMEOUT y DIM_PERCENT de armiga.cfg. Defaults: Nunca (0), 20%. */
static void read_dim_config(int *timeout_sec, int *dim_percent)
{
    *timeout_sec = g_cfg.dim_timeout_sec;
    *dim_percent = g_cfg.dim_percent;
}
/* Guarda DIM_TIMEOUT y DIM_PERCENT en armiga.cfg, una unica escritura
 * atomica (ambas claves juntas). */
static void save_dim_config(int timeout_sec, int dim_percent)
{
    char v1[16], v2[16];
    snprintf(v1, sizeof(v1), "%d", timeout_sec);
    snprintf(v2, sizeof(v2), "%d", dim_percent);
    const char *keys[2] = { "DIM_TIMEOUT", "DIM_PERCENT" };
    const char *vals[2] = { v1, v2 };
    config_set_kv_multi(keys, vals, 2);
    g_cfg.dim_timeout_sec = timeout_sec;
    g_cfg.dim_percent = dim_percent;
}
/* Lee BRIGHTNESS_PCT de armiga.cfg. Default: 80%. */
static int read_brightness_config(void)
{
    return g_cfg.brightness_pct;
}
/* Guarda BRIGHTNESS_PCT en armiga.cfg. */
static void save_brightness_config(int pct)
{
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    char v[16];
    snprintf(v, sizeof(v), "%d", pct);
    config_set_kv("BRIGHTNESS_PCT", v);
    g_cfg.brightness_pct = pct;
}
/* ===== Gamma del panel (solo RG40XX H) ===== */
/* El panel (SPI, familia NV3051D) tiene dos tablas de gamma en el banco 2;
 * el punto 7 de cada una (registros B7 y D7) actua como mando de gamma:
 * + oscurece, - aclara. Valores de fabrica: B7=0x42, D7=0x40. Se escribe
 * por debugfs (panel-mipi/<dev>/commands). Al reiniciar el panel recupera
 * el init del firmware, asi que se reaplica al arrancar el launcher. */
static int s_gamma_supported = -1;
static bool panel_gamma_supported(void)
{
    if (s_gamma_supported < 0) {
        char buf[64] = "";
        FILE *f = fopen("/proc/device-tree/spi/panel@0/compatible", "r");
        if (f) {
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            buf[n] = '\0';
            fclose(f);
        }
        s_gamma_supported = (strcmp(buf, "anbernic,rg40xx-panel") == 0) ? 1 : 0;
    }
    return s_gamma_supported == 1;
}
static void panel_gamma_apply(int off)
{
    if (!panel_gamma_supported()) return;
    if (off < -GAMMA_MAX) off = -GAMMA_MAX;
    if (off > GAMMA_MAX) off = GAMMA_MAX;
    unsigned char s[24] = {
        2, 0xff, 0x30, 2, 0xff, 0x52, 2, 0xff, 0x02,
        2, 0xb7, (unsigned char)(0x42 + off),
        2, 0xd7, (unsigned char)(0x40 + off),
        2, 0xff, 0x30, 2, 0xff, 0x52, 2, 0xff, 0x00
    };
    int fd = open(PANEL_CMD_PATH, O_WRONLY);
    if (fd < 0) {
        int rc = system("mount -t debugfs none /sys/kernel/debug >/dev/null 2>&1");
        (void)rc;
        fd = open(PANEL_CMD_PATH, O_WRONLY);
        if (fd < 0) return;
    }
    ssize_t w = write(fd, s, sizeof(s));
    (void)w;
    close(fd);
}
static void save_gamma_config(int off)
{
    if (off < -GAMMA_MAX) off = -GAMMA_MAX;
    if (off > GAMMA_MAX) off = GAMMA_MAX;
    char v[16];
    snprintf(v, sizeof(v), "%d", off);
    config_set_kv("GAMMA_OFFSET", v);
    g_cfg.gamma_offset = off;
}
static void calib_fill(SDL_Renderer *ren, float x, float y, float w, float h,
                       Uint8 r, Uint8 g, Uint8 b)
{
    SDL_SetRenderDrawColor(ren, r, g, b, 255);
    SDL_FRect fr = { x, y, w, h };
    SDL_RenderFillRect(ren, &fr);
}
/* Lee VOLUME_PCT de armiga.cfg. Default: 80%. ALSA no persiste el estado
 * del mixer entre reboots por si solo (siempre vuelve a 100% de fabrica),
 * asi que la fuente de verdad es armiga.cfg, igual que brillo. */
static int read_volume_config(void)
{
    return g_cfg.volume_pct;
}
/* Guarda VOLUME_PCT en armiga.cfg. */
static void save_volume_config(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    char v[16];
    snprintf(v, sizeof(v), "%d", pct);
    config_set_kv("VOLUME_PCT", v);
    g_cfg.volume_pct = pct;
}
/* Ajusta el volumen real via amixer (control DAC, 0-100%). */
static void write_volume_pct(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "amixer -c 0 sset DAC %d%% >/dev/null 2>&1", pct);
    int unused_result = system(cmd);
    (void)unused_result;
}
/* Lee REFRESH_HZ de armiga.cfg. Default: 60. */
static int read_refresh_hz(void)
{
    return g_cfg.refresh_hz ? g_cfg.refresh_hz : 60;
}

/* Guarda REFRESH_HZ en armiga.cfg, preservando otras claves. */
static void save_refresh_hz(int hz)
{
    char val[8];
    snprintf(val, sizeof(val), "%d", hz);
    config_set_kv("REFRESH_HZ", val);
    g_cfg.refresh_hz = hz;
}

/* Guarda SSH_ENABLED en armiga.cfg. */
static void save_ssh_enabled(int enabled)
{
    config_set_kv("SSH_ENABLED", enabled ? "1" : "0");
    g_cfg.ssh_enabled = enabled ? 1 : 0;
}
/* Aplica el estado SSH en caliente, sin reiniciar. */
/* Aplica el modo de pantalla mas cercano a hz y devuelve el aplicado. */
static int apply_refresh_hz(SDL_Window *win, int hz)
{
    SDL_DisplayID disp = SDL_GetDisplayForWindow(win);
    int num_modes = 0, best = -1, best_diff = 0, applied = hz;
    SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(disp, &num_modes);
    for (int i = 0; i < num_modes; i++) {
        int rate = (int)(modes[i]->refresh_rate + 0.5f);
        int diff = rate > hz ? rate - hz : hz - rate;
        if (best < 0 || diff < best_diff) {
            best = i;
            best_diff = diff;
            applied = rate;
        }
    }
    if (best >= 0)
        SDL_SetWindowFullscreenMode(win, modes[best]);
    SDL_free(modes);
    return applied;
}

/* Siguiente frecuencia que ofrece el panel (vuelve a la menor). */
static int next_refresh_hz(SDL_Window *win, int cur)
{
    SDL_DisplayID disp = SDL_GetDisplayForWindow(win);
    int num_modes = 0, next = 0, lowest = 0;
    SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(disp, &num_modes);
    for (int i = 0; i < num_modes; i++) {
        int rate = (int)(modes[i]->refresh_rate + 0.5f);
        if (!lowest || rate < lowest) lowest = rate;
        if (rate > cur && (!next || rate < next)) next = rate;
    }
    SDL_free(modes);
    return next ? next : (lowest ? lowest : cur);
}
static void apply_ssh_enabled(int enabled)
{
    if (enabled)
        system("/etc/init.d/S50dropbear start >/dev/null 2>&1");
    else
        system("/etc/init.d/S50dropbear stop >/dev/null 2>&1");
}
/* Lee BT_ENABLED de armiga.cfg. Default: activado (1). */
static int read_bt_enabled(void)
{
    return g_cfg.bt_enabled;
}
/* Guarda BT_ENABLED en armiga.cfg. */
static void save_bt_enabled(int enabled)
{
    config_set_kv("BT_ENABLED", enabled ? "1" : "0");
    g_cfg.bt_enabled = enabled ? 1 : 0;
}
/* Fija (o revierte a altavoz) el audio_device de RetroArch para que el
 * audio del emulador salga por el Bluetooth conectado. mac==NULL o vacio
 * revierte a salida por defecto (altavoz interno). */
/* Reemplaza (o inserta al final si no existe) la linea que empieza por
 * "key = " en retroarch.cfg, preservando el resto del fichero linea a
 * linea. Evita el fork+exec de /bin/sh + sed que suponia system("sed -i").
 * new_line debe incluir el salto de linea final. */
static void patch_cfg_line(const char *path, const char *key, const char *new_line)
{
    char **lines = NULL;
    int n = 0, cap = 0;
    bool replaced = false;
    size_t key_len = strlen(key);

    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) {
        if (n == cap) {
            cap = cap ? cap * 2 : 512;
            lines = realloc(lines, (size_t)cap * sizeof(char *));
        }
        if (!replaced && strncmp(buf, key, key_len) == 0 &&
            (buf[key_len] == ' ' || buf[key_len] == '=')) {
            lines[n++] = strdup(new_line);
            replaced = true;
        } else {
            lines[n++] = strdup(buf);
        }
    }
    fclose(f);
    if (n == 0) { free(lines); return; }
    if (!replaced) {
        if (n == cap) {
            cap = cap ? cap * 2 : 512;
            lines = realloc(lines, (size_t)cap * sizeof(char *));
        }
        lines[n++] = strdup(new_line);
    }

    char tmp_path[600];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    f = fopen(tmp_path, "w");
    if (f) {
        bool ok = true;
        for (int i = 0; i < n; i++) {
            if (fputs(lines[i], f) == EOF) { ok = false; break; }
        }
        if (fflush(f) != 0) ok = false;
        if (fsync(fileno(f)) != 0) ok = false;
        if (fclose(f) != 0) ok = false;
        if (ok) rename(tmp_path, path); else unlink(tmp_path);
    }
    for (int i = 0; i < n; i++) free(lines[i]);
    free(lines);
}
static void set_retroarch_audio_device(const char *mac)
{
    char line[300];
    if (mac && mac[0]) {
        snprintf(line, sizeof(line),
            "audio_device = \"bluealsa:DEV=%s,PROFILE=a2dp\"\n", mac);
    } else {
        snprintf(line, sizeof(line), "audio_device = \"\"\n");
    }
    patch_cfg_line("/media/amiga_data/retroarch/retroarch.cfg", "audio_device", line);
}
/* El volumen real se controla siempre via ALSA DAC (write_volume_pct),
 * misma capa dentro y fuera de RetroArch. audio_volume de RetroArch se
 * fija fijo en 0dB (neutro) para evitar doble atenuacion: si RetroArch
 * tambien redujera su propia ganancia en proporcion al DAC, la senal
 * quedaria atenuada dos veces (comprobado en hardware: DAC 10% + -20dB
 * de RetroArch = silencio total, mucho mas de lo esperado). */
static void set_retroarch_volume_neutral(void)
{
    /* audio_volume en retroarch.cfg global NO es lo que RetroArch usa en
     * runtime: el core PUAE2021 tiene su propio override de contenido/core
     * (PUAE 2021.cfg) que prevalece siempre sobre el global. Comprobado en
     * hardware: ese override traia audio_volume=-16.0 fijo (~15% visual),
     * ignorando cualquier cambio en el global. Hay que parchear el override
     * directamente, o el volumen del launcher nunca coincidira con el real.
     *
     * Se fija una ganancia constante de +3.52dB (equivalente al 150% que
     * muestra el slider visual de RetroArch: dB = 20*log10(150/100)),
     * en vez de 0.0dB/100%, porque el audio de origen de PUAE es bajo y
     * el DAC de hardware (control real y variable, ajustado en el
     * launcher) no tiene margen suficiente por si solo para un volumen
     * comodo al 100%. Este valor es fijo y NO varia con volume_pct del
     * launcher -- el unico control variable real sigue siendo el DAC. */
    patch_cfg_line("/media/amiga_data/retroarch/config/PUAE 2021/PUAE 2021.cfg",
                    "audio_volume", "audio_volume = \"3.521825\"\n");
    patch_cfg_line("/media/amiga_data/retroarch/retroarch.cfg",
                    "audio_volume", "audio_volume = \"3.521825\"\n");
}
/* Fija video_refresh_rate en retroarch.cfg para que RetroArch (proceso
 * aparte, con su propio SDL/DRM) pida el mismo modo de pantalla que el
 * launcher; si no, RetroArch siempre arranca a 60Hz independientemente
 * de lo elegido en Configuracion. Mismo patron que set_retroarch_audio_device. */
static void set_retroarch_refresh_rate(int hz)
{
    char line[300];
    snprintf(line, sizeof(line), "video_refresh_rate = \"%d.000000\"\n", hz);
    patch_cfg_line("/media/amiga_data/retroarch/retroarch.cfg", "video_refresh_rate", line);
}
static void apply_bt_enabled(int enabled)
{
    /* Nunca bloquear el hilo principal: S21bluetooth puede tardar (sleeps
     * internos, arranque de bluetoothd/bluealsa) y un system() sincrono aqui
     * congela el mando. Se lanza en background, igual que scan/connect. */
    if (enabled)
        system("/etc/init.d/S21bluetooth start >/dev/null 2>&1 &");
    else
        system("/etc/init.d/S21bluetooth stop >/dev/null 2>&1 &");
}
static int read_wifi_enabled(void)
{
    return g_cfg.wifi_enabled;
}
/* Guarda WIFI_ENABLED en armiga.cfg. */
static void save_wifi_enabled(int enabled)
{
    config_set_kv("WIFI_ENABLED", enabled ? "1" : "0");
    g_cfg.wifi_enabled = enabled ? 1 : 0;
}
static int read_theme_index(void)
{
    return g_cfg.theme_index;
}
static void save_theme_index(int idx)
{
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", idx);
    config_set_kv("THEME_INDEX", buf);
    if (idx < 0 || idx >= THEME_COUNT) idx = 0;
    g_cfg.theme_index = idx;
}
static void apply_wifi_enabled(int enabled)
{
    /* Igual que apply_bt_enabled: S41wifi puede tardar (espera de interface,
     * wpa_supplicant, DHCP) y un system() sincrono aqui congela el mando. */
    if (enabled)
        system("/etc/init.d/S41wifi start >/dev/null 2>&1 &");
    else
        system("/etc/init.d/S41wifi stop >/dev/null 2>&1 &");
}
/* Lee el MAC/nombre conectado desde el fichero que arma armiga-bt-scan en
 * background (formato "MAC|Nombre"). NUNCA lanza un subproceso propio aqui:
 * un popen() sincrono a bluetoothctl desde el hilo principal se ha
 * confirmado que puede colgarse (contencion con la sesion de escaneo en
 * paralelo) y congela el mando por completo. Solo lectura de fichero. */
static void read_bt_connected(char *mac_out, size_t mac_sz, char *name_out, size_t name_sz)
{
    if (mac_sz > 0) mac_out[0] = 0;
    if (name_out && name_sz > 0) name_out[0] = 0;
    FILE *f = fopen("/tmp/armiga-bt-connected.txt", "r");
    if (!f) return;
    char line[160];
    if (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *sep = strchr(line, '|');
        if (sep) {
            *sep = 0;
            snprintf(mac_out, mac_sz, "%s", line);
            if (name_out && name_sz > 0) snprintf(name_out, name_sz, "%s", sep + 1);
        }
    }
    fclose(f);
}
static void save_perf_profile(int profile)
{
    char v[16];
    snprintf(v, sizeof(v), "%d", profile);
    config_set_kv("PERF_PROFILE", v);
    g_cfg.perf_profile = profile;
}
/* Aplica el perfil en caliente: CPU governor + GPU devfreq governor. */
static void apply_perf_profile(int profile)
{
    const char *gpu_gov_path = "/sys/class/devfreq/1800000.gpu/governor";
    const char *boost_path = "/sys/devices/system/cpu/cpufreq/boost";
    if (profile == 0) {
        set_cpu_governor("performance");
        write_sysfs_str(gpu_gov_path, "performance");
        /* CPU Boost: desbloquea el OPP de 1512MHz (por encima del maximo
         * normal de 1416MHz) solo en Maximum Performance. Volatil (se
         * pierde al reiniciar), por eso se reaplica aqui en caliente cada
         * vez que se selecciona el perfil, igual que el governor. */
        write_sysfs_str(boost_path, "1");
    } else if (profile == 2) {
        set_cpu_governor("powersave");
        write_sysfs_str(gpu_gov_path, "powersave");
        write_sysfs_str(boost_path, "0");
    } else {
        set_cpu_governor("schedutil");
        write_sysfs_str(gpu_gov_path, "performance");
        write_sysfs_str(boost_path, "0");
    }
}

/* Lee SAMBA_ENABLED de armiga.cfg. Default: activado (1). */
static int read_samba_enabled(void)
{
    return g_cfg.samba_enabled;
}

/* Guarda SAMBA_ENABLED en armiga.cfg. */
static void save_samba_enabled(int enabled)
{
    config_set_kv("SAMBA_ENABLED", enabled ? "1" : "0");
    g_cfg.samba_enabled = enabled ? 1 : 0;
}

/* Aplica el estado Samba en caliente, sin reiniciar. */
static void apply_samba_enabled(int enabled)
{
    if (enabled)
        system("/etc/init.d/S52samba start >/dev/null 2>&1");
    else
        system("/etc/init.d/S52samba stop >/dev/null 2>&1");
}
#define LED_CONF_PATH "/media/amiga_data/led.conf"
static void read_led_conf(int *r_right, int *g_right, int *b_right,
                           int *r_left, int *g_left, int *b_left,
                           int *brightness)
{
    *r_right = 0; *g_right = 0; *b_right = 0;
    *r_left = 0; *g_left = 0; *b_left = 0;
    *brightness = 128;
    FILE *f = fopen(LED_CONF_PATH, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "R_RIGHT=", 8)) *r_right = atoi(line + 8);
        else if (!strncmp(line, "G_RIGHT=", 8)) *g_right = atoi(line + 8);
        else if (!strncmp(line, "B_RIGHT=", 8)) *b_right = atoi(line + 8);
        else if (!strncmp(line, "R_LEFT=", 7)) *r_left = atoi(line + 7);
        else if (!strncmp(line, "G_LEFT=", 7)) *g_left = atoi(line + 7);
        else if (!strncmp(line, "B_LEFT=", 7)) *b_left = atoi(line + 7);
        else if (!strncmp(line, "BRIGHTNESS=", 11)) *brightness = atoi(line + 11);
    }
    fclose(f);
}
static bool save_led_conf(int r_right, int g_right, int b_right,
                           int r_left, int g_left, int b_left,
                           int brightness)
{
    FILE *f = fopen(LED_CONF_PATH, "w");
    if (!f) return false;
    fprintf(f, "R_RIGHT=%d\nG_RIGHT=%d\nB_RIGHT=%d\n"
               "R_LEFT=%d\nG_LEFT=%d\nB_LEFT=%d\n"
               "BRIGHTNESS=%d\n",
               r_right, g_right, b_right, r_left, g_left, b_left, brightness);
    fclose(f);
    return true;
}
#define LED_SERIAL_DEV "/dev/ttyS2"
#define LED_LEDS_PER_STICK 8
/* Pauta 3: fd de LED_SERIAL_DEV cacheado en vez de abrir/cerrar en cada
 * llamada (hasta 16/s durante repeat-hold en LED_CONFIG). O_CLOEXEC evita
 * que el fd se filtre a execl(retroarch/shell/btop). */
static int s_led_fd = -1;
static int get_led_fd(void)
{
    if (s_led_fd >= 0) return s_led_fd;
    int fd = open(LED_SERIAL_DEV, O_WRONLY | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct termios tio;
    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        cfsetispeed(&tio, B115200);
        cfsetospeed(&tio, B115200);
        tcsetattr(fd, TCSANOW, &tio);
    }
    s_led_fd = fd;
    return fd;
}
static void send_led_payload(int brightness,
                              int r_right, int g_right, int b_right,
                              int r_left, int g_left, int b_left)
{
    write_sysfs_str("/sys/class/leds/rgb:kbd_backlight/brightness", "1");

    int fd = get_led_fd();
    if (fd < 0) return;

    unsigned char payload[2 + LED_LEDS_PER_STICK * 3 * 2 + 1];
    int idx = 0;
    unsigned int sum = 0;

    payload[idx] = 1; sum += payload[idx]; idx++;
    payload[idx] = (unsigned char)brightness; sum += payload[idx]; idx++;

    for (int i = 0; i < LED_LEDS_PER_STICK; i++) {
        payload[idx] = (unsigned char)r_right; sum += payload[idx]; idx++;
        payload[idx] = (unsigned char)g_right; sum += payload[idx]; idx++;
        payload[idx] = (unsigned char)b_right; sum += payload[idx]; idx++;
    }
    for (int i = 0; i < LED_LEDS_PER_STICK; i++) {
        payload[idx] = (unsigned char)r_left; sum += payload[idx]; idx++;
        payload[idx] = (unsigned char)g_left; sum += payload[idx]; idx++;
        payload[idx] = (unsigned char)b_left; sum += payload[idx]; idx++;
    }
    payload[idx] = (unsigned char)(sum & 0xFF); idx++;

    write(fd, payload, idx);
}
static void factory_reset(void)
{
    system("rm -f /media/amiga_data/armiga.cfg "
           "/media/amiga_data/wifi.conf "
           "/media/amiga_data/test_wifi.conf "
           "/media/amiga_data/wifi_debug.log "
           "/media/amiga_data/retroarch/retroarch.cfg "
           "/media/amiga_data/led.conf");
    system("rm -rf /media/amiga_data/retroarch/config "
           "/media/amiga_data/.cache "
           "/media/amiga_data/.config "
           "/media/amiga_data/.local");
}
#define BACKUP_DIR "/media/amiga_data/backups"
#define BACKUP_MAX 3
/* PID del hijo tar en curso (backup async), -1 si no hay ninguno. */
static pid_t s_backup_pid = -1;
/* Lanza la creacion del backup en background via fork+execvp (sin shell,
 * coherente con B01). Escribe el nombre de fichero generado en out_name. */
static void start_backup_async(char *out_name, size_t out_name_sz)
{
    system("mkdir -p " BACKUP_DIR);
    char ts[32];
    time_t now = time(NULL);
    struct tm *tm_now = localtime(&now);
    strftime(ts, sizeof(ts), "%d%m%Y_%H%M%S", tm_now);
    char backup_path[256];
    snprintf(backup_path, sizeof(backup_path), BACKUP_DIR "/backup_%s.tar.gz", ts);
    if (out_name && out_name_sz > 0)
        snprintf(out_name, out_name_sz, "backup_%s.tar.gz", ts);

    s_backup_pid = -1;
    pid_t pid = fork();
    if (pid < 0) return; /* fork fallo, poll_backup_progress lo detectara como error */
    if (pid == 0) {
        chdir("/media/amiga_data");
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, STDERR_FILENO); close(fd); }
        {
            char cmd[512];
            char extra[256] = "";
            struct stat st;
            if (stat("/media/amiga_data/led.conf", &st) == 0)
                strcat(extra, " led.conf");
            if (stat("/media/amiga_data/shaders", &st) == 0)
                strcat(extra, " shaders");
            if (stat("/media/amiga_data/kickstarts", &st) == 0)
                strcat(extra, " kickstarts");
            snprintf(cmd, sizeof(cmd),
                "tar -caf '%s' armiga.cfg wifi.conf "
                "retroarch/retroarch.cfg retroarch/config "
                "retroarch/saves retroarch/states "
                "retroarch/playlists retroarch/thumbnails%s",
                backup_path, extra);
            execlp("sh", "sh", "-c", cmd, (char *)NULL);
        }
        _exit(127); /* solo si execlp falla */
    }
    s_backup_pid = pid;
}
/* Rota backups antiguos, mantiene solo BACKUP_MAX. Llamar tras confirmar
 * que el tar en background termino con exito. */
static void rotate_backups(void)
{
    char rot_cmd[160];
    snprintf(rot_cmd, sizeof(rot_cmd),
        "cd " BACKUP_DIR " && ls -t backup_*.tar.gz 2>/dev/null | "
        "tail -n +%d | xargs -r rm -f", BACKUP_MAX + 1);
    system(rot_cmd);
}
/* Sondea el estado del backup en curso. Devuelve: 0=en curso, 1=completado
 * con exito (ya rotado), -1=error. */
static int poll_backup_progress(void)
{
    if (s_backup_pid <= 0) return -1;
    int status = 0;
    pid_t r = waitpid(s_backup_pid, &status, WNOHANG);
    if (r == 0) return 0; /* sigue en curso */
    s_backup_pid = -1;
    if (r > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        rotate_backups();
        return 1;
    }
    return -1;
}
typedef struct { char name[64]; time_t mtime; } BackupEntry;
static int backup_entry_cmp_desc(const void *a, const void *b)
{
    const BackupEntry *ea = (const BackupEntry *)a, *eb = (const BackupEntry *)b;
    if (eb->mtime > ea->mtime) return 1;
    if (eb->mtime < ea->mtime) return -1;
    return 0;
}
/* Reemplaza popen("ls -t ...") por opendir/readdir + stat, evitando el
 * fork()+shell+ls por cada listado. Preserva el mismo orden (mas reciente
 * primero) via qsort por mtime real, ya que readdir() no garantiza orden. */
static int list_backups(char names[][64], int max_names)
{
    DIR *dir = opendir(BACKUP_DIR);
    if (!dir) return 0;
    BackupEntry entries[64];
    int n = 0;
    struct dirent *ent;
    while (n < 64 && (ent = readdir(dir)) != NULL) {
        size_t len = strlen(ent->d_name);
        if (len < 12) continue; /* "backup_X.tar.gz" minimo */
        if (strncmp(ent->d_name, "backup_", 7) != 0) continue;
        if (strcmp(ent->d_name + len - 7, ".tar.gz") != 0) continue;
        char path[288];
        snprintf(path, sizeof(path), BACKUP_DIR "/%s", ent->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        safe_copy(entries[n].name, ent->d_name, sizeof(entries[n].name));
        entries[n].mtime = st.st_mtime;
        n++;
    }
    closedir(dir);
    qsort(entries, n, sizeof(BackupEntry), backup_entry_cmp_desc);
    int out_n = (n < max_names) ? n : max_names;
    for (int i = 0; i < out_n; i++) {
        safe_copy(names[i], entries[i].name, 64);
    }
    return out_n;
}
/* Borra un backup por nombre (sin system(), sin riesgo de inyeccion). */
static void delete_backup(const char *filename)
{
    char path[288];
    snprintf(path, sizeof(path), BACKUP_DIR "/%s", filename);
    unlink(path);
}
#define RETROARCH_HISTORY_PATH "/media/amiga_data/retroarch/config/playlists/builtin/content_history.lpl"
/* Extrae un campo de string JSON de una linea tipo "  "clave": "valor",
 * (comillas simples, sin escapes complejos, formato fijo que escribe
 * RetroArch). Devuelve true si encontro el campo en la linea dada. */
static bool json_line_extract(const char *line, const char *key, char *out, size_t out_sz)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const char *p = strstr(line, pattern);
    if (!p) return false;
    const char *start = strchr(p + strlen(pattern), '"');
    if (!start) return false;
    start++;
    const char *end = strchr(start, '"');
    if (!end) return false;
    size_t len = (size_t)(end - start);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, start, len);
    out[len] = '\0';
    return true;
}
/* Lee la primera entrada (mas reciente) de content_history.lpl. RetroArch
 * antepone cada partida nueva al inicio de la lista (verificado
 * empiricamente: jugar un titulo distinto lo mueve al primer "items[0]").
 * Devuelve true si encontro una entrada valida y el fichero de ROM sigue
 * existiendo en disco (evita apuntar a un juego borrado/SD cambiada). */
/* Medidas de TINTA (no de avance) para centrar texto en un badge:
 * lead = bearing izq. del 1er glifo, ink_w = ancho visible real,
 * top_off = distancia del top de linea al top de una mayuscula, cap_h = altura. */
static void badge_ink(TTF_Font *f, const char *s, int *lead, int *ink_w,
                      int *top_off, int *cap_h)
{
    int w = 0, h = 0, d = 0, minx = 0, maxx = 0, adv = 0, miny = 0, maxy = 0;
    TTF_GetStringSize(f, s, 0, &w, &h);
    *lead = 0;
    *ink_w = w;
    size_t n = strlen(s);
    if (n > 0) {
        TTF_GetGlyphMetrics(f, (Uint32)(unsigned char)s[0], &minx, &d, &d, &d, &d);
        TTF_GetGlyphMetrics(f, (Uint32)(unsigned char)s[n - 1], &d, &maxx, &d, &d, &adv);
        *lead = minx;
        *ink_w = w - minx - (adv - maxx);
        if (*ink_w < 1) *ink_w = w;
    }
    /* Medida exacta: renderizar y escanear alpha (solo horizontal) */
    {
        SDL_Color white = {255, 255, 255, 255};
        SDL_Surface *sf = TTF_RenderText_Blended(f, s, 0, white);
        if (sf) {
            int x0 = sf->w, x1 = -1;
            for (int yy = 0; yy < sf->h; yy++) {
                for (int xx = 0; xx < sf->w; xx++) {
                    Uint8 r8, g8, b8, a8;
                    if (SDL_ReadSurfacePixel(sf, xx, yy, &r8, &g8, &b8, &a8) && a8 >= 96) {
                        if (xx < x0) x0 = xx;
                        if (xx > x1) x1 = xx;
                    }
                }
            }
            if (x1 >= x0) { *lead = x0; *ink_w = x1 - x0 + 1; }
            SDL_DestroySurface(sf);
        }
    }
    TTF_GetGlyphMetrics(f, 'H', &d, &d, &miny, &maxy, &d);
    *cap_h = maxy - miny;
    *top_off = TTF_GetFontAscent(f) - maxy;
}

#define PLAYTIME_PATH "/media/amiga_data/playtime.log"

/* Formato: "<segundos>\t<clave>\n". Clave = CRC32 de la ROM (8 hex) si es del
 * catalogo; si no, la ruta. Las lineas antiguas con ruta tambien se aceptan y
 * se fusionan en la clave nueva al acreditar tiempo. */
static bool cat_crc32_file(const char *path, unsigned *out);
static void cat_crc_init(void);

static void playtime_key(const char *rom_path, unsigned crc, char *key, size_t sz)
{
    if (crc == 0 && strncmp(rom_path, "/media/amiga_data/roms/whdload/", 31) == 0) {
        cat_crc_init();
        if (!cat_crc32_file(rom_path, &crc)) crc = 0;
    }
    if (crc) snprintf(key, sz, "%08x", crc);
    else snprintf(key, sz, "%s", rom_path);
}

static unsigned long playtime_get(const char *rom_path, unsigned crc)
{
    char key[400];
    playtime_key(rom_path, crc, key, sizeof(key));
    FILE *f = fopen(PLAYTIME_PATH, "r");
    if (!f) return 0;
    char line[600];
    unsigned long r = 0;
    while (fgets(line, sizeof(line), f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        char *p = tab + 1;
        p[strcspn(p, "\r\n")] = '\0';
        if (strcmp(p, key) == 0 || strcmp(p, rom_path) == 0)
            r += strtoul(line, NULL, 10);
    }
    fclose(f);
    return r;
}

static void playtime_add(const char *rom_path, unsigned crc, unsigned long secs)
{
    if (!rom_path[0] || secs == 0) return;
    char key[400];
    playtime_key(rom_path, crc, key, sizeof(key));
    const char *tmp = PLAYTIME_PATH ".tmp";
    FILE *out = fopen(tmp, "w");
    if (!out) return;
    FILE *in = fopen(PLAYTIME_PATH, "r");
    unsigned long total = secs;
    char line[600];
    if (in) {
        while (fgets(line, sizeof(line), in)) {
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = '\0';
            char *p = tab + 1;
            p[strcspn(p, "\r\n")] = '\0';
            if (strcmp(p, key) == 0 || strcmp(p, rom_path) == 0)
                total += strtoul(line, NULL, 10);
            else
                fprintf(out, "%s\t%s\n", line, p);
        }
        fclose(in);
    }
    fprintf(out, "%lu\t%s\n", total, key);
    fflush(out);
    fsync(fileno(out));
    fclose(out);
    rename(tmp, PLAYTIME_PATH);
}

/* ===== Catalogo nativo (fase 1): identidad por CRC32 ===== */
#define CATALOG_WHD_DIR "/media/amiga_data/roms/whdload"
#define CATALOG_CACHE   "/media/amiga_data/catalog_cache.tsv"
#define GAMES_IDX_PATH  "/usr/share/armiga/games.idx"
#define GF_AGA 1
#define GF_CD32 2
#define GF_NTSC 4
#define GF_CDTV 8
#define GF_LIBRETRO 16
#define GF_BETA 32

typedef struct {
    char title[112];
    char path[300];
    char ver[9];
    char lang[3];
    unsigned short flags;
    bool identified;
    unsigned crc;
    unsigned box_off, snap_off; /* offsets en la tabla de strings, 0xFFFFFFFF = sin imagen */
    long size;
} CatGame;

typedef struct { long mtime; long size; unsigned crc; char name[192]; } CatCE;

static CatGame *g_games = NULL;
static int g_games_n = 0;
static unsigned char *g_idx = NULL;
static size_t g_idx_size = 0;
static unsigned g_idx_count = 0, g_idx_rec_off = 0, g_idx_str_off = 0;
static unsigned cat_crc_table[256];
static pid_t s_catalog_pid = -1;

static void cat_crc_init(void)
{
    for (unsigned i = 0; i < 256; i++) {
        unsigned c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        cat_crc_table[i] = c;
    }
}

static bool cat_crc32_file(const char *path, unsigned *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    unsigned char buf[65536];
    unsigned c = 0xFFFFFFFFu;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        for (size_t i = 0; i < n; i++)
            c = cat_crc_table[(c ^ buf[i]) & 0xFF] ^ (c >> 8);
    bool ok = !ferror(f);
    fclose(f);
    *out = c ^ 0xFFFFFFFFu;
    return ok;
}

#define COVER_DIR   "/media/amiga_data/covers"
#define COVER_STAMP COVER_DIR "/.idx_stamp"

/* Vacia la cache de caratulas (*.png / *.none) si el games.idx cargado no es
 * el que la genero. Sello = CRC32 del contenido del indice (no su mtime). */
static void covers_sync_with_index(const unsigned char *b, size_t sz)
{
    cat_crc_init();
    unsigned crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < sz; i++)
        crc = cat_crc_table[(crc ^ b[i]) & 0xFF] ^ (crc >> 8);
    crc ^= 0xFFFFFFFFu;

    mkdir(COVER_DIR, 0755);
    mkdir(COVER_DIR "/custom", 0755);
    unsigned old = 0;
    bool have = false;
    FILE *sf = fopen(COVER_STAMP, "r");
    if (sf) {
        have = (fscanf(sf, "%x", &old) == 1);
        fclose(sf);
    }
    if (have && old == crc) return;

    DIR *d = opendir(COVER_DIR);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const char *n = e->d_name;
            size_t l = strlen(n);
            const char *ext = (l == 12) ? n + 8 : (l == 13) ? n + 8 : NULL;
            if (!ext || (strcmp(ext, ".png") != 0 && strcmp(ext, ".none") != 0)) continue;
            bool hex = true;
            for (int k = 0; k < 8; k++) if (!isxdigit((unsigned char)n[k])) hex = false;
            if (!hex) continue;
            char full[96];
            snprintf(full, sizeof(full), COVER_DIR "/%s", n);
            unlink(full);
        }
        closedir(d);
    }
    char tmp[96];
    snprintf(tmp, sizeof(tmp), COVER_STAMP ".tmp");
    FILE *wf = fopen(tmp, "w");
    if (wf) {
        fprintf(wf, "%08x\n", crc);
        fflush(wf);
        fsync(fileno(wf));
        fclose(wf);
        rename(tmp, COVER_STAMP);
    }
}

static bool games_idx_load(void)
{
    if (g_idx) return true;
    FILE *f = fopen(GAMES_IDX_PATH, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 20) { fclose(f); return false; }
    unsigned char *b = malloc((size_t)sz);
    if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return false; }
    fclose(f);
    unsigned ver, cnt, ro, so;
    memcpy(&ver, b + 4, 4); memcpy(&cnt, b + 8, 4);
    memcpy(&ro, b + 12, 4); memcpy(&so, b + 16, 4);
    if (memcmp(b, "AGDB", 4) != 0 || ver != 2 ||
        (size_t)ro + 32u * (size_t)cnt > (size_t)sz || (size_t)so > (size_t)sz) {
        free(b);
        return false;
    }
    g_idx = b; g_idx_size = (size_t)sz;
    g_idx_count = cnt; g_idx_rec_off = ro; g_idx_str_off = so;
    covers_sync_with_index(b, (size_t)sz);
    return true;
}

static const unsigned char *games_idx_find(unsigned crc)
{
    unsigned lo = 0, hi = g_idx_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2, k;
        memcpy(&k, g_idx + g_idx_rec_off + 32u * mid, 4);
        if (k == crc) return g_idx + g_idx_rec_off + 32u * mid;
        if (k < crc) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static bool cat_name_is_pkg(const char *n)
{
    size_t l = strlen(n);
    if (l < 5) return false;
    const char *e = n + l - 4;
    char a = (char)tolower((unsigned char)e[1]);
    char b = (char)tolower((unsigned char)e[2]);
    char c = (char)tolower((unsigned char)e[3]);
    return e[0] == '.' && a == 'l' && ((b == 'h' && c == 'a') || (b == 'z' && c == 'x'));
}

/* Hijo: recorre whdload/, reutiliza CRC de la cache si nombre+tamano+mtime
 * coinciden, calcula solo los nuevos y reescribe la cache de forma atomica. */
static void catalog_scan_child(void)
{
    cat_crc_init();
    CatCE *old = NULL;
    int old_n = 0, old_cap = 0;
    FILE *cf = fopen(CATALOG_CACHE, "r");
    if (cf) {
        char line[400];
        while (fgets(line, sizeof(line), cf)) {
            line[strcspn(line, "\r\n")] = '\0';
            char *t1 = strchr(line, '\t'); if (!t1) continue; *t1++ = '\0';
            char *t2 = strchr(t1, '\t');   if (!t2) continue; *t2++ = '\0';
            char *t3 = strchr(t2, '\t');   if (!t3) continue; *t3++ = '\0';
            if (old_n == old_cap) {
                int nc = old_cap ? old_cap * 2 : 128;
                CatCE *tmp = realloc(old, (size_t)nc * sizeof(CatCE));
                if (!tmp) break;
                old = tmp; old_cap = nc;
            }
            old[old_n].mtime = atol(line);
            old[old_n].size = atol(t1);
            old[old_n].crc = (unsigned)strtoul(t2, NULL, 16);
            safe_copy(old[old_n].name, t3, sizeof(old[old_n].name));
            old_n++;
        }
        fclose(cf);
    }
    DIR *d = opendir(CATALOG_WHD_DIR);
    if (!d) { free(old); return; }
    const char *tmpname = CATALOG_CACHE ".tmp";
    FILE *out = fopen(tmpname, "w");
    if (!out) { closedir(d); free(old); return; }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!cat_name_is_pkg(de->d_name)) continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", CATALOG_WHD_DIR, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        unsigned crc = 0;
        bool have = false;
        for (int i = 0; i < old_n; i++)
            if (old[i].mtime == (long)st.st_mtime && old[i].size == (long)st.st_size &&
                strcmp(old[i].name, de->d_name) == 0) { crc = old[i].crc; have = true; break; }
        if (!have && !cat_crc32_file(full, &crc)) continue;
        fprintf(out, "%ld\t%ld\t%08x\t%s\n", (long)st.st_mtime, (long)st.st_size, crc, de->d_name);
    }
    closedir(d);
    fflush(out);
    fsync(fileno(out));
    fclose(out);
    rename(tmpname, CATALOG_CACHE);
    free(old);
}

static void catalog_scan_start(void)
{
    if (s_catalog_pid > 0) return;
    pid_t p = fork();
    if (p == 0) {
        int rn = nice(10);
        (void)rn;
        catalog_scan_child();
        _exit(0);
    }
    s_catalog_pid = p;
}

/* true una sola vez, cuando el hijo ha terminado (y queda reapeado) */
static bool catalog_scan_poll(void)
{
    if (s_catalog_pid <= 0) return false;
    int st;
    pid_t r = waitpid(s_catalog_pid, &st, WNOHANG);
    if (r == 0) return false;
    s_catalog_pid = -1;
    return true;
}

/* Letra de agrupacion de un titulo; digitos y simbolos forman el bloque '#' */
static int cat_bucket(const CatGame *g)
{
    unsigned char c = (unsigned char)g->title[0];
    return isalpha(c) ? toupper(c) : '#';
}

/* dir > 0: inicio de la letra siguiente. dir < 0: inicio de la letra actual
 * y, si ya se esta en el, inicio de la anterior. */
static int cat_letter_jump(const CatGame *g, int n, int sel, int dir)
{
    if (n <= 0 || sel < 0 || sel >= n) return sel;
    int cur = cat_bucket(&g[sel]);
    if (dir > 0) {
        for (int i = sel + 1; i < n; i++)
            if (cat_bucket(&g[i]) != cur) return i;
        return sel;
    }
    int i = sel;
    while (i > 0 && cat_bucket(&g[i - 1]) == cur) i--;
    if (i < sel || i == 0) return i;
    int prev = cat_bucket(&g[i - 1]);
    while (i > 0 && cat_bucket(&g[i - 1]) == prev) i--;
    return i;
}

static int cat_game_cmp(const void *a, const void *b)
{
    const CatGame *x = a, *y = b;
    const unsigned char *p = (const unsigned char *)x->title;
    const unsigned char *q = (const unsigned char *)y->title;
    while (*p && *q) {
        int d = tolower(*p) - tolower(*q);
        if (d) return d;
        p++; q++;
    }
    int d = tolower(*p) - tolower(*q);
    if (d) return d;
    return strcmp(x->path, y->path);
}

/* ===== Metadatos (ano, desarrollador, genero) desde metadata.tsv ===== */
#define METADATA_PATH     "/media/amiga_data/metadata.tsv"
#define METADATA_PATH_IMG "/usr/share/armiga/metadata.tsv"

/* Fila por CRC (tkey vacio) o por titulo normalizado (crc = 0, tkey = clave). */
typedef struct { unsigned crc; unsigned short year; char dev[48]; char genre[48]; char pub[48]; char tkey[61]; } MetaEntry;

static MetaEntry *g_meta = NULL;
static int g_meta_n = 0;

static int meta_cmp(const void *a, const void *b)
{
    const MetaEntry *x = (const MetaEntry *)a, *y = (const MetaEntry *)b;
    int tx = x->tkey[0] != '\0', ty = y->tkey[0] != '\0';
    if (tx != ty) return tx - ty;
    if (!tx) return (x->crc > y->crc) - (x->crc < y->crc);
    return strcmp(x->tkey, y->tkey);
}

static bool meta_junk_token(const char *t)
{
    while (*t == ' ') t++;
    if (!strcasecmp(t, "AGA") || !strcasecmp(t, "OCS") || !strcasecmp(t, "ECS") || !strcasecmp(t, "CD32"))
        return true;
    const char *p = t;
    if (*p == 'v' || *p == 'V') p++;
    if (!isdigit((unsigned char)*p)) return false;
    for (; *p; p++)
        if (!isdigit((unsigned char)*p) && *p != '.') return false;
    return true;
}

/* Clave de titulo: misma normalizacion que armiga-metadata.py (sin parentesis, sin _AGA/_vX.Y,
 * ", The" movido al inicio, solo alfanumericos ASCII en minusculas, sin "the" inicial). */
static void meta_title_key(const char *title, char *out, size_t sz)
{
    char a[256], b[256], c[300];
    size_t w = 0;
    safe_copy(a, title, sizeof(a));
    for (size_t i = 0; a[i];) {
        if (a[i] == '(') {
            const char *e = strchr(a + i, ')');
            if (e) { i = (size_t)(e - a) + 1; b[w++] = ' '; continue; }
        }
        b[w++] = a[i++];
    }
    b[w] = '\0';
    w = 0;
    if (strchr(b, '_')) {
        size_t i = 0;
        int first = 1;
        for (;;) {
            size_t j = i;
            while (b[j] && b[j] != '_') j++;
            char tok[128];
            size_t tl = j - i;
            if (tl >= sizeof(tok)) tl = sizeof(tok) - 1;
            memcpy(tok, b + i, tl);
            tok[tl] = '\0';
            if ((first || !meta_junk_token(tok)) && w + tl + 2 < sizeof(c)) {
                memcpy(c + w, tok, tl);
                w += tl;
                c[w++] = ' ';
            }
            first = 0;
            if (!b[j]) break;
            i = j + 1;
        }
        c[w] = '\0';
    } else {
        safe_copy(c, b, sizeof(c));
    }
    char *s = c;
    while (*s == ' ') s++;
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == ' ') s[--n] = '\0';
    const char *art = "";
    if (n > 5 && !strcmp(s + n - 5, ", The")) { s[n - 5] = '\0'; art = "the "; }
    else if (n > 4 && !strcmp(s + n - 4, ", An")) { s[n - 4] = '\0'; art = "an "; }
    else if (n > 3 && !strcmp(s + n - 3, ", A")) { s[n - 3] = '\0'; art = "a "; }
    char full[340];
    snprintf(full, sizeof(full), "%s%s", art, s);
    const char *p = full;
    while (*p == ' ') p++;
    if (!strncasecmp(p, "the", 3) && (p[3] == ' ' || p[3] == '\t')) p += 3;
    size_t o = 0;
    for (; *p && o + 4 < sz && o < 60; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch == '&') { memcpy(out + o, "and", 3); o += 3; }
        else if (ch < 128 && isalnum(ch)) out[o++] = (char)tolower(ch);
    }
    out[o] = '\0';
}

/* Formato: "<crc 8 hex | t:clave>\t<ano>\t<desarrollador>\t<genero>\t<publisher>\t<fichero>".
 * Sin la columna de publisher (formato antiguo: el 5.o campo es el fichero) no se muestra publisher.
 * Las lineas "f:..." se ignoran. */
static void metadata_load(void)
{
    free(g_meta);
    g_meta = NULL;
    g_meta_n = 0;
    FILE *f = fopen(METADATA_PATH, "r");
    if (!f) f = fopen(METADATA_PATH_IMG, "r");
    if (!f) return;
    int cap = 256;
    g_meta = malloc((size_t)cap * sizeof(MetaEntry));
    if (!g_meta) { fclose(f); return; }
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *fld[4];
        char *p = line;
        char *rest = NULL, *pub = NULL;
        int k;
        for (k = 0; k < 4; k++) {
            fld[k] = p;
            char *t = strchr(p, '\t');
            if (!t) { k++; break; }
            *t = '\0';
            p = t + 1;
            if (k == 3) rest = p;
        }
        if (k < 4) continue;
        if (rest) {
            char *t = strchr(rest, '\t');
            if (t) { *t = '\0'; pub = rest; }
        }
        bool is_title = fld[0][0] == 't' && fld[0][1] == ':' && fld[0][2] != '\0';
        if (!is_title && (strlen(fld[0]) != 8 || strspn(fld[0], "0123456789abcdefABCDEF") != 8)) continue;
        if (g_meta_n == cap) {
            MetaEntry *tmp = realloc(g_meta, (size_t)cap * 2 * sizeof(MetaEntry));
            if (!tmp) break;
            g_meta = tmp;
            cap *= 2;
        }
        MetaEntry *m = &g_meta[g_meta_n];
        memset(m, 0, sizeof(*m));
        if (is_title) safe_copy(m->tkey, fld[0] + 2, sizeof(m->tkey));
        else m->crc = (unsigned)strtoul(fld[0], NULL, 16);
        m->year = (unsigned short)atoi(fld[1]);
        safe_copy(m->dev, fld[2], sizeof(m->dev));
        safe_copy(m->genre, fld[3], sizeof(m->genre));
        if (pub) safe_copy(m->pub, pub, sizeof(m->pub));
        g_meta_n++;
    }
    fclose(f);
    if (g_meta_n > 1) qsort(g_meta, (size_t)g_meta_n, sizeof(MetaEntry), meta_cmp);
}

static const MetaEntry *metadata_find(unsigned crc)
{
    if (!g_meta || g_meta_n <= 0) return NULL;
    MetaEntry key;
    memset(&key, 0, sizeof(key));
    key.crc = crc;
    return (const MetaEntry *)bsearch(&key, g_meta, (size_t)g_meta_n, sizeof(MetaEntry), meta_cmp);
}

static const MetaEntry *metadata_find_title(const char *tkey)
{
    if (!g_meta || g_meta_n <= 0 || !tkey[0]) return NULL;
    MetaEntry key;
    memset(&key, 0, sizeof(key));
    safe_copy(key.tkey, tkey, sizeof(key.tkey));
    return (const MetaEntry *)bsearch(&key, g_meta, (size_t)g_meta_n, sizeof(MetaEntry), meta_cmp);
}

/* Primero por CRC; si no esta, por titulo normalizado. */
static const MetaEntry *metadata_lookup(unsigned crc, const char *title)
{
    const MetaEntry *m = crc ? metadata_find(crc) : NULL;
    if (m) return m;
    char tk[64];
    meta_title_key(title, tk, sizeof(tk));
    return metadata_find_title(tk);
}

static void meta_chip_add(char (*chip)[64], int *n, int max, const char *s, size_t len)
{
    if (*n >= max || len == 0) return;
    if (len > 63) {
        len = 63;
        while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) len--;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        chip[*n][i] = (c < 128) ? (char)tolower(c) : (char)c;
    }
    chip[*n][len] = '\0';
    (*n)++;
}

static bool meta_same(const char *a, size_t la, const char *b, size_t lb)
{
    char x[64], y[64];
    size_t i = 0, j = 0;
    for (size_t k = 0; k < la && i < sizeof(x) - 1; k++)
        if (isalnum((unsigned char)a[k])) x[i++] = (char)tolower((unsigned char)a[k]);
    for (size_t k = 0; k < lb && j < sizeof(y) - 1; k++)
        if (isalnum((unsigned char)b[k])) y[j++] = (char)tolower((unsigned char)b[k]);
    return i > 0 && i == j && memcmp(x, y, i) == 0;
}

/* Ano, hasta 2 desarrolladores, publisher (con (c) delante, si no coincide con un desarrollador)
 * y hasta 2 generos, como textos cortos para etiquetas. */
static int metadata_chips(const MetaEntry *m, char (*chip)[64], int max)
{
    int n = 0;
    char buf[80];
    if (m->year > 0) {
        snprintf(buf, sizeof(buf), "%d", (int)m->year);
        meta_chip_add(chip, &n, max, buf, strlen(buf));
    }
    {
        const char *p = m->dev;
        int cnt = 0;
        while (*p && cnt < 2) {
            const char *e = strstr(p, ", ");
            size_t len = e ? (size_t)(e - p) : strlen(p);
            meta_chip_add(chip, &n, max, p, len);
            cnt++;
            p = e ? e + 2 : p + len;
        }
    }
    if (m->pub[0]) {
        bool dup = false;
        for (const char *q = m->dev; *q;) {
            const char *e = strstr(q, ", ");
            size_t len = e ? (size_t)(e - q) : strlen(q);
            if (meta_same(q, len, m->pub, strlen(m->pub))) { dup = true; break; }
            q = e ? e + 2 : q + len;
        }
        if (!dup) {
            snprintf(buf, sizeof(buf), "%s", m->pub);
            meta_chip_add(chip, &n, max, buf, strlen(buf));
        }
    }
    {
        const char *p = m->genre;
        int cnt = 0;
        while (*p && cnt < 2) {
            const char *e = strstr(p, ", ");
            size_t len = e ? (size_t)(e - p) : strlen(p);
            meta_chip_add(chip, &n, max, p, len);
            cnt++;
            p = e ? e + 2 : p + len;
        }
    }
    return n;
}

static void catalog_load(void)
{
    free(g_games);
    g_games = NULL;
    g_games_n = 0;
    (void)games_idx_load();
    FILE *f = fopen(CATALOG_CACHE, "r");
    if (!f) return;
    int cap = 128;
    g_games = malloc((size_t)cap * sizeof(CatGame));
    if (!g_games) { fclose(f); return; }
    char line[400];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *t1 = strchr(line, '\t'); if (!t1) continue; *t1++ = '\0';
        char *t2 = strchr(t1, '\t');   if (!t2) continue; *t2++ = '\0';
        char *t3 = strchr(t2, '\t');   if (!t3) continue; *t3++ = '\0';
        unsigned crc = (unsigned)strtoul(t2, NULL, 16);
        if (g_games_n == cap) {
            CatGame *tmp = realloc(g_games, (size_t)cap * 2 * sizeof(CatGame));
            if (!tmp) break;
            g_games = tmp;
            cap *= 2;
        }
        CatGame *g = &g_games[g_games_n];
        memset(g, 0, sizeof(*g));
        g->crc = crc;
        g->size = atol(t1);
        g->box_off = g->snap_off = 0xFFFFFFFFu;
        snprintf(g->path, sizeof(g->path), "%s/%s", CATALOG_WHD_DIR, t3);
        const unsigned char *rec = g_idx ? games_idx_find(crc) : NULL;
        if (rec) {
            unsigned toff;
            unsigned short fl;
            memcpy(&toff, rec + 4, 4);
            memcpy(&fl, rec + 12, 2);
            if ((size_t)g_idx_str_off + (size_t)toff < g_idx_size) {
                safe_copy(g->title, (const char *)g_idx + g_idx_str_off + toff, sizeof(g->title));
                g->flags = fl;
                g->lang[0] = (char)rec[14];
                g->lang[1] = (char)rec[15];
                g->lang[2] = '\0';
                memcpy(g->ver, rec + 16, 8);
                g->ver[8] = '\0';
                memcpy(&g->box_off, rec + 24, 4);
                memcpy(&g->snap_off, rec + 28, 4);
                g->identified = true;
            }
        }
        if (!g->identified) {
            safe_copy(g->title, t3, sizeof(g->title));
            char *dot = strrchr(g->title, '.');
            if (dot) *dot = '\0';
        }
        g_games_n++;
    }
    fclose(f);
    if (g_games_n > 1) qsort(g_games, (size_t)g_games_n, sizeof(CatGame), cat_game_cmp);
    metadata_load();
}

static void playtime_fmt(unsigned long pt, char *out, size_t sz)
{
    out[0] = '\0';
    if (pt >= 3600)
        snprintf(out, sz, "%luH %02luM %02luS", pt / 3600, (pt % 3600) / 60, pt % 60);
    else if (pt >= 60)
        snprintf(out, sz, "%luM %02luS", pt / 60, pt % 60);
    else if (pt > 0)
        snprintf(out, sz, "%luS", pt);
}

static bool get_last_played_game(char *clean_name_out, size_t name_sz,
                                  char *rom_path_out, size_t path_sz,
                                  char *core_path_out, size_t core_sz)
{
    if (name_sz > 0) clean_name_out[0] = '\0';
    if (path_sz > 0) rom_path_out[0] = '\0';
    if (core_sz > 0) core_path_out[0] = '\0';

    FILE *f = fopen(RETROARCH_HISTORY_PATH, "r");
    if (!f) return false;

    char line[512];
    char raw_path[400] = "", raw_label[256] = "", raw_core[256] = "";
    bool in_first_item = false, got_path = false;
    while (fgets(line, sizeof(line), f)) {
        if (!in_first_item) {
            if (strstr(line, "\"items\":")) continue;
            if (strchr(line, '{')) { in_first_item = true; }
            continue;
        }
        if (json_line_extract(line, "path", raw_path, sizeof(raw_path))) { got_path = true; }
        json_line_extract(line, "label", raw_label, sizeof(raw_label));
        json_line_extract(line, "core_path", raw_core, sizeof(raw_core));
        if (strchr(line, '}')) break; /* fin de la primera entrada */
    }
    fclose(f);

    if (!got_path || raw_path[0] == '\0') return false;
    if (access(raw_path, F_OK) != 0) return false; /* ROM ya no existe: SD cambiada o fichero borrado */

    safe_copy(rom_path_out, raw_path, path_sz);
    safe_copy(core_path_out, raw_core[0] ? raw_core : "/usr/lib/libretro/puae2021_libretro.so", core_sz);

    if (raw_label[0]) {
        safe_copy(clean_name_out, raw_label, name_sz);
    } else {
        const char *base = strrchr(raw_path, '/');
        base = base ? base + 1 : raw_path;
        char clean[256];
        safe_copy(clean, base, sizeof(clean));
        char *dot = strrchr(clean, '.');
        if (dot) *dot = '\0';
        for (char *c = clean; *c; c++) if (*c == '_') *c = ' ';
        safe_copy(clean_name_out, clean, name_sz);
    }
    return true;
}
/* Extrae la carpeta de origen (adf/demoscene/hdf/ipf/whdload) de la ruta
 * de la ultima partida, buscando el segmento justo despues de "/roms/".
 * Devuelve el nombre en MAYUSCULAS listo para el badge, o cadena vacia
 * si no coincide con ninguna de las 5 fuentes conocidas (ROM movida
 * manualmente fuera de la estructura esperada, etc.). */
#define ROM_SOURCE_COUNT 5
static const char *ROM_SOURCE_DIRS[ROM_SOURCE_COUNT] = {
    "adf", "demoscene", "hdf", "ipf", "whdload"
};
static void extract_rom_source_label(const char *rom_path, char *label_out, size_t label_sz)
{
    if (label_sz > 0) label_out[0] = '\0';
    const char *marker = strstr(rom_path, "/roms/");
    if (!marker) return;
    const char *seg_start = marker + strlen("/roms/");
    const char *seg_end = strchr(seg_start, '/');
    if (!seg_end) return;
    size_t seg_len = (size_t)(seg_end - seg_start);
    char seg[32];
    if (seg_len >= sizeof(seg)) return;
    memcpy(seg, seg_start, seg_len);
    seg[seg_len] = '\0';
    for (int i = 0; i < ROM_SOURCE_COUNT; i++) {
        if (!strcmp(seg, ROM_SOURCE_DIRS[i])) {
            for (size_t j = 0; j <= seg_len && j < label_sz; j++)
                label_out[j] = (char)toupper((unsigned char)seg[j]);
            return;
        }
    }
}
/* Cuenta recursivamente los ficheros regulares bajo dir_path (subcarpetas
 * incluidas). Se llama UNA sola vez al arrancar (ver main()), no en cada
 * frame ni en el refresco periodico del menu -- un escaneo recursivo de
 * toda la libreria de ROMs cada segundo seria caro e innecesario, ya que
 * el numero solo cambia si el usuario anade/quita ROMs manualmente (lo
 * que ya requiere reiniciar el launcher para verlas en el catalogo). */
static int count_roms_recursive(const char *dir_path)
{
    DIR *dir = opendir(dir_path);
    if (!dir) return 0;
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char child_path[512];
        snprintf(child_path, sizeof(child_path), "%s/%s", dir_path, ent->d_name);
        struct stat st;
        if (stat(child_path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            count += count_roms_recursive(child_path);
        } else if (S_ISREG(st.st_mode)) {
            count++;
        }
    }
    closedir(dir);
    return count;
}
#define AREXX_SCRIPTS_DIR "/usr/share/armiga/arexx_scripts"
#define AREXX_MAX_SCRIPTS 16
typedef struct {
    char filename[64];
    char desc[2][96]; /* [0]=ES, [1]=EN */
} ArexxScript;
/* Lista los .sh de AREXX_SCRIPTS_DIR (orden alfabetico via ls) y lee la
 * cabecera de cada uno buscando lineas "# DESC_ES:"/"# DESC_EN:" entre las
 * primeras 8 lineas del fichero. Si no encuentra cabecera, usa el nombre
 * de fichero como descripcion en ambos idiomas (fallback). */
static int arexx_filename_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}
/* Reemplaza popen("ls *.sh") por opendir/readdir + qsort alfabetico,
 * evitando el fork()+shell+ls por cada listado. Mismo orden que antes
 * (ls sin flags = alfabetico ascendente). */
static int list_arexx_scripts(ArexxScript *scripts, int max_scripts)
{
    DIR *dir = opendir(AREXX_SCRIPTS_DIR);
    if (!dir) return 0;
    char names[AREXX_MAX_SCRIPTS][64];
    int n = 0;
    struct dirent *ent;
    while (n < max_scripts && (ent = readdir(dir)) != NULL) {
        size_t len = strlen(ent->d_name);
        if (len < 4 || strcmp(ent->d_name + len - 3, ".sh") != 0) continue;
        safe_copy(names[n], ent->d_name, sizeof(names[n]));
        n++;
    }
    closedir(dir);
    qsort(names, n, sizeof(names[0]), arexx_filename_cmp);
    for (int i = 0; i < n; i++) {
        safe_copy(scripts[i].filename, names[i], sizeof(scripts[i].filename));
        safe_copy(scripts[i].desc[0], names[i], sizeof(scripts[i].desc[0]));
        safe_copy(scripts[i].desc[1], names[i], sizeof(scripts[i].desc[1]));
        char full_path[288];
        snprintf(full_path, sizeof(full_path), AREXX_SCRIPTS_DIR "/%s", names[i]);
        FILE *sf = fopen(full_path, "r");
        if (sf) {
            char hline[192];
            for (int j = 0; j < 8 && fgets(hline, sizeof(hline), sf); j++) {
                hline[strcspn(hline, "\r\n")] = 0;
                if (!strncmp(hline, "# DESC_ES:", 10)) {
                    const char *v = hline + 10;
                    while (*v == ' ') v++;
                    safe_copy(scripts[i].desc[0], v, sizeof(scripts[i].desc[0]));
                } else if (!strncmp(hline, "# DESC_EN:", 10)) {
                    const char *v = hline + 10;
                    while (*v == ' ') v++;
                    safe_copy(scripts[i].desc[1], v, sizeof(scripts[i].desc[1]));
                }
            }
            fclose(sf);
        }
    }
    return n;
}
/* Calcula el MD5 de un script ARexx (via popen a md5sum, mismo patron que
 * list_arexx_scripts). Escribe solo el hash hexadecimal en out_buf. */
static void compute_script_md5(const char *filename, char *out_buf, size_t out_sz)
{
    safe_copy(out_buf, "--", out_sz);
    char path[288];
    snprintf(path, sizeof(path), AREXX_SCRIPTS_DIR "/%s", filename);
    char cmd[320];
    snprintf(cmd, sizeof(cmd), "md5sum %s 2>/dev/null", path);
    FILE *p = popen(cmd, "r");
    if (!p) return;
    char line[128];
    if (fgets(line, sizeof(line), p)) {
        char *sp = strchr(line, ' ');
        if (sp) *sp = '\0';
        safe_copy(out_buf, line, out_sz);
    }
    pclose(p);
}
/* Ejecuta un script ARexx forzando +x antes, capturando su salida linea a
 * linea en un buffer de texto para mostrarla en STATE_AREXX_RUN. */
static pid_t s_arexx_pid = -1;
static int s_arexx_out_fd = -1;
/* Lanza un script ARexx en background (fork + pipe no bloqueante), forzando
 * +x antes. No bloquea el hilo principal: la salida se lee progresivamente
 * via poll_arexx_script() desde el bucle principal. */
static void start_arexx_script_async(const char *filename)
{
    char path[288];
    snprintf(path, sizeof(path), AREXX_SCRIPTS_DIR "/%s", filename);
    chmod(path, 0755);
    int pipefd[2];
    if (pipe(pipefd) != 0) { s_arexx_pid = -1; s_arexx_out_fd = -1; return; }
    s_arexx_pid = fork();
    if (s_arexx_pid < 0) {
        close(pipefd[0]); close(pipefd[1]);
        s_arexx_pid = -1; s_arexx_out_fd = -1;
        return;
    }
    if (s_arexx_pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        execl(path, path, (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    int flags = fcntl(pipefd[0], F_GETFL, 0);
    fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
    s_arexx_out_fd = pipefd[0];
}
/* Sondea el script en curso: lee lo disponible del pipe sin bloquear y lo
 * anexa a out_buf. Devuelve: 0=en curso, 1=terminado. */
/* Crece *buf/*cap segun haga falta (sin techo artificial) y anexa chunk. */
static void arexx_output_append(char **buf, size_t *len, size_t *cap,
                                 const char *chunk, size_t n)
{
    size_t need = *len + n + 1;
    if (need > *cap) {
        size_t newcap = (*cap == 0) ? 4096 : *cap;
        while (newcap < need) newcap *= 2;
        char *nb = realloc(*buf, newcap);
        if (!nb) return; /* sin memoria: se descarta el resto de este chunk */
        *buf = nb;
        *cap = newcap;
    }
    memcpy(*buf + *len, chunk, n);
    *len += n;
    (*buf)[*len] = '\0';
}
static int poll_arexx_script(char **buf, size_t *len, size_t *cap)
{
    if (s_arexx_out_fd >= 0) {
        char chunk[4096];
        ssize_t n;
        while ((n = read(s_arexx_out_fd, chunk, sizeof(chunk))) > 0)
            arexx_output_append(buf, len, cap, chunk, (size_t)n);
    }
    if (s_arexx_pid <= 0) return 1;
    int status = 0;
    pid_t r = waitpid(s_arexx_pid, &status, WNOHANG);
    if (r == 0) return 0; /* sigue en curso */
    /* Termino: drenar cualquier resto que quedara en el pipe */
    if (s_arexx_out_fd >= 0) {
        char chunk[4096];
        ssize_t n;
        while ((n = read(s_arexx_out_fd, chunk, sizeof(chunk))) > 0)
            arexx_output_append(buf, len, cap, chunk, (size_t)n);
        close(s_arexx_out_fd);
        s_arexx_out_fd = -1;
    }
    s_arexx_pid = -1;
    if (*len == 0)
        arexx_output_append(buf, len, cap, "(sin salida)\n", 13);
    return 1;
}
static void restore_backup(const char *filename)
{
    char cmd[512];
    snprintf(cmd, sizeof(cmd),
        "cd /media/amiga_data && tar xaf " BACKUP_DIR "/%s 2>/dev/null", filename);
    system(cmd);
}
static void read_release(char *kernel, char *mesa, char *retroarch, char *sdl3, char *puae_core,
                         char *build_date, char *version, char *build_number)
{
    safe_copy(kernel,     "?", 32);
    safe_copy(mesa,       "?", 32);
    safe_copy(retroarch,  "?", 32);
    safe_copy(sdl3,       "?", 32);
    if (puae_core) safe_copy(puae_core, "?", 32);
    if (build_date) safe_copy(build_date, "?", 24);
    if (version) safe_copy(version, "1.0", 32);
    if (build_number) safe_copy(build_number, "?", 16);
    FILE *f = fopen("/etc/armiga-release", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[64], val[64];
        if (sscanf(line, "%63[^=]=%63s", key, val) == 2) {
            if (!strcmp(key, "KERNEL_VERSION"))    safe_copy(kernel,    val, 32);
            if (!strcmp(key, "MESA_VERSION"))      safe_copy(mesa,      val, 32);
            if (!strcmp(key, "RETROARCH_VERSION")) {
                /* %s de sscanf corta en el primer espacio; RETROARCH_VERSION
                 * puede llevar uno (ej. "1.22.2-nightly (34c069f)"), asi que
                 * se relee la linea entera tras el '=' en vez de usar val. */
                char *eq = strchr(line, '=');
                if (eq) {
                    char *full = eq + 1;
                    full[strcspn(full, "\r\n")] = '\0';
                    safe_copy(retroarch, full, 32);
                } else {
                    safe_copy(retroarch, val, 32);
                }
            }
            if (!strcmp(key, "SDL3_VERSION"))      safe_copy(sdl3,      val, 32);
            if (puae_core && !strcmp(key, "PUAE2021_CORE_VERSION")) safe_copy(puae_core, val, 32);
            if (build_date && !strcmp(key, "BUILD_DATE")) {
                /* %s de sscanf corta en el primer espacio; BUILD_DATE
                 * lleva uno entre fecha y hora ("28/08/2026 16:13"), asi
                 * que se relee la linea entera tras el '=' en vez de val. */
                char *eq = strchr(line, '=');
                if (eq) {
                    char *full = eq + 1;
                    full[strcspn(full, "\r\n")] = '\0';
                    safe_copy(build_date, full, 24);
                } else {
                    safe_copy(build_date, val, 24);
                }
            }
            if (version && !strcmp(key, "ARMIGA_VERSION")) safe_copy(version, val, 32);
            if (build_number && !strcmp(key, "BUILD_NUMBER")) safe_copy(build_number, val, 16);
        }
    }
    fclose(f);
}

/* Se incrementa cada vez que se crea un SDL_Renderer nuevo (tras
 * volver de RetroArch, el launcher reinicializa SDL/DRM entero).
 * Las cachés de texturas lo usan para invalidarse: comparar por
 * puntero de renderer no es fiable, la nueva instancia puede
 * reutilizar la misma direccion de memoria que la destruida. */
static int g_render_generation = 0;
/* Cache LRU de texturas de texto, indexada por (fuente, texto, color).
 * La inmensa mayoria de los textos dibujados por frame son constantes
 * (etiquetas de menu, botones, etc.) y antes se creaban/destruian como
 * textura GPU nueva en CADA frame via TTF_RenderText_Blended +
 * SDL_CreateTextureFromSurface -> SDL_DestroyTexture, decenas de veces
 * por frame. Con cache, se generan una sola vez y se reutilizan. */
#define TEXT_CACHE_SIZE 128
typedef struct {
    TTF_Font *font;
    char text[128];
    SDL_Color color;
    SDL_Texture *texture;
    int w, h;
    Uint64 last_used;
    int generation;
    Uint32 hash; /* discriminador rapido: evita strcmp/memcmp en slots que no coinciden */
} CachedText;
static CachedText s_text_cache[TEXT_CACHE_SIZE];
/* FNV-1a sobre texto+puntero de fuente+color: descarta el 99% de los
 * slots con una sola comparacion de enteros antes de caer al
 * strcmp/memcmp real (solo si el hash ya coincide). No cambia el
 * algoritmo de busqueda/LRU, solo abarata cada iteracion del bucle. */
static Uint32 text_cache_hash(TTF_Font *f, const char *t, SDL_Color c)
{
    Uint32 h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)t; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    h ^= (Uint32)(uintptr_t)f;
    h *= 16777619u;
    h ^= (Uint32)(c.r | (c.g << 8) | (c.b << 16) | (c.a << 24));
    h *= 16777619u;
    return h;
}
static void draw_text(SDL_Renderer *r, TTF_Font *f, const char *t,
                      SDL_Color c, float x, float y)
{
    if (!t || !t[0]) return;
    if (strlen(t) >= sizeof(s_text_cache[0].text)) {
        SDL_Surface *s = TTF_RenderText_Blended(f, t, 0, c);
        if (!s) return;
        SDL_Texture *tx = SDL_CreateTextureFromSurface(r, s);
        SDL_FRect dst = {x, y, (float)s->w, (float)s->h};
        SDL_RenderTexture(r, tx, NULL, &dst);
        SDL_DestroyTexture(tx);
        SDL_DestroySurface(s);
        return;
    }

    Uint64 now = SDL_GetTicks();
    Uint32 h = text_cache_hash(f, t, c);
    int free_slot = -1;
    Uint64 oldest = SDL_MAX_UINT64;
    int oldest_slot = 0;

    for (int i = 0; i < TEXT_CACHE_SIZE; i++) {
        if (s_text_cache[i].texture && s_text_cache[i].generation == g_render_generation) {
            if (s_text_cache[i].hash == h &&
                s_text_cache[i].font == f &&
                memcmp(&s_text_cache[i].color, &c, sizeof(SDL_Color)) == 0 &&
                strcmp(s_text_cache[i].text, t) == 0) {
                s_text_cache[i].last_used = now;
                SDL_FRect dst = {x, y, (float)s_text_cache[i].w, (float)s_text_cache[i].h};
                SDL_RenderTexture(r, s_text_cache[i].texture, NULL, &dst);
                return;
            }
            if (s_text_cache[i].last_used < oldest) {
                oldest = s_text_cache[i].last_used;
                oldest_slot = i;
            }
        } else {
            if (free_slot == -1) free_slot = i;
        }
    }

    int slot = (free_slot != -1) ? free_slot : oldest_slot;
    if (s_text_cache[slot].texture && s_text_cache[slot].generation == g_render_generation) {
        SDL_DestroyTexture(s_text_cache[slot].texture);
    }
    s_text_cache[slot].texture = NULL;

    SDL_Surface *s = TTF_RenderText_Blended(f, t, 0, c);
    if (!s) return;
    SDL_Texture *tx = SDL_CreateTextureFromSurface(r, s);
    if (tx) {
        s_text_cache[slot].font = f;
        strncpy(s_text_cache[slot].text, t, sizeof(s_text_cache[slot].text) - 1);
        s_text_cache[slot].text[sizeof(s_text_cache[slot].text) - 1] = '\0';
        s_text_cache[slot].color = c;
        s_text_cache[slot].texture = tx;
        s_text_cache[slot].w = s->w;
        s_text_cache[slot].h = s->h;
        s_text_cache[slot].last_used = now;
        s_text_cache[slot].generation = g_render_generation;
        s_text_cache[slot].hash = h;

        SDL_FRect dst = {x, y, (float)s->w, (float)s->h};
        SDL_RenderTexture(r, tx, NULL, &dst);
    }
    SDL_DestroySurface(s);
}

/* Envuelve texto en varias lineas segun max_w, sin truncar nunca.
 * Devuelve el numero de lineas dibujadas (para calcular el Y siguiente). */
/* Mide el wrap de draw_text_wrapped sin dibujar: devuelve numero de lineas
 * y el ancho maximo real entre todas ellas (para ajustar pildoras al
 * contenido real, en vez de al ancho de la cadena completa sin envolver). */
static int measure_text_wrapped(TTF_Font *f, const char *text, float max_w, float *out_max_line_w)
{
    char buf[256];
    strncpy(buf, text, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    int line_count = 0;
    float max_line_w = 0.0f;
    char *saveptr = NULL;
    char *word = strtok_r(buf, " ", &saveptr);
    char line[256] = {0};
    while (word) {
        char candidate[256];
        if (line[0])
            snprintf(candidate, sizeof(candidate), "%s %s", line, word);
        else
            snprintf(candidate, sizeof(candidate), "%s", word);
        int w = 0, h = 0;
        TTF_GetStringSize(f, candidate, 0, &w, &h);
        if ((float)w > max_w && line[0]) {
            int lw = 0, lh = 0;
            TTF_GetStringSize(f, line, 0, &lw, &lh);
            if ((float)lw > max_line_w) max_line_w = (float)lw;
            line_count++;
            snprintf(line, sizeof(line), "%s", word);
        } else {
            snprintf(line, sizeof(line), "%s", candidate);
        }
        word = strtok_r(NULL, " ", &saveptr);
    }
    if (line[0]) {
        int lw = 0, lh = 0;
        TTF_GetStringSize(f, line, 0, &lw, &lh);
        if ((float)lw > max_line_w) max_line_w = (float)lw;
        line_count++;
    }
    if (out_max_line_w) *out_max_line_w = max_line_w;
    return line_count;
}
static int draw_text_wrapped(SDL_Renderer *r, TTF_Font *f, const char *text,
                              SDL_Color c, float x, float y, float max_w, float line_h)
{
    char buf[256];
    strncpy(buf, text, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    int line_count = 0;
    char *saveptr = NULL;
    char *word = strtok_r(buf, " ", &saveptr);
    char line[256] = {0};
    while (word) {
        char candidate[256];
        if (line[0])
            snprintf(candidate, sizeof(candidate), "%s %s", line, word);
        else
            snprintf(candidate, sizeof(candidate), "%s", word);
        int w = 0, h = 0;
        TTF_GetStringSize(f, candidate, 0, &w, &h);
        if ((float)w > max_w && line[0]) {
            draw_text(r, f, line, c, x, y + (float)line_count * line_h);
            line_count++;
            snprintf(line, sizeof(line), "%s", word);
        } else {
            snprintf(line, sizeof(line), "%s", candidate);
        }
        word = strtok_r(NULL, " ", &saveptr);
    }
    if (line[0]) {
        draw_text(r, f, line, c, x, y + (float)line_count * line_h);
        line_count++;
    }
    return line_count;
}
/* Cuenta las lineas que ocuparia draw_text_wrapped sin dibujar nada. */
static int count_text_wrapped(TTF_Font *f, const char *text, float max_w)
{
    char buf[256];
    strncpy(buf, text, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    int line_count = 0;
    char *saveptr = NULL;
    char *word = strtok_r(buf, " ", &saveptr);
    char line[256] = {0};
    while (word) {
        char candidate[256];
        if (line[0])
            snprintf(candidate, sizeof(candidate), "%s %s", line, word);
        else
            snprintf(candidate, sizeof(candidate), "%s", word);
        int w = 0, h = 0;
        TTF_GetStringSize(f, candidate, 0, &w, &h);
        if ((float)w > max_w && line[0]) {
            line_count++;
            snprintf(line, sizeof(line), "%s", word);
        } else {
            snprintf(line, sizeof(line), "%s", candidate);
        }
        word = strtok_r(NULL, " ", &saveptr);
    }
    if (line[0]) line_count++;
    return line_count;
}
/* Dibuja label + puntos animados ciclicos (.  ..  ...) segun ticks. */
static void draw_text_animdots(SDL_Renderer *r, TTF_Font *f, const char *label,
                                SDL_Color c, float x, float y, Uint64 ticks)
{
    char dots[4];
    int ndots = (int)((ticks / 400) % 4);
    memset(dots, '.', ndots);
    dots[ndots] = '\0';
    char buf[96];
    snprintf(buf, sizeof(buf), "%s%s", label, dots);
    draw_text(r, f, buf, c, x, y);
}
/* Dibuja texto truncando con "..." si excede max_w (breadcrumbs largos). */
static void draw_text_truncated(SDL_Renderer *r, TTF_Font *f, const char *t,
                                 SDL_Color c, float x, float y, float max_w)
{
    int w = 0, h = 0;
    TTF_GetStringSize(f, t, 0, &w, &h);
    if ((float)w <= max_w) {
        draw_text(r, f, t, c, x, y);
        return;
    }
    char buf[256];
    size_t len = strlen(t);
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, t, len);
    buf[len] = '\0';
    while (len > 0) {
        len--;
        buf[len] = '\0';
        char tmp[260];
        snprintf(tmp, sizeof(tmp), "%s...", buf);
        TTF_GetStringSize(f, tmp, 0, &w, &h);
        if ((float)w <= max_w) {
            draw_text(r, f, tmp, c, x, y);
            return;
        }
    }
    draw_text(r, f, "...", c, x, y);
}
static void draw_text_right(SDL_Renderer *r, TTF_Font *f, const char *t,
                            SDL_Color c, float right_x, float y)
{
    int w = 0, h = 0;
    TTF_GetStringSize(f, t, 0, &w, &h);
    draw_text(r, f, t, c, right_x - (float)w, y);
}

static void draw_text_centered(SDL_Renderer *r, TTF_Font *f, const char *t,
                               SDL_Color c, float center_x, float y)
{
    int w = 0, h = 0;
    TTF_GetStringSize(f, t, 0, &w, &h);
    draw_text(r, f, t, c, center_x - (float)w / 2.0f, y);
}

/* Dibuja la barra de estado superior derecha: HORA | WIFI | BATERIA
 * Posicion fija: esquina superior derecha, y=18 */

/* Dibuja footer unificado: leyenda izquierda + version derecha */

#define BT_MAX_DEVICES 16
typedef struct { char mac[18]; char name[64]; int rssi; bool has_rssi; } BTDevice;

/* Parsea /tmp/armiga-bt-devices.txt (formato "MAC|Nombre|RSSI" por linea,
 * generado por armiga-bt-scan; RSSI puede venir vacio) hacia el array. */
static int bt_parse_devices(BTDevice *devices, int max_count)
{
    FILE *f = fopen("/tmp/armiga-bt-devices.txt", "r");
    if (!f) return 0;
    char line[128];
    int count = 0;
    while (count < max_count && fgets(line, sizeof(line), f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *sep1 = strchr(line, '|');
        if (!sep1) continue;
        *sep1 = 0;
        char *name = sep1 + 1;
        char *sep2 = strchr(name, '|');
        char *rssi_str = NULL;
        if (sep2) {
            *sep2 = 0;
            rssi_str = sep2 + 1;
        }
        safe_copy(devices[count].mac, line, sizeof(devices[count].mac));
        safe_copy(devices[count].name, name, sizeof(devices[count].name));
        if (rssi_str && rssi_str[0]) {
            devices[count].rssi = atoi(rssi_str);
            devices[count].has_rssi = true;
        } else {
            devices[count].rssi = 0;
            devices[count].has_rssi = false;
        }
        count++;
    }
    fclose(f);
    return count;
}

#define DEVMODE_TEMP_HISTORY_LEN 60
static int g_devmode_temp_history[DEVMODE_TEMP_HISTORY_LEN];
static int g_devmode_temp_history_count = 0;

static void devmode_push_temp(int temp_c)
{
    if (g_devmode_temp_history_count < DEVMODE_TEMP_HISTORY_LEN) {
        g_devmode_temp_history[g_devmode_temp_history_count++] = temp_c;
    } else {
        memmove(g_devmode_temp_history, g_devmode_temp_history + 1,
                (DEVMODE_TEMP_HISTORY_LEN - 1) * sizeof(int));
        g_devmode_temp_history[DEVMODE_TEMP_HISTORY_LEN - 1] = temp_c;
    }
}

static void draw_footer(SDL_Renderer *ren, TTF_Font *f,
                        const char *legend, const char *version)
{
    SDL_Color c_gray    = g_theme.text_light;
    SDL_Color c_gold    = g_theme.text_on_accent;
    SDL_Color c_lime    = g_theme.accent;
    const float f_ty = 454.0f; /* centrado entre la linea (438) y el borde inferior, por altura de mayuscula */
    draw_text(ren, f, legend, c_gray, 20.0f, f_ty);
    draw_text_right(ren, f, version, c_lime, SCREEN_W - 20.0f, f_ty);
}



static long read_proc_stat_cpu(long *idle_out)
{
    FILE *f = fopen("/proc/stat", "r");
    if (!f) { if (idle_out) *idle_out = 0; return 0; }
    long u = 0, n = 0, s = 0, id = 0, wa = 0, hi = 0, si = 0, st = 0;
    long total = 0;
    if (fscanf(f, "cpu %ld %ld %ld %ld %ld %ld %ld %ld",
               &u, &n, &s, &id, &wa, &hi, &si, &st) == 8) {
        if (idle_out) *idle_out = id + wa;
        total = u + n + s + id + wa + hi + si + st;
    }
    fclose(f);
    return total;
}

/* Delta contra el snapshot de la llamada anterior (esta funcion se llama
 * cada 5s desde STATE_SYSINFO, asi que ya hay margen de sobra entre
 * muestras). Antes bloqueaba el hilo principal 80ms con SDL_Delay para
 * tomar dos snapshots separados en la misma llamada -> 5-10 frames
 * perdidos de golpe cada vez. Sin delay: primera llamada tras arrancar
 * devuelve 0% (no hay snapshot previo), se corrige solo en la siguiente. */
static void read_cpu_usage(char *buf, size_t bufsize, int *pct_out)
{
    static long prev_total = 0;
    static long prev_idle = 0;
    long idle = 0;
    long total = read_proc_stat_cpu(&idle);
    int pct = 0;
    if (prev_total > 0 && total > prev_total) {
        long dtotal = total - prev_total;
        long didle  = idle  - prev_idle;
        if (dtotal > 0)
            pct = (int)(100L * (dtotal - didle) / dtotal);
    }
    prev_total = total;
    prev_idle = idle;
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    if (pct_out) *pct_out = pct;
    snprintf(buf, bufsize, "%d%%", pct);
}

static void read_loadavg(char *buf, size_t bufsize)
{
    safe_copy(buf, "--", bufsize);
    FILE *f = fopen("/proc/loadavg", "r");
    if (!f) return;
    float l1, l5, l15;
    if (fscanf(f, "%f %f %f", &l1, &l5, &l15) == 3)
        snprintf(buf, bufsize, "%.2f  %.2f  %.2f", l1, l5, l15);
    fclose(f);
}

static void read_wifi_signal(char *buf, size_t bufsize, int *pct_out)
{
    safe_copy(buf, "--", bufsize);
    if (pct_out) *pct_out = -1;
    FILE *f = fopen("/proc/net/wireless", "r");
    if (!f) return;
    char line[128];
    /* Saltar las dos primeras líneas de cabecera */
    (void)fgets(line, sizeof(line), f);
    (void)fgets(line, sizeof(line), f);
    if (fgets(line, sizeof(line), f)) {
        char iface[16];
        int status;
        float quality, signal, noise;
        /* Formato: "wlan0: 0000   54.  -56.  -256. ..." */
        if (sscanf(line, " %15[^:]: %d %f %f %f",
                   iface, &status, &quality, &signal, &noise) >= 4) {
            int dbm = (int)signal;
            /* Convertir dBm a porcentaje (rango típico -100 a -50 dBm) */
            int pct = 0;
            if (dbm <= -100)      pct = 0;
            else if (dbm >= -50)  pct = 100;
            else                  pct = 2 * (dbm + 100);
            if (pct_out) *pct_out = pct;
            snprintf(buf, bufsize, "%d dBm (%d%%)", dbm, pct);
        }
    }
    fclose(f);
}

static void read_mac_address(char *buf, size_t bufsize)
{
    safe_copy(buf, "--", bufsize);
    FILE *f = fopen("/sys/class/net/wlan0/address", "r");
    if (!f) return;
    if (fgets(buf, (int)bufsize, f)) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r'))
            buf[--len] = '\0';
    }
    fclose(f);
}

/* Dibuja barra ASCII [##########] con parte rellena en verde y vacía en verde oscuro.
 * ncols = número de caracteres de la barra (sin contar corchetes). */
static void draw_bar(SDL_Renderer *r, TTF_Font *f, int pct,
                     SDL_Color c_fill, SDL_Color c_empty,
                     float x, float y, int ncols)
{
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    if (ncols < 1 || ncols > 60) ncols = 10;

    int filled = (pct * ncols) / 100;
    int empty  = ncols - filled;

    /* Tres segmentos: "[" + "#"*filled  |  "-"*empty  |  "]" */
    char s_open[4]   = "[";
    char s_fill[64]  = {0};
    char s_emp[64]   = {0};
    char s_close[4]  = "]";

    for (int i = 0; i < filled && i < 63; i++) { s_fill[i] = '#'; s_fill[i+1] = '\0'; }
    for (int i = 0; i < empty  && i < 63; i++) { s_emp[i]  = '-'; s_emp[i+1]  = '\0'; }

    int wo = 0, wf = 0, we = 0, h = 0;
    TTF_GetStringSize(f, s_open,  0, &wo, &h);
    TTF_GetStringSize(f, s_fill,  0, &wf, &h);
    TTF_GetStringSize(f, s_emp,   0, &we, &h);

    draw_text(r, f, s_open,  c_fill,  x,                           y);
    if (filled > 0)
        draw_text(r, f, s_fill,  c_fill,  x + (float)wo,           y);
    if (empty > 0)
        draw_text(r, f, s_emp,   c_empty, x + (float)wo + (float)wf, y);
    draw_text(r, f, s_close, c_fill,  x + (float)wo + (float)wf + (float)we, y);
}

/* Fila de sysinfo: etiqueta izquierda, valor derecha, opcional barra debajo */
static void draw_si_row(SDL_Renderer *r, TTF_Font *f_lbl, TTF_Font *f_val,
                        const char *label, const char *value,
                        SDL_Color c_lbl, SDL_Color c_val,
                        float x, float y, float col_w)
{
    draw_text(r, f_lbl, label, c_lbl, x, y);
    /* Valor alineado a la derecha de la columna */
    int wv = 0, hv = 0;
    TTF_GetStringSize(f_val, value, 0, &wv, &hv);
    float vx = x + col_w - (float)wv;
    if (vx < x + 60.0f) vx = x + 60.0f; /* mínimo para etiquetas largas */
    draw_text(r, f_val, value, c_val, vx, y);
}


static void draw_rect_filled(SDL_Renderer *r, float x, float y,
                              float w, float h, SDL_Color c)
{
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_FRect rect = {x, y, w, h};
    SDL_RenderFillRect(r, &rect);
}

/* Rectangulo relleno con esquinas redondeadas, via barrido por filas:
 * en las franjas superior/inferior de altura 'radius', cada fila recorta
 * su ancho segun la ecuacion del circulo (esquina), el resto de filas se
 * dibujan a ancho completo. SDL3 no tiene primitiva nativa para esto. */
/* Cobertura de un pixel de 1x1 centrado en (px,py) respecto al exterior de
 * un cuarto de circulo de radio 'radius' centrado en (cx,cy), via
 * supersampling 4x4. Devuelve 1.0 si el pixel esta totalmente fuera del
 * circulo (debe pintarse), 0.0 si esta totalmente dentro (no pintar). */
static float corner_mask_coverage(float px, float py, float cx, float cy, float radius)
{
    /* SS alto (antes 4): ahora esta funcion solo se llama al generar la
     * mascara cacheada (unas pocas veces en toda la ejecucion, una por
     * radio distinto), nunca por frame, asi que el coste extra es
     * insignificante y mejora mucho el antialiasing del borde. */
    const int SS = 16;
    int outside = 0;
    for (int sy = 0; sy < SS; sy++) {
        float oy = py - 0.5f + ((float)sy + 0.5f) / (float)SS;
        for (int sx = 0; sx < SS; sx++) {
            float ox = px - 0.5f + ((float)sx + 0.5f) / (float)SS;
            float dx = ox - cx;
            float dy = oy - cy;
            if ((dx * dx + dy * dy) > (radius * radius)) outside++;
        }
    }
    return (float)outside / (float)(SS * SS);
}
/* Dibuja mascaras negras en las 4 esquinas de la pantalla, simulando
 * esquinas redondeadas fisicas del panel. Se llama al final de cada frame,
 * justo antes de SDL_RenderPresent, para que quede por encima de todo. */
/* Mascara de una esquina redondeada (orientacion top-left) cacheada en
 * textura la primera vez que se llama; las otras 3 esquinas se pintan
 * volteando (flip) esa misma textura. Antes se recalculaba pixel a pixel
 * con 4x4 supersampling en CADA frame, incondicionalmente, para las 4
 * esquinas: era el mayor cuello de botella real de framerate del launcher. */
static void draw_screen_corners(SDL_Renderer *r, int screen_w, int screen_h, float radius)
{
    static SDL_Texture *corner_tex = NULL;
    static int cached_rad_i = -1;
    static int cache_generation = -1;
    int rad_i = (int)SDL_ceilf(radius) + 1;

    if (cache_generation != g_render_generation) {
        corner_tex = NULL;
        cached_rad_i = -1;
        cache_generation = g_render_generation;
    }

    if (!corner_tex || cached_rad_i != rad_i) {
        if (corner_tex) SDL_DestroyTexture(corner_tex);
        corner_tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA8888,
                                        SDL_TEXTUREACCESS_TARGET, rad_i, rad_i);
        SDL_SetTextureBlendMode(corner_tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(corner_tex, SDL_SCALEMODE_LINEAR);
        SDL_Texture *prev_target = SDL_GetRenderTarget(r);
        SDL_SetRenderTarget(r, corner_tex);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 0);
        SDL_RenderClear(r);
        for (int row = 0; row < rad_i; row++) {
            float py = (float)row + 0.5f;
            for (int col = 0; col < rad_i; col++) {
                float px = (float)col + 0.5f;
                float cov = corner_mask_coverage(px, py, radius, radius, radius);
                Uint8 a = (Uint8)(cov * 255.0f);
                SDL_SetRenderDrawColor(r, 0, 0, 0, a);
                SDL_FRect px_rect = {(float)col, (float)row, 1.0f, 1.0f};
                SDL_RenderFillRect(r, &px_rect);
            }
        }
        SDL_SetRenderTarget(r, prev_target);
        cached_rad_i = rad_i;
    }

    SDL_FRect dst;
    dst = (SDL_FRect){0.0f, 0.0f, (float)rad_i, (float)rad_i};
    SDL_RenderTextureRotated(r, corner_tex, NULL, &dst, 0.0, NULL, SDL_FLIP_NONE);
    dst = (SDL_FRect){(float)screen_w - (float)rad_i, 0.0f, (float)rad_i, (float)rad_i};
    SDL_RenderTextureRotated(r, corner_tex, NULL, &dst, 0.0, NULL, SDL_FLIP_HORIZONTAL);
    dst = (SDL_FRect){0.0f, (float)screen_h - (float)rad_i, (float)rad_i, (float)rad_i};
    SDL_RenderTextureRotated(r, corner_tex, NULL, &dst, 0.0, NULL, SDL_FLIP_VERTICAL);
    dst = (SDL_FRect){(float)screen_w - (float)rad_i, (float)screen_h - (float)rad_i, (float)rad_i, (float)rad_i};
    SDL_RenderTextureRotated(r, corner_tex, NULL, &dst, 0.0, NULL, (SDL_FlipMode)(SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL));
}
/* Mascara de un cuarto de circulo (radio dado) cacheada en textura alfa
 * (blanco puro, alpha = cobertura interior), reutilizable para CUALQUIER
 * rectangulo redondeado de ese radio via SDL_SetTextureColorMod/AlphaMod +
 * flip en las 4 esquinas. Antes cada pildora recalculaba sus esquinas
 * pixel a pixel (SDF + supersampling 4x4) en CADA frame: con la barra de
 * estado + seleccion de menu dibujando varias pildoras por frame, era el
 * mayor cuello de botella real de framerate del launcher tras el fix de
 * draw_screen_corners. */
static SDL_Texture *get_pill_corner_mask(SDL_Renderer *r, float radius)
{
    static struct { int rad_i; SDL_Texture *tex; } cache[16];
    static int cache_count = 0;
    static int cache_generation = -1;
    int rad_i = (int)SDL_ceilf(radius) + 1;

    if (cache_generation != g_render_generation) {
        cache_count = 0;
        cache_generation = g_render_generation;
    }

    for (int i = 0; i < cache_count; i++)
        if (cache[i].rad_i == rad_i) return cache[i].tex;

    SDL_Texture *tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA8888,
                                          SDL_TEXTUREACCESS_TARGET, rad_i, rad_i);
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *prev_target = SDL_GetRenderTarget(r);
    SDL_SetRenderTarget(r, tex);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 0);
    SDL_RenderClear(r);
    for (int row = 0; row < rad_i; row++) {
        float py = (float)row + 0.5f;
        for (int col = 0; col < rad_i; col++) {
            float px = (float)col + 0.5f;
            float cov = 1.0f - corner_mask_coverage(px, py, radius, radius, radius);
            Uint8 a = (Uint8)(cov * 255.0f);
            SDL_SetRenderDrawColor(r, 255, 255, 255, a);
            SDL_FRect px_rect = {(float)col, (float)row, 1.0f, 1.0f};
            SDL_RenderFillRect(r, &px_rect);
        }
    }
    SDL_SetRenderTarget(r, prev_target);

    if (cache_count < 16) {
        cache[cache_count].rad_i = rad_i;
        cache[cache_count].tex = tex;
        cache_count++;
    }
    return tex;
}
/* Anade un quad (2 triangulos, 4 vertices, 6 indices) al buffer de geometria.
 * uv0=(u0,v0) esquina superior-izquierda del quad, uv1=(u1,v1) esquina inferior-derecha,
 * en el espacio de textura de la mascara de esquina (0,0)-(1,1) sin flip. */
static void geom_add_quad(SDL_Vertex *verts, int *nv, int *inds, int *ni,
                           float x0, float y0, float x1, float y1,
                           float u0, float v0, float u1, float v1,
                           SDL_FColor col)
{
    int base = *nv;
    verts[base + 0] = (SDL_Vertex){ {x0, y0}, col, {u0, v0} };
    verts[base + 1] = (SDL_Vertex){ {x1, y0}, col, {u1, v0} };
    verts[base + 2] = (SDL_Vertex){ {x1, y1}, col, {u1, v1} };
    verts[base + 3] = (SDL_Vertex){ {x0, y1}, col, {u0, v1} };
    inds[*ni + 0] = base + 0; inds[*ni + 1] = base + 1; inds[*ni + 2] = base + 2;
    inds[*ni + 3] = base + 0; inds[*ni + 4] = base + 2; inds[*ni + 5] = base + 3;
    *nv += 4;
    *ni += 6;
}
/* Version de draw_rounded_rect_filled con 1 sola llamada a SDL_RenderGeometry
 * en vez de 9 draw calls (5x SDL_RenderFillRect + 4x SDL_RenderTextureRotated).
 * Reutiliza la misma textura de mascara de esquina cacheada por radio
 * (get_pill_corner_mask): las 4 esquinas muestrean su UV real (con flip
 * horizontal/vertical segun corresponda, igual que antes con SDL_FLIP_*)
 * para conservar el antialiasing por supersampling; el centro y las 4 tiras
 * rectas muestrean un unico texel garantizado 100% opaco de esa misma
 * mascara (la esquina interior, mas alejada del arco), asi todo el poligono
 * usa la misma textura sin perder el relleno solido. */
static void draw_rounded_rect_filled(SDL_Renderer *r, float x, float y,
                                      float w, float h, float radius,
                                      SDL_Color c)
{
    if (radius <= 0.0f || radius * 2.0f > h || radius * 2.0f > w) {
        draw_rect_filled(r, x, y, w, h, c);
        return;
    }
    int rad_i = (int)SDL_ceilf(radius) + 1;
    float rf = (float)rad_i;
    SDL_Texture *mask = get_pill_corner_mask(r, radius);

    SDL_FColor col = { c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f };
    const float UV_OPAQUE_U = 1.0f, UV_OPAQUE_V = 1.0f; /* texel interior, 100% opaco */

    SDL_Vertex verts[36];
    int inds[54];
    int nv = 0, ni = 0;

    /* Esquina TL: uv normal (0,0)-(1,1) */
    geom_add_quad(verts, &nv, inds, &ni, x, y, x + rf, y + rf, 0.0f, 0.0f, 1.0f, 1.0f, col);
    /* Esquina TR: flip horizontal (u invertido) */
    geom_add_quad(verts, &nv, inds, &ni, x + w - rf, y, x + w, y + rf, 1.0f, 0.0f, 0.0f, 1.0f, col);
    /* Esquina BL: flip vertical (v invertido) */
    geom_add_quad(verts, &nv, inds, &ni, x, y + h - rf, x + rf, y + h, 0.0f, 1.0f, 1.0f, 0.0f, col);
    /* Esquina BR: flip ambos */
    geom_add_quad(verts, &nv, inds, &ni, x + w - rf, y + h - rf, x + w, y + h, 1.0f, 1.0f, 0.0f, 0.0f, col);

    /* Centro + 4 tiras rectas, todas con UV constante (texel opaco) */
    if (w - 2.0f * rf > 0.0f && h - 2.0f * rf > 0.0f)
        geom_add_quad(verts, &nv, inds, &ni, x + rf, y + rf, x + w - rf, y + h - rf,
                      UV_OPAQUE_U, UV_OPAQUE_V, UV_OPAQUE_U, UV_OPAQUE_V, col);
    if (w - 2.0f * rf > 0.0f)
        geom_add_quad(verts, &nv, inds, &ni, x + rf, y, x + w - rf, y + rf,
                      UV_OPAQUE_U, UV_OPAQUE_V, UV_OPAQUE_U, UV_OPAQUE_V, col);
    if (w - 2.0f * rf > 0.0f)
        geom_add_quad(verts, &nv, inds, &ni, x + rf, y + h - rf, x + w - rf, y + h,
                      UV_OPAQUE_U, UV_OPAQUE_V, UV_OPAQUE_U, UV_OPAQUE_V, col);
    if (h - 2.0f * rf > 0.0f)
        geom_add_quad(verts, &nv, inds, &ni, x, y + rf, x + rf, y + h - rf,
                      UV_OPAQUE_U, UV_OPAQUE_V, UV_OPAQUE_U, UV_OPAQUE_V, col);
    if (h - 2.0f * rf > 0.0f)
        geom_add_quad(verts, &nv, inds, &ni, x + w - rf, y + rf, x + w, y + h - rf,
                      UV_OPAQUE_U, UV_OPAQUE_V, UV_OPAQUE_U, UV_OPAQUE_V, col);

    SDL_BlendMode prev_blend;
    SDL_GetTextureBlendMode(mask, &prev_blend);
    SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(r, mask, verts, nv, inds, ni);
    SDL_SetTextureBlendMode(mask, prev_blend);
}
/* Barra de progreso con esquinas redondeadas: fondo + relleno proporcional,
 * ambos con radio = altura/2. Sustituye al patron anterior de dos
 * draw_rect_filled (fondo+relleno planos) usado en Brillo/LEDs/Dimming. */
static void draw_bar_rounded(SDL_Renderer *r, float x, float y, float w, float h,
                              float frac, SDL_Color c_bg, SDL_Color c_fill)
{
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    float radius = h / 2.0f;
    draw_rounded_rect_filled(r, x, y, w, h, radius, c_bg);
    float fill_w = w * frac;
    if (fill_w > 0.0f && fill_w < h) fill_w = h; /* asegura capsula completa, nunca un fragmento ambiguo */
    if (fill_w > w) fill_w = w;
    if (fill_w > 0.0f)
        draw_rounded_rect_filled(r, x, y, fill_w, h, radius, c_fill);
}
/* Barra de la pantalla de actualizacion: porcentaje centrado dentro; el color del
 * texto cambia en el borde del relleno (oscuro sobre el acento, claro sobre el fondo). */
static void draw_upd_bar_ex(SDL_Renderer *r, TTF_Font *f, float bar_x, float bar_y, float bar_w, float bar_h, float frac, SDL_Color track)
{
    float fr = frac < 0.0f ? 0.0f : (frac > 1.0f ? 1.0f : frac);
    char pct_buf[8];
    snprintf(pct_buf, sizeof(pct_buf), "%d%%", (int)(fr * 100.0f));
    draw_bar_rounded(r, bar_x, bar_y, bar_w, bar_h, fr, track, g_theme.accent);
    float fill_w = bar_w * fr;
    if (fill_w < bar_h) fill_w = bar_h;
    int tw = 0, th = 0;
    TTF_GetStringSize(f, pct_buf, 0, &tw, &th);
    float tx = bar_x + (bar_w - (float)tw) / 2.0f;
    float ty = bar_y + (bar_h - (float)th) / 2.0f + 2.0f;
    int split = (int)(bar_x + fill_w + 0.5f);
    SDL_Rect clip_fill = { (int)bar_x, (int)bar_y, split - (int)bar_x, (int)bar_h };
    SDL_Rect clip_rest = { split, (int)bar_y, (int)(bar_x + bar_w) - split, (int)bar_h };
    SDL_SetRenderClipRect(r, &clip_fill);
    draw_text(r, f, pct_buf, g_theme.text_on_accent, tx, ty);
    SDL_SetRenderClipRect(r, &clip_rest);
    draw_text(r, f, pct_buf, g_theme.text_light, tx, ty);
    SDL_SetRenderClipRect(r, NULL);
}
static void draw_upd_bar(SDL_Renderer *r, TTF_Font *f, float bar_x, float bar_y, float bar_w, float bar_h, float frac)
{
    draw_upd_bar_ex(r, f, bar_x, bar_y, bar_w, bar_h, frac, g_theme.row_bg);
}
static float draw_status_pill(SDL_Renderer *ren, TTF_Font *f, float right_edge, float y_center,
                               SDL_Texture *icon, const char *label, SDL_Color fg, SDL_Color bg,
                               float icon_size_override)
{
    int w = 0, h = 0, h_ref = 0;
    TTF_GetStringSize(f, label, 0, &w, &h);
    /* Altura de pildora fija: medir siempre contra "0" en vez del label
     * real, para que todas las pildoras del statusbar (bateria, wifi,
     * bluetooth, ssh) salgan con la misma altura y queden alineadas,
     * sin importar si el label tiene ascendentes/descendentes distintos
     * o esta vacio (icon_only). */
    { int w_ref = 0; TTF_GetStringSize(f, "0", 0, &w_ref, &h_ref); }
    bool icon_only = (icon && w <= 10);
    float icon_w = icon ? (icon_size_override > 0.0f ? icon_size_override : 22.0f) : 0.0f;
    float icon_gap = (icon && !icon_only) ? 6.0f : 0.0f;
    float pad_x = icon_only ? 10.0f : 14.0f;
    float pill_h = (float)h_ref + 14.0f;
    float pill_w = icon_only ? (pad_x * 2.0f + icon_w) : (pad_x * 2.0f + icon_w + icon_gap + (float)w);
    float pill_x = right_edge - pill_w;
    float pill_y = y_center - pill_h / 2.0f;
    draw_rounded_rect_filled(ren, pill_x, pill_y, pill_w, pill_h, pill_h / 2.0f, bg);
    float cursor_x = pill_x + pad_x;
    if (icon) {
        SDL_SetTextureColorMod(icon, fg.r, fg.g, fg.b);
        SDL_FRect icon_dst = {cursor_x, y_center - icon_w / 2.0f, icon_w, icon_w};
        SDL_RenderTexture(ren, icon, NULL, &icon_dst);
        cursor_x += icon_w + icon_gap;
    }
    if (!icon_only)
        draw_text(ren, f, label, fg, cursor_x, y_center - (float)h / 2.0f);
    return pill_w;
}
static void draw_line(SDL_Renderer *r, float x1, float y1,
                      float x2, float y2, SDL_Color c);

/* Acerca el relleno de las barras de volumen/brillo al valor real; oculta, lo sigue sin animar */
static float s_vol_shown = 0.0f, s_bri_shown = 0.0f;
static Uint64 s_vol_t = 0, s_bri_t = 0;

static float bar_smooth(float *shown, Uint64 *last, float target, bool visible)
{
    Uint64 now = SDL_GetTicksNS();
    float dt = (float)(now - *last) * 1e-9f;
    *last = now;
    if (dt > 0.05f) dt = 0.05f;
    if (!visible) *shown = target;
    else *shown += (target - *shown) * (1.0f - SDL_expf(-18.0f * dt));
    return *shown;
}

/* Aviso breve en pildora (1,5 s) */
static const char *s_toast_msg = NULL;
static Uint64 s_toast_until = 0;

static void toast(const char *msg)
{
    s_toast_msg = msg;
    s_toast_until = SDL_GetTicks() + 1500;
}

static float draw_statusbar(SDL_Renderer *ren, TTF_Font *f_status,
                            const char *time_str, bool wifi_up, int battery, bool bt_up,
                            bool update_available,
                            SDL_Texture *wifi_icon_tex, SDL_Texture *battery_icon_tex,
                            SDL_Texture *bt_icon_tex,
                            SDL_Texture *update_icon_tex)
{
    SDL_Color c_cream     = g_theme.text_light;
    SDL_Color c_lime      = g_theme.accent;
    SDL_Color c_red       = g_theme.alert;
    /* Capsula exterior = row_bg; capsula interior (hora y bateria) = row_bg
     * aclarado un 12 % hacia el texto claro (misma ecuacion en todos los temas). */
    SDL_Color c_capsule   = g_theme.row_bg;
    SDL_Color c_pill_off  = {
        (Uint8)((float)g_theme.row_bg.r + ((float)g_theme.text_light.r - (float)g_theme.row_bg.r) * 0.12f),
        (Uint8)((float)g_theme.row_bg.g + ((float)g_theme.text_light.g - (float)g_theme.row_bg.g) * 0.12f),
        (Uint8)((float)g_theme.row_bg.b + ((float)g_theme.text_light.b - (float)g_theme.row_bg.b) * 0.12f),
        255 };
    /* Iconos apagados: 28 % del camino entre el color de la capsula exterior
     * (row_bg) y el texto claro del tema (misma ecuacion para todos los temas). */
    SDL_Color c_dim_fg    = {
        (Uint8)((float)g_theme.row_bg.r + ((float)g_theme.text_light.r - (float)g_theme.row_bg.r) * 0.28f),
        (Uint8)((float)g_theme.row_bg.g + ((float)g_theme.text_light.g - (float)g_theme.row_bg.g) * 0.28f),
        (Uint8)((float)g_theme.row_bg.b + ((float)g_theme.text_light.b - (float)g_theme.row_bg.b) * 0.28f),
        255 };
    SDL_Color c_white_lit = COL_KEY_BG;
    float right = SCREEN_W - 24.0f; /* la capsula exterior (+4 px) acaba en SCREEN_W - 20, como paneles y linea del pie */
    float y     = 29.0f;
    float gap   = 10.0f;
    float bare_icon_sz = 26.0f;

    /* Diseno definitivo (mockup Photoshop): pildora hora+bateria a la
     * derecha; wifi/bluetooth/ssh como iconos desnudos a su izquierda,
     * en ese orden (ssh mas a la izquierda). */
    {
        int hh = 0, mm = 0;
        sscanf(time_str, "%d:%d", &hh, &mm);
        char time_display[24];
        snprintf(time_display, sizeof(time_display), "%02d:%02d", hh, mm);

        char batt_buf[12];
        SDL_Color batt_fg = c_cream;
        SDL_Color pill_bg = c_pill_off;
        SDL_Texture *batt_icon_use = battery_icon_tex;
        if (battery >= 0) {
            snprintf(batt_buf, sizeof(batt_buf), "%d%%", battery);
            if (s_status_charging) {
                if (s_battery_charging_icon_tex) batt_icon_use = s_battery_charging_icon_tex;
            } else if (battery <= 15) {
                batt_fg = c_white_lit;
                pill_bg = c_red;
            }
        } else {
            strncpy(batt_buf, "--", sizeof(batt_buf));
        }

        int tw = 0, th = 0, bw = 0, bh = 0;
        TTF_GetStringSize(f_status, time_display, 0, &tw, &th);
        TTF_GetStringSize(f_status, batt_buf, 0, &bw, &bh);

        float pad_x = 16.0f;
        float divider_gap = 12.0f;
        float batt_icon_sz = 20.0f;
        float batt_icon_gap = 6.0f;
        float pill_h = (float)th + 16.0f;
        float pill_w = pad_x + (float)tw
                       + divider_gap + 1.0f + divider_gap
                       + batt_icon_sz + batt_icon_gap + (float)bw + pad_x;
        float pill_x = right - pill_w;
        float pill_y = y - pill_h / 2.0f;

        {
            /* Capsula exterior: abarca iconos + capsula interior de hora y bateria */
            float icons_span = (gap + 3.0f) + bare_icon_sz + gap + bare_icon_sz
                               + (gap + 4.0f) + bare_icon_sz;
            float cap_h = pill_h + 8.0f;
            char hz_buf[12];
            snprintf(hz_buf, sizeof(hz_buf), "%d Hz", g_cfg.refresh_hz ? g_cfg.refresh_hz : 60);
            int hw = 0, hh_px = 0;
            TTF_GetStringSize(f_status, hz_buf, 0, &hw, &hh_px);
            float hz_w = (float)hw + 24.0f; /* crece con el texto */
            float cap_x = pill_x - icons_span - 12.0f - hz_w - 4.0f; /* 4 px de margen, como a la derecha */
            float cap_w = (pill_x + pill_w + 4.0f) - cap_x;
            draw_rounded_rect_filled(ren, cap_x, y - cap_h / 2.0f, cap_w, cap_h, cap_h / 2.0f, c_capsule);

            /* Frecuencia actual del panel */
            SDL_Color hz_fg = {
                (Uint8)((float)c_capsule.r + ((float)c_cream.r - (float)c_capsule.r) * 0.75f),
                (Uint8)((float)c_capsule.g + ((float)c_cream.g - (float)c_capsule.g) * 0.75f),
                (Uint8)((float)c_capsule.b + ((float)c_cream.b - (float)c_capsule.b) * 0.75f),
                255 };
            draw_rounded_rect_filled(ren, cap_x + 4.0f, pill_y, hz_w, pill_h, pill_h / 2.0f, c_pill_off);
            draw_text(ren, f_status, hz_buf, hz_fg, cap_x + 4.0f + (hz_w - (float)hw) / 2.0f, y - (float)hh_px / 2.0f);
        }
        draw_rounded_rect_filled(ren, pill_x, pill_y, pill_w, pill_h, pill_h / 2.0f, pill_bg);

        float cx = pill_x + pad_x;
        draw_text(ren, f_status, time_display, batt_fg, cx, y - (float)th / 2.0f);
        cx += (float)tw + divider_gap;
        draw_line(ren, cx, y - 9.0f, cx, y + 9.0f, batt_fg);
        cx += 1.0f + divider_gap;
        if (batt_icon_use) {
            SDL_SetTextureColorMod(batt_icon_use, batt_fg.r, batt_fg.g, batt_fg.b);
            SDL_FRect icon_dst = {cx, y - batt_icon_sz / 2.0f, batt_icon_sz, batt_icon_sz};
            SDL_RenderTexture(ren, batt_icon_use, NULL, &icon_dst);
        }
        cx += batt_icon_sz + batt_icon_gap;
        draw_text(ren, f_status, batt_buf, batt_fg, cx, y - (float)bh / 2.0f);

        right -= pill_w;
    }
    right -= gap + 3.0f;

    SDL_Color wifi_fg = wifi_up ? c_lime : c_dim_fg;
    if (wifi_icon_tex) {
        SDL_SetTextureColorMod(wifi_icon_tex, wifi_fg.r, wifi_fg.g, wifi_fg.b);
        SDL_FRect icon_dst = {right - bare_icon_sz, y - bare_icon_sz / 2.0f, bare_icon_sz, bare_icon_sz};
        SDL_RenderTexture(ren, wifi_icon_tex, NULL, &icon_dst);
        right -= bare_icon_sz;
    }
    right -= gap;

    SDL_Color bt_fg = bt_up ? c_lime : c_dim_fg;
    if (bt_icon_tex) {
        SDL_SetTextureColorMod(bt_icon_tex, bt_fg.r, bt_fg.g, bt_fg.b);
        SDL_FRect icon_dst = {right - bare_icon_sz, y - bare_icon_sz / 2.0f, bare_icon_sz, bare_icon_sz};
        SDL_RenderTexture(ren, bt_icon_tex, NULL, &icon_dst);
        right -= bare_icon_sz;
    }
    right -= gap + 4.0f;

    SDL_Color update_fg = update_available ? c_lime : c_dim_fg;
    if (update_icon_tex) {
        SDL_SetTextureColorMod(update_icon_tex, update_fg.r, update_fg.g, update_fg.b);
        SDL_FRect icon_dst = {right - bare_icon_sz, y - bare_icon_sz / 2.0f, bare_icon_sz, bare_icon_sz};
        SDL_RenderTexture(ren, update_icon_tex, NULL, &icon_dst);
        right -= bare_icon_sz;
    }
    return right;
}
/* Circulo relleno via barrido por filas (mismo principio que
 * draw_rounded_rect_filled, con radius aplicado a las 4 "esquinas"). */
static void draw_circle_filled(SDL_Renderer *r, float cx, float cy,
                                float radius, SDL_Color c)
{
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    int rows = (int)(radius * 2.0f);
    for (int row = 0; row < rows; row++) {
        float dy = (float)row - radius + 0.5f;
        float dx2 = radius * radius - dy * dy;
        if (dx2 <= 0.0f) continue;
        float half_w = SDL_sqrtf(dx2);
        SDL_FRect line_rect = {cx - half_w, cy - radius + (float)row, half_w * 2.0f, 1.0f};
        SDL_RenderFillRect(r, &line_rect);
    }
}

/* Simula un rectangulo redondeado "solo borde": dibuja el rect exterior
 * del color de borde, luego un rect interior mas pequeno del color de
 * fondo, dejando visible solo un marco de "thickness" px. */
static void draw_rounded_rect_outline(SDL_Renderer *r, float x, float y,
                                       float w, float h, float radius,
                                       float thickness, SDL_Color c, SDL_Color bg)
{
    draw_rounded_rect_filled(r, x, y, w, h, radius, c);
    float inner_r = radius - thickness;
    if (inner_r < 0.0f) inner_r = 0.0f;
    draw_rounded_rect_filled(r, x + thickness, y + thickness,
                              w - thickness * 2.0f, h - thickness * 2.0f,
                              inner_r, bg);
}
/* Sistema de navegacion "Active Dash Pill": dots atenuados para niveles
 * previos + capsula alargada verde-lima para el nivel activo + titulo de
 * la seccion actual. Sustituye al breadcrumb textual "Menu > X > Y". */
static void draw_active_dash_breadcrumbs(SDL_Renderer *ren, TTF_Font *font,
                                         float x, float y_center,
                                         int depth, const char *title)
{
    if (depth <= 0) return;
    y_center += 4.0f; /* alineado con la barra de estado */

    const SDL_Color c_prev_dot    = g_theme.row_bg;
    const SDL_Color c_active_dash = g_theme.accent;
    const SDL_Color c_text        = g_theme.text_light;

    float cur_x = x;

    const float r_dot = 2.5f;
    const float dot_gap = 6.0f;
    for (int i = 1; i < depth; i++) {
        draw_circle_filled(ren, cur_x + r_dot, y_center, r_dot, c_prev_dot);
        cur_x += (r_dot * 2.0f) + dot_gap;
    }

    const float dash_w = 16.0f;
    const float dash_h = 7.0f;
    const float dash_r = dash_h / 2.0f;
    float dash_y = y_center - (dash_h / 2.0f);
    draw_rounded_rect_filled(ren, cur_x, dash_y, dash_w, dash_h, dash_r, c_active_dash);
    cur_x += dash_w + 10.0f;

    if (title && title[0] && font) {
        int tw = 0, th = 0;
        TTF_GetStringSize(font, title, 0, &tw, &th);
        draw_text(ren, font, title, c_text, cur_x, y_center - ((float)th / 2.0f));
    }
}
static void draw_line(SDL_Renderer *r, float x1, float y1,
                      float x2, float y2, SDL_Color c)
{
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_RenderLine(r, x1, y1, x2, y2);
}
/* Panel de contexto derecho: lineas "label: valor" extensibles.
 * Anadir mas entradas simplemente incrementando n_lines en la llamada. */
static void draw_context_panel(SDL_Renderer *ren, TTF_Font *f, float x, float y,
                                const char lines[][64], int n_lines, SDL_Color c)
{
    for (int i = 0; i < n_lines; i++) {
        draw_text(ren, f, lines[i], c, x, y + (float)i * 16.0f);
    }
}
/* Calcula HH:MM actual en la zona horaria IANA indicada, sin tocar el TZ
 * persistente del sistema (solo afecta a este proceso, restaurado despues). */
static void get_time_in_tz(const char *tz_name, char *buf, size_t bufsize)
{
    char *old_tz = getenv("TZ");
    char old_tz_copy[128] = {0};
    if (old_tz) safe_copy(old_tz_copy, old_tz, sizeof(old_tz_copy));
    setenv("TZ", tz_name, 1);
    tzset();
    time_t now = time(NULL);
    struct tm *lt = localtime(&now);
    if (lt) strftime(buf, bufsize, "%H:%M", lt);
    else    safe_copy(buf, "--:--", bufsize);
    if (old_tz_copy[0]) setenv("TZ", old_tz_copy, 1);
    else                unsetenv("TZ");
    tzset();
}

/* =========================================================================
 * Audio tactil acustico retro (sintetizado en RAM, sin ficheros externos)
 * ========================================================================= */
#define CLICK_SAMPLE_RATE 44100
#define CLICK_DURATION_MS 18
#define CLICK_SAMPLES ((CLICK_SAMPLE_RATE * CLICK_DURATION_MS) / 1000)

static Sint16 s_click_buffer[CLICK_SAMPLES];
static SDL_AudioStream *s_audio_stream = NULL;

static void audio_click_init(void)
{
    for (int i = 0; i < CLICK_SAMPLES; i++) {
        float t = (float)i / (float)CLICK_SAMPLE_RATE;
        float progress = (float)i / (float)CLICK_SAMPLES;
        float freq = 420.0f - (300.0f * progress);
        float phase = t * freq;
        float tri = 2.0f * SDL_fabsf(2.0f * (phase - SDL_floorf(phase + 0.5f))) - 1.0f;
        float env = 1.0f - progress;
        env = env * env;
        s_click_buffer[i] = (Sint16)(tri * env * 3000.0f);
    }

    SDL_AudioSpec spec;
    spec.format = SDL_AUDIO_S16LE;
    spec.channels = 1;
    spec.freq = CLICK_SAMPLE_RATE;

    s_audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (s_audio_stream) {
        SDL_ResumeAudioStreamDevice(s_audio_stream);
    }
}

static bool s_click_sound_enabled = true;
static void play_ui_click(void)
{
    if (s_audio_stream && s_click_sound_enabled) {
        SDL_PutAudioStreamData(s_audio_stream, s_click_buffer, sizeof(s_click_buffer));
    }
}
/* Lee CLICK_SOUND_ENABLED de armiga.cfg. Default: activado (1). */
static int read_click_sound_enabled(void)
{
    return g_cfg.click_sound_enabled;
}
static void save_click_sound_enabled(int enabled)
{
    config_set_kv("CLICK_SOUND_ENABLED", enabled ? "1" : "0");
    g_cfg.click_sound_enabled = enabled ? 1 : 0;
}

/* ===== Ayudas de la pantalla de catalogo ===== */
/* Titulo sin etiquetas: corta en el primer " (" ("Chaos Engine, The (Europe)" -> "Chaos Engine, The") */
static void cat_short_title(const char *t, char *out, size_t sz)
{
    const char *p = strstr(t, " (");
    size_t n = p ? (size_t)(p - t) : strlen(t);
    if (n == 0) n = strlen(t);
    if (n >= sz) n = sz - 1;
    memcpy(out, t, n);
    out[n] = '\0';
}

/* Idiomas de un grupo tipo "(En,Fr,De)" del nombre libretro -> "EN/FR/DE" (max. 3, "+" si hay mas) */
static void cat_langs_from_title(const char *title, char *out, size_t sz)
{
    out[0] = '\0';
    const char *p = title;
    while ((p = strchr(p, '(')) != NULL) {
        const char *q = strchr(p, ')');
        if (!q) break;
        int n = 0;
        bool ok = true;
        char codes[3][3];
        const char *t = p + 1;
        while (t < q) {
            if (q - t < 2 || !isupper((unsigned char)t[0]) || !islower((unsigned char)t[1])) { ok = false; break; }
            if (t + 2 < q && t[2] != ',') { ok = false; break; }
            if (n < 3) {
                codes[n][0] = (char)toupper((unsigned char)t[0]);
                codes[n][1] = (char)toupper((unsigned char)t[1]);
                codes[n][2] = '\0';
            }
            n++;
            t += 2;
            if (t < q) t++;
        }
        if (ok && n > 0) {
            int show = n < 3 ? n : 3;
            size_t o = 0;
            for (int i = 0; i < show && o + 4 < sz; i++) {
                if (i) out[o++] = '/';
                out[o++] = codes[i][0];
                out[o++] = codes[i][1];
            }
            if (n > show && o + 2 < sz) out[o++] = '+';
            out[o] = '\0';
            return;
        }
        p = q + 1;
    }
}

/* Mezcla lineal de dos colores (t = 0 -> a, t = 1 -> b) */
static SDL_Color cat_mix(SDL_Color a, SDL_Color b, float t)
{
    SDL_Color c;
    c.r = (Uint8)((float)a.r + ((float)b.r - (float)a.r) * t);
    c.g = (Uint8)((float)a.g + ((float)b.g - (float)a.g) * t);
    c.b = (Uint8)((float)a.b + ((float)b.b - (float)a.b) * t);
    c.a = 255;
    return c;
}

/* Volver al catalogo tras jugar: se activa al lanzar desde la lista y se consume
 * al reiniciar el bucle principal (las variables locales se reinician cada vuelta). */
static bool s_return_to_catalog = false;
static char s_return_rom[300] = "";

/* ===== Caratulas bajo demanda (fase 2) ===== */
#define COVER_DIR   "/media/amiga_data/covers"
#define COVER_TMP   "/tmp/armiga_cover.dl"
#define COVER_MAX_W 158
#define COVER_MAX_H 191
#define COVER_URL   "https://raw.githubusercontent.com/libretro-thumbnails/Commodore_-_Amiga/master/"
#define COVER_NOIMG 0xFFFFFFFFu
enum { COVER_IDLE = 0, COVER_LOADING, COVER_READY, COVER_NONE, COVER_FAILED };

static SDL_Texture *s_cover_tex = NULL;
static int s_cover_state = COVER_IDLE;
static int s_cover_sel = -1;
static Uint64 s_cover_sel_at = 0;
static char s_cover_png[96], s_cover_none[96];
static char s_cover_custom[192];
static pid_t s_dl_pid = -1;
static unsigned s_dl_crc = 0, s_dl_snap_off = COVER_NOIMG;
static int s_dl_stage = 0;

static const char *games_idx_str(unsigned off)
{
    if (!g_idx || off == COVER_NOIMG || (size_t)g_idx_str_off + (size_t)off >= g_idx_size)
        return NULL;
    return (const char *)g_idx + g_idx_str_off + off;
}

static void cover_url_encode(const char *s, char *out, size_t sz)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *s && o + 4 < sz; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = '\0';
}

/* Lanza curl en segundo plano hacia COVER_TMP. stage 0 = boxart, 1 = captura. */
static bool cover_dl_start(unsigned crc, unsigned box_off, unsigned snap_off, int stage)
{
    const char *name = games_idx_str(stage == 0 ? box_off : snap_off);
    if (!name) return false;
    char enc[512], url[700];
    cover_url_encode(name, enc, sizeof(enc));
    snprintf(url, sizeof(url), "%s%s/%s.png", COVER_URL,
             stage == 0 ? "Named_Boxarts" : "Named_Snaps", enc);
    mkdir(COVER_DIR, 0755);
    unlink(COVER_TMP);
    unlink(COVER_TMP ".code");
    pid_t p = fork();
    if (p < 0) return false;
    if (p == 0) {
        int fd = open(COVER_TMP ".code", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); close(fd); }
        fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, STDERR_FILENO); close(fd); }
        execlp("curl", "curl", "-s", "-L", "--connect-timeout", "5",
               "--max-time", "20", "-w", "%{http_code}", "-o", COVER_TMP, url, (char *)NULL);
        _exit(127);
    }
    s_dl_pid = p;
    s_dl_crc = crc;
    s_dl_snap_off = snap_off;
    s_dl_stage = stage;
    return true;
}

static void cover_write_none(unsigned crc)
{
    char p[96];
    snprintf(p, sizeof(p), COVER_DIR "/%08x.none", crc);
    FILE *f = fopen(p, "w");
    if (f) fclose(f);
}

/* Reduce la imagen descargada a COVER_MAX_W x COVER_MAX_H (sin ampliar) y la
 * guarda en la cache. Se ejecuta en el hilo principal, una vez por juego. */
static bool cover_process_download(unsigned crc)
{
    bool ok = false;
    SDL_Surface *src = IMG_Load(COVER_TMP);
    if (src) {
        SDL_Surface *rgba = SDL_ConvertSurface(src, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(src);
        if (rgba) {
            float sx = (float)COVER_MAX_W / (float)rgba->w;
            float sy = (float)COVER_MAX_H / (float)rgba->h;
            float sc = sx < sy ? sx : sy;
            SDL_Surface *out = rgba;
            if (sc < 1.0f) {
                int w = (int)((float)rgba->w * sc + 0.5f);
                int h = (int)((float)rgba->h * sc + 0.5f);
                if (w < 1) w = 1;
                if (h < 1) h = 1;
                SDL_Surface *scaled = SDL_ScaleSurface(rgba, w, h, SDL_SCALEMODE_LINEAR);
                if (scaled) out = scaled;
            }
            char fin[96], tmp[110];
            snprintf(fin, sizeof(fin), COVER_DIR "/%08x.png", crc);
            snprintf(tmp, sizeof(tmp), "%s.tmp", fin);
            if (IMG_SavePNG(out, tmp)) ok = (rename(tmp, fin) == 0);
            else unlink(tmp);
            if (out != rgba) SDL_DestroySurface(out);
            SDL_DestroySurface(rgba);
        }
    }
    unlink(COVER_TMP);
    return ok;
}

static void cover_reset(void) { s_cover_sel = -1; }

/* ===== Galeria de capturas de RetroArch (STATE_SHOTS) ===== */
#define SHOTS_DIR "/media/amiga_data/retroarch/screenshots"
#define SHOTS_MAX 1500
#define SHOTS_SPRING_W 20.0f /* rigidez del muelle: unos 300 ms */
#define SHOTS_GAP 16.0f
typedef struct {
    char name[128];
    time_t mtime;
    long long size;
} ShotEntry;
static ShotEntry s_shots[SHOTS_MAX];
static int s_shots_n = 0;
static int s_shots_cur = 0;
static bool s_shots_full = false;
static bool s_shots_confirm = false;
static Uint64 s_shots_hud_until = 0;
/* Cache de 3 texturas: la actual y sus vecinas */
static SDL_Texture *s_shots_tex[5] = { NULL, NULL, NULL, NULL, NULL };
static int s_shots_tex_idx[5] = { -1, -1, -1, -1, -1 };
/* Transicion de deslizamiento */
static bool s_shots_anim = false;
static float s_shots_off = 0.0f; /* desplazamiento en imagenes respecto a la actual */
static float s_shots_vel = 0.0f;
static Uint64 s_shots_anim_ns = 0;

static int shots_cmp(const void *a, const void *b)
{
    const ShotEntry *x = (const ShotEntry *)a;
    const ShotEntry *y = (const ShotEntry *)b;
    if (x->mtime != y->mtime) return (y->mtime > x->mtime) ? 1 : -1;
    return strcmp(y->name, x->name);
}

static void shots_release(void)
{
    for (int i = 0; i < 5; i++) {
        if (s_shots_tex[i]) SDL_DestroyTexture(s_shots_tex[i]);
        s_shots_tex[i] = NULL;
        s_shots_tex_idx[i] = -1;
    }
    s_shots_anim = false;
    s_shots_off = 0.0f;
    s_shots_vel = 0.0f;
}

static void shots_scan(void)
{
    shots_release();
    s_shots_n = 0;
    s_shots_cur = 0;
    DIR *d = opendir(SHOTS_DIR);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && s_shots_n < SHOTS_MAX) {
        size_t l = strlen(de->d_name);
        if (l < 5 || l >= sizeof(s_shots[0].name)) continue;
        if (SDL_strcasecmp(de->d_name + l - 4, ".png") != 0) continue;
        char p[256];
        snprintf(p, sizeof(p), SHOTS_DIR "/%s", de->d_name);
        struct stat st;
        if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        ShotEntry *e = &s_shots[s_shots_n++];
        safe_copy(e->name, de->d_name, sizeof(e->name));
        e->mtime = st.st_mtime;
        e->size = (long long)st.st_size;
    }
    closedir(d);
    if (s_shots_n > 1) qsort(s_shots, (size_t)s_shots_n, sizeof(s_shots[0]), shots_cmp);
}

static bool shots_cached(int idx)
{
    for (int i = 0; i < 5; i++)
        if (s_shots_tex_idx[i] == idx) return true;
    return false;
}

/* Textura de la captura idx (la carga y la cachea; NULL si falla) */
static SDL_Texture *shots_tex(SDL_Renderer *ren, int idx)
{
    if (idx < 0 || idx >= s_shots_n) return NULL;
    for (int i = 0; i < 5; i++)
        if (s_shots_tex_idx[i] == idx) return s_shots_tex[i];
    int slot = -1;
    for (int i = 0; i < 5 && slot < 0; i++)
        if (s_shots_tex_idx[i] < 0) slot = i;
    for (int i = 0; i < 5 && slot < 0; i++)
        if (SDL_min(SDL_abs(s_shots_tex_idx[i] - s_shots_cur), s_shots_n - SDL_abs(s_shots_tex_idx[i] - s_shots_cur)) > 2) slot = i;
    if (slot < 0) slot = 0;
    if (s_shots_tex[slot]) SDL_DestroyTexture(s_shots_tex[slot]);
    char p[256];
    snprintf(p, sizeof(p), SHOTS_DIR "/%s", s_shots[idx].name);
    SDL_Texture *t = IMG_LoadTexture(ren, p);
    if (t) SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    s_shots_tex[slot] = t;
    s_shots_tex_idx[slot] = idx;
    return t;
}

/* Dibuja la textura escalada sin deformar y centrada en (x,y,w,h), desplazada dx */
static void shots_blit(SDL_Renderer *ren, SDL_Texture *t, float x, float y, float w, float h, float dx)
{
    if (!t) return;
    float tw = 0.0f, th = 0.0f;
    SDL_GetTextureSize(t, &tw, &th);
    if (tw <= 0.0f || th <= 0.0f) return;
    float s = w / tw;
    if (th * s > h) s = h / th;
    SDL_FRect r = { x + (w - tw * s) / 2.0f + dx, y + (h - th * s) / 2.0f, tw * s, th * s };
    SDL_Rect clip = { (int)x, (int)y, (int)w, (int)h };
    SDL_SetRenderClipRect(ren, &clip);
    SDL_RenderTexture(ren, t, NULL, &r);
    SDL_SetRenderClipRect(ren, NULL);
}

/* Dibuja la tira de capturas visible, desplazada s_shots_off */
static void shots_draw(SDL_Renderer *ren, float x, float y, float w, float h)
{
    for (int k = -2; k <= 2; k++) {
        float dx = ((float)k + s_shots_off) * (w + SHOTS_GAP);
        if (SDL_fabsf(dx) >= w) continue;
        int idx = ((s_shots_cur + k) % s_shots_n + s_shots_n) % s_shots_n;
        shots_blit(ren, shots_tex(ren, idx), x, y, w, h, dx);
    }
}

/* delta: +-1 (con vuelta) o +-10 (sin vuelta). Solo anima los pasos de 1 */
static void shots_move(int delta, Uint64 now)
{
    if (s_shots_n < 2) return;
    int from = s_shots_cur;
    int to = from + delta;
    if (delta == 1 || delta == -1) to = (to + s_shots_n) % s_shots_n;
    else if (to < 0) to = 0;
    else if (to > s_shots_n - 1) to = s_shots_n - 1;
    if (to == from) return;
    s_shots_cur = to;
    s_shots_hud_until = now + 2000;
    if (delta == 1 || delta == -1) {
        if (!s_shots_anim) s_shots_anim_ns = 0;
        s_shots_off = SDL_clamp(s_shots_off + (float)delta, -2.0f, 2.0f);
        s_shots_anim = true;
    } else {
        s_shots_anim = false;
        s_shots_off = 0.0f;
        s_shots_vel = 0.0f;
    }
}

static void shots_delete_current(void)
{
    if (s_shots_cur < 0 || s_shots_cur >= s_shots_n) return;
    char p[256];
    snprintf(p, sizeof(p), SHOTS_DIR "/%s", s_shots[s_shots_cur].name);
    if (unlink(p) != 0) return;
    memmove(&s_shots[s_shots_cur], &s_shots[s_shots_cur + 1],
            (size_t)(s_shots_n - s_shots_cur - 1) * sizeof(s_shots[0]));
    s_shots_n--;
    if (s_shots_cur >= s_shots_n) s_shots_cur = s_shots_n - 1;
    if (s_shots_cur < 0) s_shots_cur = 0;
    if (s_shots_n == 0) s_shots_full = false;
    shots_release();
}

/* Libera la textura (hay que llamarla antes de destruir el renderer). */
static Uint64 s_letter_until = 0;

/* ===== Borrado de un titulo del catalogo ===== */
static char s_del_path[300] = ""; /* no vacio = pidiendo confirmacion */
static char s_del_title[112] = "";
static unsigned s_del_crc = 0;

#define RA_CFG_DIR "/media/amiga_data/retroarch/config"

/* Reescribe un fichero TSV quitando las lineas cuyo campo n (0..) sea k1 o k2 */
static void del_tsv_lines(const char *file, int field, const char *k1, const char *k2)
{
    FILE *in = fopen(file, "r");
    if (!in) return;
    char tmp[400];
    snprintf(tmp, sizeof(tmp), "%s.tmp", file);
    FILE *out = fopen(tmp, "w");
    if (!out) { fclose(in); return; }
    char line[600], copy[600];
    while (fgets(line, sizeof(line), in)) {
        safe_copy(copy, line, sizeof(copy));
        copy[strcspn(copy, "\r\n")] = '\0';
        char *p = copy;
        for (int i = 0; i < field && p; i++) { p = strchr(p, '\t'); if (p) p++; }
        if (p && (strcmp(p, k1) == 0 || strcmp(p, k2) == 0)) continue;
        fputs(line, out);
    }
    bool ok = !ferror(in) && !ferror(out);
    fclose(in);
    if (fclose(out) != 0) ok = false;
    if (ok) rename(tmp, file); else unlink(tmp);
}

/* Quita del historial de RetroArch (.lpl, JSON) las entradas de esa ruta */
static void del_history_entry(const char *rom)
{
    static char buf[262144];
    FILE *f = fopen(RETROARCH_HISTORY_PATH, "r");
    if (!f) return;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    bool whole = feof(f) && !ferror(f);
    fclose(f);
    if (!whole) return;
    buf[n] = '\0';
    char needle[360];
    snprintf(needle, sizeof(needle), "\"path\": \"%s\"", rom);
    bool changed = false;
    char *hit;
    while ((hit = strstr(buf, needle)) != NULL) {
        char *start = hit;
        while (start > buf && strncmp(start, "\n    {", 6) != 0) start--;
        char *end = strstr(hit, "\n    }");
        if (start == buf || !end) break;
        end += 6;
        if (*end == ',') end++;
        else if (start[-1] == ',') start--;
        memmove(start, end, strlen(end) + 1);
        changed = true;
    }
    if (!changed) return;
    const char *tmp = RETROARCH_HISTORY_PATH ".tmp";
    FILE *out = fopen(tmp, "w");
    if (!out) return;
    bool ok = fputs(buf, out) >= 0;
    if (fclose(out) != 0) ok = false;
    if (ok) rename(tmp, RETROARCH_HISTORY_PATH); else unlink(tmp);
}

/* Borra partidas y estados "<stem>.<ext>" de un directorio */
static void del_saves(const char *dir, const char *stem)
{
    DIR *d = opendir(dir);
    if (!d) return;
    size_t l = strlen(stem);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, stem, l) != 0) continue;
        const char *e = de->d_name + l;
        if (strncmp(e, ".state", 6) != 0 && strcmp(e, ".srm") != 0 && strcmp(e, ".sav") != 0 &&
            strcmp(e, ".nvr") != 0 && strcmp(e, ".rtc") != 0) continue;
        char p[600];
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        unlink(p);
    }
    closedir(d);
}

/* Borra el fichero y todo su rastro. false si no se pudo borrar el .lha */
static bool cat_delete_game(const char *rom, unsigned crc)
{
    if (strncmp(rom, CATALOG_WHD_DIR "/", strlen(CATALOG_WHD_DIR) + 1) != 0) return false;
    if (s_dl_pid > 0 && s_dl_crc == crc) {
        kill(s_dl_pid, SIGKILL);
        waitpid(s_dl_pid, NULL, 0);
        s_dl_pid = -1;
        unlink(COVER_TMP);
    }
    if (unlink(rom) != 0) return false;

    const char *bn = strrchr(rom, '/') + 1;
    char stem[200], thumb[200], p[600], key[16];
    safe_copy(stem, bn, sizeof(stem));
    char *dot = strrchr(stem, '.');
    if (dot) *dot = '\0';

    snprintf(p, sizeof(p), COVER_DIR "/%08x.png", crc);  unlink(p);
    snprintf(p, sizeof(p), COVER_DIR "/%08x.none", crc); unlink(p);
    snprintf(p, sizeof(p), COVER_DIR "/custom/%s.png", stem); unlink(p);

    safe_copy(thumb, stem, sizeof(thumb)); /* RetroArch cambia estos caracteres por _ */
    for (char *q = thumb; *q; q++)
        if (strchr("&*/:`<>?\\|", *q)) *q = '_';
    static const char *const kinds[3] = { "Named_Snaps", "Named_Titles", "Named_Boxarts" };
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof(p), RA_CFG_DIR "/thumbnails/Commodore - Amiga/%s/%s.png", kinds[i], thumb);
        unlink(p);
    }
    snprintf(p, sizeof(p), RA_CFG_DIR "/playlists/logs/PUAE 2021/%s.lrtl", stem); unlink(p);
    del_saves("/media/amiga_data/retroarch/saves", stem);
    del_saves("/media/amiga_data/retroarch/saves/PUAE 2021", stem);
    del_saves("/media/amiga_data/retroarch/states", stem);
    del_saves("/media/amiga_data/retroarch/states/PUAE 2021", stem);

    snprintf(key, sizeof(key), "%08x", crc);
    del_tsv_lines(PLAYTIME_PATH, 1, key, rom);
    del_tsv_lines(CATALOG_CACHE, 3, bn, bn);
    del_history_entry(rom);
    sync();
    return true;
}

static void cover_release(void)
{
    if (s_cover_tex) { SDL_DestroyTexture(s_cover_tex); s_cover_tex = NULL; }
    if (s_dl_pid > 0) {
        kill(s_dl_pid, SIGKILL);
        waitpid(s_dl_pid, NULL, 0);
        s_dl_pid = -1;
        unlink(COVER_TMP);
        unlink(COVER_TMP ".code");
    }
    s_cover_sel = -1;
    s_cover_state = COVER_IDLE;
}

/* Maquina de estados de la caratula; llamar una vez por frame en la lista. */
static void cover_tick(SDL_Renderer *ren, const CatGame *g, int sel)
{
    Uint64 now = SDL_GetTicks();
    if (sel != s_cover_sel) {
        s_cover_sel = sel;
        s_cover_sel_at = now;
        if (s_cover_tex) { SDL_DestroyTexture(s_cover_tex); s_cover_tex = NULL; }
        s_cover_state = COVER_IDLE;
        if (g) {
            snprintf(s_cover_png, sizeof(s_cover_png), COVER_DIR "/%08x.png", g->crc);
            snprintf(s_cover_none, sizeof(s_cover_none), COVER_DIR "/%08x.none", g->crc);
            const char *cbn = strrchr(g->path, '/');
            cbn = cbn ? cbn + 1 : g->path;
            char cstem[112];
            safe_copy(cstem, cbn, sizeof(cstem));
            char *cdot = strrchr(cstem, '.');
            if (cdot) *cdot = '\0';
            snprintf(s_cover_custom, sizeof(s_cover_custom), COVER_DIR "/custom/%s.png", cstem);
        }
    }
    if (s_dl_pid > 0) {
        int st = 0;
        pid_t r = waitpid(s_dl_pid, &st, WNOHANG);
        if (r != 0) {
            int http = 0;
            FILE *cf = fopen(COVER_TMP ".code", "r");
            if (cf) {
                char hb[16];
                if (fgets(hb, sizeof(hb), cf)) http = atoi(hb);
                fclose(cf);
            }
            unlink(COVER_TMP ".code");
            unsigned done_crc = s_dl_crc;
            bool mine = g && g->crc == done_crc;
            s_dl_pid = -1;
            struct stat sb;
            bool have = (http == 200 && stat(COVER_TMP, &sb) == 0 && sb.st_size > 0);
            if (!have) unlink(COVER_TMP);
            int outcome; /* 0 = cargar de cache, 1 = sin imagen, 2 = fallo de red, 3 = sigue */
            if (have) {
                if (!cover_process_download(done_crc)) { cover_write_none(done_crc); outcome = 1; }
                else outcome = 0;
            } else if (http == 404) { /* definitivo: probar la captura si veniamos de la boxart */
                if (s_dl_stage == 0 && games_idx_str(s_dl_snap_off) &&
                    cover_dl_start(done_crc, COVER_NOIMG, s_dl_snap_off, 1)) {
                    outcome = 3;
                } else {
                    cover_write_none(done_crc);
                    outcome = 1;
                }
            } else {
                outcome = 2; /* red caida / timeout: sin marcador, se reintenta al reseleccionar */
            }
            if (mine) {
                if (outcome == 0) s_cover_state = COVER_IDLE;
                else if (outcome == 1) s_cover_state = COVER_NONE;
                else if (outcome == 2) s_cover_state = COVER_FAILED;
            }
        }
    }
    if (s_cover_state == COVER_IDLE) {
        if (g && access(s_cover_custom, F_OK) == 0 &&
            (s_cover_tex = IMG_LoadTexture(ren, s_cover_custom)) != NULL) {
            SDL_SetTextureScaleMode(s_cover_tex, SDL_SCALEMODE_LINEAR);
            s_cover_state = COVER_READY;
        } else if (!g || (g->box_off == COVER_NOIMG && g->snap_off == COVER_NOIMG)) {
            s_cover_state = COVER_NONE;
        } else if (access(s_cover_png, F_OK) == 0) {
            s_cover_tex = IMG_LoadTexture(ren, s_cover_png);
            if (s_cover_tex) {
                SDL_SetTextureScaleMode(s_cover_tex, SDL_SCALEMODE_LINEAR);
                s_cover_state = COVER_READY;
            } else {
                unlink(s_cover_png);
                s_cover_state = COVER_FAILED;
            }
        } else if (access(s_cover_none, F_OK) == 0) {
            s_cover_state = COVER_NONE;
        } else if (s_dl_pid <= 0 && now - s_cover_sel_at >= 250) {
            int stage = (g->box_off != COVER_NOIMG) ? 0 : 1;
            s_cover_state = cover_dl_start(g->crc, g->box_off, g->snap_off, stage)
                            ? COVER_LOADING : COVER_FAILED;
        }
    }
}

/* Badge de contorno con texto centrado por tinta real (ver badge_ink).
 * Metricas cacheadas por (fuente,texto) para no renderizar texto cada frame.
 * Devuelve el ancho dibujado. */
typedef struct { TTF_Font *f; char text[24]; int lead, inkw, top, cap; } BadgeMetric;
#define BADGE_CACHE_N 192
static BadgeMetric s_bm[BADGE_CACHE_N];
static int s_bm_rr = 0;
static int s_bm_n = 0;
static const BadgeMetric *badge_get(TTF_Font *f, const char *text)
{
    for (int i = 0; i < s_bm_n; i++)
        if (s_bm[i].f == f && strcmp(s_bm[i].text, text) == 0) return &s_bm[i];
    BadgeMetric *m;
    if (s_bm_n < BADGE_CACHE_N) m = &s_bm[s_bm_n++];
    else { m = &s_bm[s_bm_rr]; s_bm_rr = (s_bm_rr + 1) % BADGE_CACHE_N; }
    m->f = f;
    safe_copy(m->text, text, sizeof(m->text));
    badge_ink(f, text, &m->lead, &m->inkw, &m->top, &m->cap);
    return m;
}

/* Etiqueta rellena con esquinas redondeadas (metadatos). Texto en mayusculas: se centra por la altura de 'H'. */
static void chip_size(TTF_Font *f, const char *text, float *w, float *h)
{
    int tw = 0, th = 0, d = 0, cap = 0;
    TTF_GetStringSize(f, text, 0, &tw, &th);
    TTF_GetGlyphMetrics(f, (Uint32)'H', &d, &d, &d, &cap, &d);
    *w = (float)tw + 16.0f;
    *h = (float)cap + 10.0f;
}

static float draw_chip(SDL_Renderer *ren, TTF_Font *f, const char *text, float x, float y,
                       SDL_Color fg, SDL_Color bg)
{
    float w = 0.0f, h = 0.0f;
    int d = 0, cap = 0;
    chip_size(f, text, &w, &h);
    TTF_GetGlyphMetrics(f, (Uint32)'H', &d, &d, &d, &cap, &d);
    draw_rounded_rect_filled(ren, x, y, w, h, 4.0f, bg);
    draw_text(ren, f, text, fg, x + 8.0f, y + 5.0f - (float)(TTF_GetFontAscent(f) - cap));
    return w;
}

/* Acorta s con "..." hasta que la etiqueta quepa en maxw pixeles. */
static void chip_fit(TTF_Font *f, char *s, size_t cap, float maxw)
{
    float w = 0.0f, h = 0.0f;
    chip_size(f, s, &w, &h);
    if (w <= maxw) return;
    size_t l = strlen(s);
    while (l > 1) {
        l--;
        while (l > 0 && ((unsigned char)s[l] & 0xC0) == 0x80) l--;
        char t[80];
        snprintf(t, sizeof(t), "%.*s...", (int)l, s);
        chip_size(f, t, &w, &h);
        if (w <= maxw) { safe_copy(s, t, cap); return; }
    }
}

static float draw_badge(SDL_Renderer *ren, TTF_Font *f, const char *text,
                        float x, float y, SDL_Color col, SDL_Color bg)
{
    const BadgeMetric *m = badge_get(f, text);
    const float pad = 4.0f;
    float w = (float)m->inkw + pad * 2.0f;
    float h = (float)m->cap + pad * 2.0f;
    draw_rounded_rect_outline(ren, x, y, w, h, 2.0f, 1.0f, col, bg);
    draw_text(ren, f, text, col, x + pad - (float)m->lead, y + pad - (float)m->top);
    return w;
}

/* ===== Pantalla visual de kickstart_check.sh (analiza la salida de texto del script) ===== */
#define KS_MAX 24
typedef struct { char ver[12]; char model[20]; char exp[12]; char got[12]; unsigned char st; } KsRow; /* st: 0 ok, 1 incorrecto, 2 no existe */
typedef struct { KsRow row[KS_MAX]; int n; int ok, total; bool have_result; } KsData;

static bool ks_parse(const char *out, KsData *d)
{
    memset(d, 0, sizeof(*d));
    const char *p = out;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[96];
        size_t cl = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
        memcpy(line, p, cl);
        line[cl] = '\0';
        p = e ? e + 1 : p + len;
        int st = -1;
        const char *lab = NULL;
        if (!strncmp(line, "[OK]", 4)) { st = 0; lab = line + 4; }
        else if (!strncmp(line, "[INCORRECTO]", 12)) { st = 1; lab = line + 12; }
        else if (!strncmp(line, "[NO EXISTE]", 11)) { st = 2; lab = line + 11; }
        if (st >= 0) {
            if (d->n >= KS_MAX) continue;
            while (*lab == ' ') lab++;
            KsRow *r = &d->row[d->n++];
            memset(r, 0, sizeof(*r));
            r->st = (unsigned char)st;
            const char *sp = strchr(lab, ' ');
            size_t vl = sp ? (size_t)(sp - lab) : strlen(lab);
            if (vl >= sizeof(r->ver)) vl = sizeof(r->ver) - 1;
            memcpy(r->ver, lab, vl);
            r->ver[vl] = '\0';
            if (sp) {
                while (*sp == ' ') sp++;
                safe_copy(r->model, sp, sizeof(r->model));
            }
            continue;
        }
        if (d->n > 0) {
            const char *q = line;
            while (*q == ' ') q++;
            if (!strncmp(q, "esperado ", 9)) safe_copy(d->row[d->n - 1].exp, q + 9, sizeof(d->row[0].exp));
            else if (!strncmp(q, "obtenido ", 9)) safe_copy(d->row[d->n - 1].got, q + 9, sizeof(d->row[0].got));
        }
        if (!strncmp(line, "RESULTADO:", 10)) {
            const char *q = strstr(line, "] ");
            int a = 0, b = 0;
            if (q && sscanf(q + 2, "%d de %d", &a, &b) == 2) { d->ok = a; d->total = b; d->have_result = true; }
        }
    }
    return d->n > 0 && d->have_result;
}

/* Marca de estado: check (ok) o cruz, de "steps" lineas paralelas de grosor, centrada en (cx, cy) con radio r. */
static void ks_mark(SDL_Renderer *ren, float cx, float cy, float r, bool ok, SDL_Color col, int steps)
{
    for (int o = 0; o < steps; o++) {
        float fo = ((float)o - (float)(steps - 1) / 2.0f);
        if (ok) {
            draw_line(ren, cx - 0.55f * r, cy + 0.05f * r + fo, cx - 0.10f * r, cy + 0.50f * r + fo, col);
            draw_line(ren, cx - 0.10f * r, cy + 0.50f * r + fo, cx + 0.60f * r, cy - 0.40f * r + fo, col);
        } else {
            draw_line(ren, cx - 0.45f * r, cy - 0.45f * r + fo, cx + 0.45f * r, cy + 0.45f * r + fo, col);
            draw_line(ren, cx - 0.45f * r, cy + 0.45f * r + fo, cx + 0.45f * r, cy - 0.45f * r + fo, col);
        }
    }
}

static void ks_draw(SDL_Renderer *ren, const KsData *d, float mx, float sub_x,
                    TTF_Font *f_t, TTF_Font *f_m, TTF_Font *f_s, TTF_Font *f_x)
{
    SDL_Color acc = g_theme.accent, alr = g_theme.alert, txt = g_theme.text_light, card = g_theme.row_bg;
    SDL_Color dim = cat_mix(g_theme.bg, txt, 0.65f), track = cat_mix(card, txt, 0.30f);
    bool all_ok = d->total > 0 && d->ok == d->total;
    SDL_Color sc = all_ok ? acc : alr;

    draw_text(ren, f_s, tr("Verificación de Kickstarts · MD5", "Kickstart check · MD5"), dim, sub_x, 62.0f);

    /* Tarjeta resumen */
    float cw = (float)SCREEN_W - 2.0f * mx, cy = 88.0f, ch = 88.0f;
    draw_rounded_rect_filled(ren, mx, cy, cw, ch, 10.0f, card);
    float ix = mx + 16.0f, iy = cy + 14.0f;
    draw_rounded_rect_filled(ren, ix, iy, 44.0f, 44.0f, 22.0f, sc);
    draw_rounded_rect_filled(ren, ix + 2.0f, iy + 2.0f, 40.0f, 40.0f, 20.0f, cat_mix(card, sc, 0.20f));
    ks_mark(ren, ix + 22.0f, iy + 22.0f, 11.0f, all_ok, sc, 3);
    char head[48];
    snprintf(head, sizeof(head), tr("%d de %d correctos", "%d of %d correct"), d->ok, d->total);
    float tx = ix + 44.0f + 14.0f;
    draw_text(ren, f_t, head, txt, tx, cy + 14.0f);
    draw_text(ren, f_s, all_ok ? tr("Todas las Kickstart coinciden con su MD5", "All Kickstarts match their MD5")
                               : tr("Hay Kickstarts incorrectas o ausentes", "Some Kickstarts are wrong or missing"),
              dim, tx, cy + 14.0f + (float)TTF_GetFontHeight(f_t) + 2.0f);
    float bx = mx + 16.0f, by = cy + 68.0f, bw = cw - 32.0f;
    draw_rounded_rect_filled(ren, bx, by, bw, 6.0f, 3.0f, track);
    if (d->total > 0 && d->ok > 0) {
        float fw = bw * (float)d->ok / (float)d->total;
        if (fw < 6.0f) fw = 6.0f;
        draw_rounded_rect_filled(ren, bx, by, fw, 6.0f, 3.0f, acc);
    }

    /* Cuadricula de dos columnas, rellenando primero la izquierda */
    int n = d->n < 12 ? d->n : 12;
    int rpc = (n + 1) / 2;
    if (rpc < 1) rpc = 1;
    const float rh = 30.0f, gap = 8.0f;
    float gw = (cw - gap) / 2.0f, gy0 = cy + ch + 10.0f;
    for (int i = 0; i < n; i++) {
        const KsRow *r = &d->row[i];
        float x = mx + (float)(i / rpc) * (gw + gap), y = gy0 + (float)(i % rpc) * (rh + gap);
        bool good = r->st == 0;
        SDL_Color rc = good ? acc : alr;
        draw_rounded_rect_filled(ren, x, y, gw, rh, 8.0f, card);
        draw_rounded_rect_filled(ren, x + 9.0f, y + 6.0f, 18.0f, 18.0f, 9.0f, rc);
        ks_mark(ren, x + 18.0f, y + 15.0f, 7.5f, good, good ? g_theme.text_on_accent : txt, 2);
        draw_text(ren, f_m, r->ver, good ? txt : alr, x + 34.0f, y + (rh - (float)TTF_GetFontHeight(f_m)) / 2.0f);
        char mdl[20];
        size_t k = 0;
        for (; r->model[k] && k < sizeof(mdl) - 1; k++) mdl[k] = (char)tolower((unsigned char)r->model[k]);
        mdl[k] = '\0';
        if (mdl[0]) {
            float cwid = 0.0f, chgt = 0.0f;
            chip_size(f_s, mdl, &cwid, &chgt);
            draw_chip(ren, f_s, mdl, x + gw - 10.0f - cwid, y + (rh - chgt) / 2.0f, txt, track);
        }
    }

    /* Detalle de los fallos (maximo 2 lineas) bajo la cuadricula */
    float dy = gy0 + (float)rpc * (rh + gap) - gap + 4.0f;
    int shown = 0, bad = 0;
    for (int i = 0; i < d->n; i++) if (d->row[i].st != 0) bad++;
    for (int i = 0; i < d->n && shown < 2; i++) {
        const KsRow *r = &d->row[i];
        if (r->st == 0) continue;
        char ln[96];
        if (shown == 1 && bad > 2) snprintf(ln, sizeof(ln), tr("+%d más con error", "+%d more with errors"), bad - 1);
        else if (r->st == 2) snprintf(ln, sizeof(ln), tr("%s %s: no existe", "%s %s: missing"), r->ver, r->model);
        else snprintf(ln, sizeof(ln), tr("%s %s: esperado %s / obtenido %s", "%s %s: expected %s / got %s"),
                      r->ver, r->model, r->exp, r->got);
        draw_text(ren, f_x, ln, alr, mx, dy + (float)shown * 14.0f);
        shown++;
    }
}

int main(void)
{
    for (;;) {
    bool relaunch_after_retroarch = false;
    bool direct_launch_rom = false;
    char direct_launch_rom_path[400] = "";
    char direct_launch_core_path[256] = "";
    config_load();

    /* SDL 3.4.18 imprime con SDL_Log() cada formato GBM que prueba (nivel info);
     * se silencia la categoria de aplicacion, avisos y errores de SDL siguen saliendo */
    SDL_SetLogPriority(SDL_LOG_CATEGORY_APPLICATION, SDL_LOG_PRIORITY_WARN);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_AUDIO)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    audio_click_init();
    if (!TTF_Init()) {
        fprintf(stderr, "TTF_Init: %s\n", SDL_GetError());
        SDL_Quit(); return 1;
    }

    apply_timezone();

    SDL_Window *win = SDL_CreateWindow("armiga",
        SCREEN_W, SCREEN_H, SDL_WINDOW_FULLSCREEN);
    if (!win) { TTF_Quit(); SDL_Quit(); return 1; }
    apply_refresh_hz(win, 120); /* el launcher va siempre a 120 Hz; REFRESH_HZ es para los juegos */

    SDL_Renderer *ren = SDL_CreateRenderer(win, NULL);
    if (!ren) { SDL_DestroyWindow(win); TTF_Quit(); SDL_Quit(); return 1; }
    SDL_SetRenderVSync(ren, 1);
    g_render_generation++;

    TTF_Font *f_med   = TTF_OpenFont(FONT_PATH, FONT_MED);
    TTF_Font *f_sm    = TTF_OpenFont(FONT_PATH, FONT_SM);
    TTF_Font *f_lg    = TTF_OpenFont(FONT_PATH, FONT_LG);
    TTF_Font *f_xs    = TTF_OpenFont(FONT_PATH, FONT_XS);
    TTF_Font *f_xsm   = TTF_OpenFont(FONT_PATH, FONT_XSM);
    TTF_Font *f_status_bold = TTF_OpenFont(FONT_PATH_BOLD, FONT_STATUSBAR);
    TTF_Font *f_badge = TTF_OpenFont(FONT_PATH_BOLD, FONT_BADGE);
    TTF_Font *f_title = TTF_OpenFont(FONT_PATH_BOLD, 20);
    TTF_Font *f_gmed  = TTF_OpenFont(FONT_PATH_BOLD, 15);
    TTF_Font *f_gsm   = TTF_OpenFont(FONT_PATH_BOLD, 13);
    TTF_Font *f_mnu   = TTF_OpenFont(FONT_PATH_BOLD, 15);
    TTF_Font *f_ftr   = TTF_OpenFont(FONT_PATH_BOLD, 13);
    TTF_Font *f_gset  = TTF_OpenFont(FONT_PATH_BOLD, 14);
    TTF_Font *f_garx  = TTF_OpenFont(FONT_PATH_BOLD, 14);
    TTF_Font *f_gcr   = TTF_OpenFont(FONT_PATH_BOLD, 14);
    TTF_Font *f_gpw   = TTF_OpenFont(FONT_PATH_BOLD, 14);
    TTF_Font *f_gxs   = TTF_OpenFont(FONT_PATH_BOLD, 9);
    TTF_Font *f_gxsm  = TTF_OpenFont(FONT_PATH_BOLD, 11);
    TTF_Font *f_glg   = TTF_OpenFont(FONT_PATH_BOLD, 28);
    if (!f_med || !f_sm || !f_lg || !f_xs || !f_xsm || !f_status_bold) {
        fprintf(stderr, "TTF_OpenFont: %s\n", SDL_GetError());
        SDL_DestroyRenderer(ren); SDL_DestroyWindow(win);
        TTF_Quit(); SDL_Quit(); return 1;
    }

    /* Cargar logo desde array C */
    SDL_Texture *logo_tex = NULL;
    SDL_Surface *logo_surf = SDL_CreateSurface(LOGO_W, LOGO_H, SDL_PIXELFORMAT_RGBA32);
    if (logo_surf) {
        SDL_memcpy(logo_surf->pixels, logo_data, LOGO_W * LOGO_H * 4);
        logo_tex = SDL_CreateTextureFromSurface(ren, logo_surf);
        SDL_DestroySurface(logo_surf);
    }
    /* Iconos monocromos del menu principal (PNG blanco+alfa, recoloreados
     * en tiempo real via SDL_SetTextureColorMod segun seleccion). */
    #define MENU_ICON_COUNT 9
    static const char *MENU_ICON_PATHS[MENU_ICON_COUNT] = {
        "/usr/share/armiga/icons/device-gamepad-2.png",
        "/usr/share/armiga/icons/cloud-download.png",
        "/usr/share/armiga/icons/activity.png",
        "/usr/share/armiga/icons/terminal.png",
        "/usr/share/armiga/icons/settings.png",
        "/usr/share/armiga/icons/power.png",
        "/usr/share/armiga/icons/reboot.png",
        "/usr/share/armiga/icons/device-floppy.png",
        "/usr/share/armiga/icons/photo.png",
    };
    SDL_Texture *menu_icon_tex[MENU_ICON_COUNT] = {0};
    for (int mi = 0; mi < MENU_ICON_COUNT; mi++) {
        menu_icon_tex[mi] = IMG_LoadTexture(ren, MENU_ICON_PATHS[mi]);
        if (menu_icon_tex[mi]) SDL_SetTextureScaleMode(menu_icon_tex[mi], SDL_SCALEMODE_LINEAR);
    }
    /* Iconos de la barra de estado (wifi, bateria) */
    SDL_Texture *wifi_icon_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/wifi.png");
    if (wifi_icon_tex) SDL_SetTextureScaleMode(wifi_icon_tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *bt_icon_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/bluetooth.png");
    if (bt_icon_tex) SDL_SetTextureScaleMode(bt_icon_tex, SDL_SCALEMODE_LINEAR);
    /* 5 niveles de icono de bateria (Tabler battery/-1/-2/-3/-4), elegidos
     * dinamicamente segun el porcentaje real en vez de un icono fijo. */
    SDL_Texture *battery_icon_levels[5];
    battery_icon_levels[0] = IMG_LoadTexture(ren, "/usr/share/armiga/icons/battery.png");
    battery_icon_levels[1] = IMG_LoadTexture(ren, "/usr/share/armiga/icons/battery-1.png");
    battery_icon_levels[2] = IMG_LoadTexture(ren, "/usr/share/armiga/icons/battery-2.png");
    battery_icon_levels[3] = IMG_LoadTexture(ren, "/usr/share/armiga/icons/battery-3.png");
    battery_icon_levels[4] = IMG_LoadTexture(ren, "/usr/share/armiga/icons/battery-4.png");
    for (int bi = 0; bi < 5; bi++) {
        if (battery_icon_levels[bi]) SDL_SetTextureScaleMode(battery_icon_levels[bi], SDL_SCALEMODE_LINEAR);
    }
    SDL_Texture *battery_icon_tex = battery_icon_levels[4]; /* valor inicial, se reasigna cada refresco de status */
    s_battery_charging_icon_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/battery-charging-2.png");
    if (s_battery_charging_icon_tex) SDL_SetTextureScaleMode(s_battery_charging_icon_tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *perf_bolt_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/perf-bolt.png");
    if (perf_bolt_tex) SDL_SetTextureScaleMode(perf_bolt_tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *update_badge_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/update-badge.png");
    if (update_badge_tex) SDL_SetTextureScaleMode(update_badge_tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *perf_scale_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/perf-scale.png");
    if (perf_scale_tex) SDL_SetTextureScaleMode(perf_scale_tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *perf_battery_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/perf-battery.png");
    if (perf_battery_tex) SDL_SetTextureScaleMode(perf_battery_tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *arexx_icon_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/script.png");
    if (arexx_icon_tex) SDL_SetTextureScaleMode(arexx_icon_tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *update_icon_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/arrow-big-up-lines.png");
    SDL_Texture *volume_icon_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/volume.png");
    SDL_Texture *brightness_icon_tex = IMG_LoadTexture(ren, "/usr/share/armiga/icons/brightness.png");
    if (update_icon_tex) SDL_SetTextureScaleMode(update_icon_tex, SDL_SCALEMODE_LINEAR);

    /* Leer versiones */
    char s_kernel[32], s_mesa[32], s_retroarch[32], s_sdl3[32], s_puae_core[32], s_build_date[24], s_version[32], s_build_number[16];
    read_release(s_kernel, s_mesa, s_retroarch, s_sdl3, s_puae_core, s_build_date, s_version, s_build_number);

    /* Joystick */
    SDL_Joystick *joy = NULL;
    int nj = 0;
    SDL_JoystickID *jids = SDL_GetJoysticks(&nj);
    if (jids && nj > 0) joy = SDL_OpenJoystick(jids[0]);
    SDL_free(jids);

    static int selected = 0; /* se conserva al volver de RetroArch */
    float menu_cursor_y = -1.0f; /* -1 = sin inicializar, se fija en el primer frame de STATE_MENU */
    Uint64 menu_lerp_last_time = SDL_GetTicksNS();
    float settings_cursor_y = -1.0f;
    Uint64 settings_lerp_last_time = SDL_GetTicksNS();
    float wifi_cursor_y = -1.0f;
    Uint64 wifi_lerp_last_time = SDL_GetTicksNS();
    float bkm_cursor_y = -1.0f;
    Uint64 bkm_lerp_last_time = SDL_GetTicksNS();
    float bkl_cursor_y = -1.0f;
    Uint64 bkl_lerp_last_time = SDL_GetTicksNS();
    float led_cursor_y = -1.0f;
    Uint64 led_lerp_last_time = SDL_GetTicksNS();
    float tz_cursor_y = -1.0f;
    char tz_preview_buf[8] = "--:--";
    int tz_preview_last_sel = -1;
    Uint64 tz_preview_last_time = 0;
    Uint64 tz_lerp_last_time = SDL_GetTicksNS();
    float dim_cursor_y = -1.0f;
    Uint64 dim_lerp_last_time = SDL_GetTicksNS();
    Uint64 perf_lerp_last_time = SDL_GetTicksNS();
    float bt_cursor_y = -1.0f;
    Uint64 bt_lerp_last_time = SDL_GetTicksNS();
    int dev_selected = 0;
    ArexxScript arexx_scripts[AREXX_MAX_SCRIPTS];
    int arexx_count = 0;
    int arexx_selected = 0;
    int arexx_md5_cached_for = -1;
    char arexx_md5[40] = "";
    /* Pauta 4: cache de wrap de descripcion ARexx, evita recalcular
     * TTF_GetStringSize palabra a palabra en cada frame si la seleccion
     * y el idioma no han cambiado. */
    int arexx_desc_cached_for = -1;
    int arexx_desc_cached_lang = -1;
    int arexx_desc_lines_cached = 0;
    float arexx_desc_max_line_w_cached = 0.0f;
    /* Cache de wrap de descripciones de perfil (Maximum/Balanced/Battery):
     * contenido fijo, solo depende del idioma, no de la seleccion. */
    char *arexx_output = NULL;
    size_t arexx_output_len = 0;
    size_t arexx_output_cap = 0;
    int arexx_scroll = 0;
    int arexx_user_scrolled = 0;
    /* Cache del parseo de arexx_output en lineas: antes se hacia
     * malloc+strtok en CADA frame mientras esta pantalla esta visible,
     * incluso si el output no habia cambiado desde el frame anterior.
     * Se re-parsea solo si arexx_output_len cambio. */
    typedef struct { char text[300]; int src; } ArxrWrapSeg;
    char **arxr_cached_lines = NULL;
    ArxrWrapSeg *arxr_cached_wrap = NULL; /* lineas envueltas por ancho, cada una con indice a su linea logica origen (para el color) */
    int arxr_cached_wrap_n = 0;
    char *arxr_cached_tmp = NULL;
    int arxr_cached_nlines = 0;
    size_t arxr_cached_len = (size_t)-1; /* invalido a proposito: fuerza el primer parseo */
    Uint64 arxr_scroll_next_tick = 0; /* controla la velocidad del scroll continuo mientras se mantiene pulsado */
    #define ARXR_SCROLL_REPEAT_MS 40
    bool show_fps_counter = false;
    int fps_frame_count = 0;
    float fps_display = 0.0f;
    Uint64 fps_last_update = SDL_GetTicksNS();
    int confirm_target = DEV_ACTION_REBOOT; /* cual de los dos confirm. */
    int power_popup_selected = 0; /* 0=Apagar, 1=Reiniciar, solo para MENU_ACTION_POWER */
    AppState confirm_return_state = STATE_DEVMODE;
    char confirm_backup_filename[64] = "";
    int settings_selected = 0;
    int backup_selected = 0;
    Uint64 backup_msg_until = 0;
    char backup_created_name[64] = "";
    bool backup_creating = false;      /* R01: en curso, mostrar "Generando..." */
    bool backup_create_frame_shown = false; /* deja repintar antes de bloquear */
    #define BACKUP_LIST_MAX BACKUP_MAX
    char backup_list[BACKUP_LIST_MAX][64];
    int backup_count = 0;
    int backup_list_selected = 0;
    char last_game_name[96] = "";
    char last_game_rom_path[400] = "";
    char last_game_core_path[256] = "";
    char last_game_source[16] = "";
    bool has_last_game = get_last_played_game(last_game_name, sizeof(last_game_name),
                                               last_game_rom_path, sizeof(last_game_rom_path),
                                               last_game_core_path, sizeof(last_game_core_path));
    char last_game_time[48] = "";
    if (has_last_game) {
        extract_rom_source_label(last_game_rom_path, last_game_source, sizeof(last_game_source));
        unsigned long pt = playtime_get(last_game_rom_path, 0);
        if (pt >= 3600)
            snprintf(last_game_time, sizeof(last_game_time), "%luH %02luM %02luS",
                     pt / 3600, (pt % 3600) / 60, pt % 60);
        else if (pt >= 60)
            snprintf(last_game_time, sizeof(last_game_time), "%luM %02luS", pt / 60, pt % 60);
        else if (pt > 0)
            snprintf(last_game_time, sizeof(last_game_time), "%luS", pt);
    }
    int total_roms = count_roms_recursive("/media/amiga_data/roms");
    int games_selected = 0;
    bool games_scan_running = false;
    int games_pt_idx = -1;
    char games_pt_str[24] = "";
    char wifi_ssid[64] = "";
    char wifi_password[64] = "";
    int wifi_field_selected = 0;
    bool wifi_show_password = false;
    int led_selected = 0; /* 0,1,2 = R,G,B derecho; 3,4,5 = R,G,B izquierdo; 6 = Brillo */
    #define LED_SLIDER_COUNT 7
    int led_r_right = 0, led_g_right = 0, led_b_right = 0;
    int led_r_left = 0, led_g_left = 0, led_b_left = 0;
    int led_brightness = 128;
    read_led_conf(&led_r_right, &led_g_right, &led_b_right,
                  &led_r_left, &led_g_left, &led_b_left, &led_brightness);
    send_led_payload(led_brightness, led_r_right, led_g_right, led_b_right,
                      led_r_left, led_g_left, led_b_left);
    Uint64 led_repeat_next = 0;
    int led_repeat_dir = 0; /* -1 izq, +1 der, 0 ninguno */
    char timezone_current[64] = "UTC";
    int timezone_selected = 0;
    int perf_selected = g_cfg.perf_profile;
    read_current_tz(timezone_current, sizeof(timezone_current));
    for (int i = 0; i < TIMEZONE_LIST_COUNT; i++) {
        if (!strcmp(TIMEZONE_LIST[i].tz_name, timezone_current)) {
            timezone_selected = i;
            break;
        }
    }
    int dim_timeout_sec = 0;
    int dim_percent = 20;
    read_dim_config(&dim_timeout_sec, &dim_percent);
    int dim_timeout_selected = 0;
    for (int i = 0; i < DIM_TIMEOUT_COUNT; i++) {
        if (DIM_TIMEOUT_OPTIONS[i] == dim_timeout_sec) { dim_timeout_selected = i; break; }
    }
    int dim_field_selected = 0; /* 0 = tiempo, 1 = porcentaje */
    int brightness_pct = read_brightness_config();
    write_brightness((int)((int64_t)2499 * brightness_pct / 100));
    int gamma_off = g_cfg.gamma_offset;
    int calib_row = 0;
    if (gamma_off != 0) panel_gamma_apply(gamma_off);
    /* Un cambio de modo reinicia el panel y borra la gamma: reaplicarla despues. */
    Uint64 gamma_reapply_until = gamma_off != 0 ? SDL_GetTicks() + 1500 : 0;
    Uint64 gamma_reapply_next = 0;
    apply_perf_profile(perf_selected);
    int dim_max_brightness = read_max_brightness();
    int ssh_enabled = g_cfg.ssh_enabled; /* aplicado ya por S51ssh-toggle en boot, solo reflejar estado en UI */
    int refresh_hz = read_refresh_hz(); /* aplicado ya al crear la ventana, solo reflejar estado en UI */
    int samba_enabled = read_samba_enabled(); /* aplicado ya por S92samba-toggle en boot, solo reflejar estado en UI */
    int bt_enabled = read_bt_enabled(); /* aplicado ya por S41bluetooth-toggle en boot, solo reflejar estado en UI */
    int wifi_enabled = read_wifi_enabled(); /* aplicado ya por S41wifi-toggle en boot, solo reflejar estado en UI */
    int theme_selected = read_theme_index();
    g_theme = THEMES[theme_selected];
    s_click_sound_enabled = read_click_sound_enabled() ? true : false;
    int bt_selected = 0; /* cursor en lista de dispositivos escaneados */
    BTDevice bt_devices[BT_MAX_DEVICES];
    int bt_device_count = 0;
    bool bt_scanning = false;
    Uint64 bt_scan_start = 0;
    Uint64 bt_light_check_trigger = 0;
    Uint64 bt_last_poll = 0;
    bool bt_connecting = false;
    Uint64 bt_connect_start = 0;
    char bt_connect_status[64] = "";
    char bt_connected_mac[18] = "";
    char bt_connected_name[64] = "";
    char bt_connect_target_mac[18] = "";
    int dim_saved_brightness = -1; /* brillo del usuario antes de atenuar, -1 = no atenuado */
    bool dim_active = false;
    bool led_dimmed = false;
    Uint64 led_lowbat_timer = 0;
    Uint64 last_input_ticks = SDL_GetTicks();
    char kb_buffer[64] = "";
    int  kb_row = 0;
    int  kb_col = 0;
    int  kb_prev_col = 0; /* columna recordada al entrar en una fila de 1 elemento (barra espaciadora) */
    int  kb_mode = KB_MODE_LOWER;
    AppState kb_return_state = STATE_WIFI_CONFIG;
    AppState state = STATE_MENU;
    AppState prev_state = STATE_MENU;
    int menu_axis_prev = 0; /* reset al re-entrar a STATE_MENU, evita movimiento fantasma (B05) */
    int gl_hat_dir = 0;     /* D-pad fisico mantenido en la lista: -1 arriba, +1 abajo */
    int gl_hold_dir = 0;    /* direccion en autorepetido (D-pad o stick) */
    Uint64 gl_hold_next = 0;
    Uint64 gl_hold_t0 = 0;  /* inicio de la autorepeticion, para acelerar */
    int stick_x_prev = 0; /* idem eje X, solo se traduce en STATE_KEYBOARD */
    int stick_axis_prev = 0; /* debounce del eje Y del stick izq. traducido a HAT en pantallas fuera de STATE_MENU */
    ExecRequest exec_req = EXEC_NONE;
    int action   = ACTION_NONE;
    if (s_return_to_catalog) {
        s_return_to_catalog = false;
        s_letter_until = 0; /* SDL_Quit() reinicia los ticks */
        state = STATE_GAME_LIST;
        prev_state = state;
        games_selected = 0;
        games_pt_idx = -1;
        games_pt_str[0] = '\0';
        cover_reset();
        (void)catalog_scan_poll();
        catalog_load();
        for (int gi = 0; gi < g_games_n; gi++)
            if (strcmp(g_games[gi].path, s_return_rom) == 0) { games_selected = gi; break; }
        catalog_scan_start();
        games_scan_running = (s_catalog_pid > 0);
    }
    bool running = true;
    SDL_Event ev;

    Uint64 devmode_hold_start = 0; /* 0 = combo no presionado */
    bool devmode_combo_held = false;
    bool screenshot_combo_held = false; /* edge-detect SELECT+R2, evita retrigger sin bloquear */
    Uint64 screenshot_flash_until = 0; /* ms hasta cuando mostrar flash */
    int volume_pct = read_volume_config();   /* volumen guardado, aplicado a ALSA al arrancar */
    write_volume_pct(volume_pct);
    Uint64 volume_popup_until = 0;           /* ms hasta cuando mostrar el popup de volumen */
    Uint64 brightness_popup_until = 0;       /* ms hasta cuando mostrar el popup de brillo */
    bool screenshot_capture_pending = false; /* diferir captura al final del frame */
    pid_t diag_pid = 0;                      /* armiga-diag en curso (0 = ninguno) */
    Uint64 diag_msg_until = 0;               /* ms hasta cuando mostrar el resultado del informe */
    bool diag_msg_ok = false;
    char diag_msg[96] = "";                  /* nombre del informe generado */

    char dev_ip[32]     = "sin red";
    char dev_uptime[16] = "--";
    char dev_ram[24]    = "--";
    Uint64 dev_last_temp_sample = 0;
    int dev_cpu_cur_freq = 0;
    int dev_cpu_max_freq = 0;
    read_sysfs_int("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", &dev_cpu_max_freq);

    char sysinfo_disk_data[32] = "--";
    char sysinfo_disk_root[32] = "--";
    char menu_disk_free[32]    = "--";
    char dash_cpu_temp[16]     = "--";
    char dash_cpu_load[16]     = "--";
    char dash_ram[32]          = "--";
    Uint64 last_menu_refresh   = 0;
    Uint64 last_cpu_temp_sample = 0;
    char sysinfo_temp[16]      = "--";
    char sysinfo_cpu_usage[8]  = "--";
    int  sysinfo_cpu_pct       = 0;
    int  sysinfo_temp_pct      = 0; /* thermal_zone2 (cpu-thermal), para la barra de temperatura en STATE_SYSINFO */
    int  sysinfo_ram_pct       = 0;
    int  sysinfo_disk_root_pct = 0;
    int  sysinfo_disk_data_pct = 0;
    char sysinfo_data_free_str[32] = "--";
    char sysinfo_loadavg[32]   = "--";
    char sysinfo_wifi_sig[32]  = "--";
    int  sysinfo_wifi_pct      = -1;
    char sysinfo_mac[24]       = "--";
    char sysinfo_build[32]     = "--";
    Uint64 last_sysinfo_update = 0;
    /* Variables de actualización OTA */
    UpdatePhase update_phase   = UPD_CHECKING;
    bool  update_checked       = false;
    bool  upd_check_frame_shown = false; /* R01: deja repintar "Comprobando..." antes de bloquear */
    bool  upd_verify_dl_started = false; /* fase VERIFYING: descarga async del .sha256 ya lanzada */
    char  upd_new_ver[32]      = "";
    char  upd_dl_url[512]      = "";
    char  upd_sha_url[512]     = "";
    char  upd_msg[128]         = "";
    float upd_progress         = 0.0f;
    /* Check de actualizacion en background (independiente de STATE_UPDATE),
     * para mostrar un indicador visual en el menu principal si hay
     * una version nueva disponible, sin que el usuario tenga que entrar
     * al submenu de Actualizacion de sistema. */
    bool   bg_update_checked    = false;
    bool   bg_update_available  = false;
    pid_t  s_bgcheck_pid        = -1;
    Uint64 bg_check_start_delay = 0; /* se fija al primer frame */
    char   bg_new_ver[32]       = "";
    char   bg_dl_url[512]       = "";
    char   bg_sha_url[512]      = "";
    Uint64 upd_check_start     = 0;


    char status_time[8] = "--:--";
    bool status_wifi_up = false;
    bool status_bt_up = false;
    int  status_battery = -1;
    Uint64 last_status_update = 0;
    Uint64 last_bt_check_trigger = 0;
    Uint64 last_bt_connected_poll = 0;
    bool brightness_save_pending = false;
    Uint64 brightness_save_pending_since = 0;
    bool volume_save_pending = false;
    Uint64 volume_save_pending_since = 0;
    char rt_bt_applied_mac[18] = "";
    bool rt_bt_applied_init = false;

    SDL_Color c_bg      = g_theme.bg;
    SDL_Color c_green   = g_theme.text_light;
    SDL_Color c_dkgreen = g_theme.text_light;
    SDL_Color c_white   = COL_WHITE;
    SDL_Color c_gray    = g_theme.text_light;
    SDL_Color c_selbg   = g_theme.accent;

    /* Layout */
    float mx     = 20.0f;
    float mw     = 390.0f;
    float sep_x  = 440.0f;
    float rx      = 400.0f;
    float rx_max_w = SCREEN_W - rx - 15.0f;
    float menu_y0 = 130.0f;
    float item_h  = 34.0f;

    while (running) {
        if (gamma_reapply_until) {
            Uint64 gt = SDL_GetTicks();
            if (gt >= gamma_reapply_until) {
                gamma_reapply_until = 0;
            } else if (gt >= gamma_reapply_next) {
                gamma_reapply_next = gt + 100;
                if (gamma_off != 0) panel_gamma_apply(gamma_off);
            }
        }
        /* Resincroniza las variables "maestras" de color con g_theme cada
         * frame: se declararon una sola vez arriba (antes del bucle), asi
         * que un cambio de tema en caliente (STATE_THEME_CONFIG) no las
         * actualizaria sin esto. Coste despreciable (5 copias de struct). */
        c_bg      = g_theme.bg;
        c_green   = g_theme.text_light;
        c_dkgreen = g_theme.text_light;
        c_gray    = g_theme.text_light;
        c_selbg   = g_theme.accent;
        bool back_pressed = false;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && ev.jbutton.button == BTN_SDL_B)
                back_pressed = true;
            if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN ||
                ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION || ev.type == SDL_EVENT_JOYSTICK_AXIS_MOTION) {
                last_input_ticks = SDL_GetTicks();
                if (dim_active) {
                    write_brightness(dim_saved_brightness);
                    dim_active = false;
                    /* Restaura el perfil de rendimiento real del usuario
                     * (governor + GPU + boost), no un governor fijo — antes
                     * dejaba siempre schedutil aunque el usuario tuviera
                     * Maximum Performance activo antes de atenuar. */
                    apply_perf_profile(perf_selected);
                }
            }
            if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION)
                gl_hat_dir = (ev.jhat.value & SDL_HAT_UP) ? -1 :
                             (ev.jhat.value & SDL_HAT_DOWN) ? 1 : 0;
            /* Traduce el eje Y del stick izquierdo a eventos HAT sinteticos,
             * para que cualquier pantalla que ya escucha
             * SDL_EVENT_JOYSTICK_HAT_MOTION (D-pad) responda tambien al
             * stick. STATE_MENU ya tiene su propio manejo de eje
             * (menu_axis_prev, mas arriba) y queda excluido para no
             * duplicar el movimiento. */
            if (state != STATE_MENU && ev.type == SDL_EVENT_JOYSTICK_AXIS_MOTION &&
                ev.jaxis.axis == 1) {
                int v = ev.jaxis.value;
                int zone = (v < -16000) ? -1 : (v > 16000) ? 1 : 0;
                if (zone != stick_axis_prev && zone != 0) {
                    ev.type = SDL_EVENT_JOYSTICK_HAT_MOTION;
                    ev.jhat.value = (zone == -1) ? SDL_HAT_UP : SDL_HAT_DOWN;
                }
                stick_axis_prev = zone;
            }
            if (ev.type == SDL_EVENT_JOYSTICK_AXIS_MOTION && ev.jaxis.axis == 0) {
                int v = ev.jaxis.value;
                int zone = (v < -16000) ? -1 : (v > 16000) ? 1 : 0;
                if (state == STATE_KEYBOARD && zone != stick_x_prev && zone != 0) {
                    ev.type = SDL_EVENT_JOYSTICK_HAT_MOTION;
                    ev.jhat.value = (zone == -1) ? SDL_HAT_LEFT : SDL_HAT_RIGHT;
                }
                stick_x_prev = zone;
            }

            /* Atajo global: botones fisicos de volumen (gpio-keys-volume,
             * KEY_VOLUMEUP/DOWN) ajustan volumen ALSA desde cualquier
             * pantalla del launcher y muestran un popup temporal. No se
             * excluye ningun estado: a diferencia de brillo, ninguna
             * pantalla usa estas teclas para otra cosa. */
            if (ev.type == SDL_EVENT_KEY_DOWN &&
                (ev.key.key == SDLK_VOLUMEUP || ev.key.key == SDLK_VOLUMEDOWN) &&
                !(joy && SDL_GetJoystickButton(joy, BTN_SDL_MODE))) {
                volume_pct += (ev.key.key == SDLK_VOLUMEUP) ? 5 : -5;
                if (volume_pct < 0) volume_pct = 0;
                if (volume_pct > 100) volume_pct = 100;
                write_volume_pct(volume_pct);
                /* Diferido: guardar (con fsync) solo tras 400ms sin nuevas
                 * pulsaciones. El volumen neutro de RetroArch ya se fija en
                 * el hijo justo antes de lanzarlo, no hace falta en cada
                 * pulsacion. */
                volume_save_pending = true;
                volume_save_pending_since = SDL_GetTicks();
                volume_popup_until = SDL_GetTicks() + 1500;
            }

            /* Atajo global: MODE + Volumen +/- ajusta brillo desde
             * cualquier pantalla, salvo dentro de STATE_BRIGHTNESS_CONFIG
             * (donde el D-pad ya tiene su propio uso LEFT/RIGHT). */
            if (state != STATE_BRIGHTNESS_CONFIG &&
                ev.type == SDL_EVENT_KEY_DOWN &&
                (ev.key.key == SDLK_VOLUMEUP || ev.key.key == SDLK_VOLUMEDOWN) &&
                joy && SDL_GetJoystickButton(joy, BTN_SDL_MODE)) {
                int brightness_delta = 0;
                if (ev.key.key == SDLK_VOLUMEUP)   brightness_delta = +5;
                if (ev.key.key == SDLK_VOLUMEDOWN) brightness_delta = -5;
                if (brightness_delta != 0) {
                    brightness_pct += brightness_delta;
                    if (brightness_pct < 5)   brightness_pct = 5;
                    if (brightness_pct > 100) brightness_pct = 100;
                    write_brightness((int)((int64_t)2499 * brightness_pct / 100));
                    /* Diferido: guardar (con fsync) solo tras 400ms sin
                     * nuevas pulsaciones, no en cada pulsacion individual. */
                    brightness_save_pending = true;
                    brightness_save_pending_since = SDL_GetTicks();
                    brightness_popup_until = SDL_GetTicks() + 1500;
                    continue;
                }
            }
            if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE) {
                if (state == STATE_MENU) running = false;
                else if (state == STATE_CONFIRM) state = STATE_DEVMODE;
                else if (state == STATE_DEVMODE) state = STATE_MENU;
                else if (state == STATE_SYSINFO) state = STATE_MENU;
                else if (state == STATE_CONTROLLER_TEST) state = STATE_SETTINGS;
                else if (state == STATE_UPDATE) { if (update_phase != UPD_DOWNLOADING && update_phase != UPD_CONFIRM) state = STATE_MENU; }
                else if (state == STATE_SETTINGS) state = STATE_MENU;
            }

            if (state == STATE_MENU) {
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_L1 &&
                    !(joy && SDL_GetJoystickButton(joy, BTN_SDL_SELECT) &&
                             SDL_GetJoystickButton(joy, BTN_SDL_START))) {
                    current_lang = (current_lang == LANG_ES) ? LANG_EN : LANG_ES;
                    save_lang_config();
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B &&
                    joy && SDL_GetJoystickButton(joy, BTN_SDL_MODE)) {
                    s_click_sound_enabled = !s_click_sound_enabled;
                    save_click_sound_enabled(s_click_sound_enabled ? 1 : 0);
                }
                /* MODE+START: restart launcher only (clean exit, inittab
                 * respawn relaunches armiga-launcher automatically). */
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_START &&
                    joy && SDL_GetJoystickButton(joy, BTN_SDL_MODE)) {
                    running = false;
                }
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        selected = (selected - 1 + MENU_COUNT) % MENU_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        selected = (selected + 1) % MENU_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_RETURN)
                        action = MENU_ACTIONS[selected];
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        selected = (selected - 1 + MENU_COUNT) % MENU_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        selected = (selected + 1) % MENU_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_AXIS_MOTION &&
                    ev.jaxis.axis == 1) {
                    int v = ev.jaxis.value;
                    int zone = (v < -16000) ? -1 : (v > 16000) ? 1 : 0;
                    if (zone != menu_axis_prev) {
                        if (zone == -1)
                            selected = (selected - 1 + MENU_COUNT) % MENU_COUNT;
                        else if (zone == 1)
                            selected = (selected + 1) % MENU_COUNT;
                        if (zone != 0) play_ui_click();
                        menu_axis_prev = zone;
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A)
                    action = MENU_ACTIONS[selected];
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_X &&
                    selected == 0 && has_last_game && last_game_rom_path[0]) {
                    play_ui_click();
                    safe_copy(direct_launch_rom_path, last_game_rom_path, sizeof(direct_launch_rom_path));
                    safe_copy(direct_launch_core_path, last_game_core_path, sizeof(direct_launch_core_path));
                    direct_launch_rom = true;
                    relaunch_after_retroarch = true;
                    running = false;
                }
            }
            else if (state == STATE_DEVMODE) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        dev_selected = (dev_selected - 1 + DEV_MENU_COUNT) % DEV_MENU_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        dev_selected = (dev_selected + 1) % DEV_MENU_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        dev_selected = (dev_selected - 1 + DEV_MENU_COUNT) % DEV_MENU_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        dev_selected = (dev_selected + 1) % DEV_MENU_COUNT;
                        play_ui_click();
                    }
                }
                if ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_RETURN) ||
                    (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                     ev.jbutton.button == BTN_SDL_A)) {
                    if (dev_selected == DEV_ACTION_TERMINAL) {
                        running = false;
                        exec_req = EXEC_DEV_TERMINAL;
                    } else if (dev_selected == DEV_ACTION_BTOP) {
                        running = false;
                        exec_req = EXEC_DEV_BTOP;
                    } else if (dev_selected == DEV_ACTION_REBOOT) {
                        confirm_target = DEV_ACTION_REBOOT;
                        state = STATE_CONFIRM;
                    } else if (dev_selected == DEV_ACTION_SHUTDOWN) {
                        confirm_target = DEV_ACTION_SHUTDOWN;
                        state = STATE_CONFIRM;
                    } else if (dev_selected == DEV_ACTION_FPS_TOGGLE) {
                        show_fps_counter = !show_fps_counter;
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_MENU;
            }
            else if (state == STATE_SETTINGS) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        settings_selected = (settings_selected - 1 + SETTINGS_MENU_COUNT) % SETTINGS_MENU_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        settings_selected = (settings_selected + 1) % SETTINGS_MENU_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        settings_selected = (settings_selected - 1 + SETTINGS_MENU_COUNT) % SETTINGS_MENU_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        settings_selected = (settings_selected + 1) % SETTINGS_MENU_COUNT;
                        play_ui_click();
                    }
                }
                bool settings_trigger_action =
                    (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_RETURN) ||
                    (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && ev.jbutton.button == BTN_SDL_A);
                if (settings_trigger_action) {
                    switch (settings_selected) {
                        case 0:
                            read_wifi_conf(wifi_ssid, sizeof(wifi_ssid), wifi_password, sizeof(wifi_password));
                            wifi_field_selected = 0;
                            wifi_show_password = false;
                            state = STATE_WIFI_CONFIG;
                            break;
                        case 1:
                            backup_selected = 0;
                            state = STATE_BACKUP_MENU;
                            break;
                        case 2:
                            led_selected = 0;
                            state = STATE_LED_CONFIG;
                            break;
                        case 3:
                            state = STATE_TIMEZONE_CONFIG;
                            break;
                        case 4:
                            dim_field_selected = 0;
                            state = STATE_SCREENDIM_CONFIG;
                            break;
                        case 5:
                            calib_row = 0;
                            state = STATE_BRIGHTNESS_CONFIG;
                            break;
                        case 6:
                            ssh_enabled = !ssh_enabled;
                            save_ssh_enabled(ssh_enabled);
                            apply_ssh_enabled(ssh_enabled);
                            break;
                        case 7:
                            samba_enabled = !samba_enabled;
                            save_samba_enabled(samba_enabled);
                            apply_samba_enabled(samba_enabled);
                            break;
                        case 8:
                            state = STATE_PERF_CONFIG;
                            break;
                        case 9:
                            bt_selected = 0;
                            bt_device_count = 0;
                            bt_connect_status[0] = 0;
                            read_bt_connected(bt_connected_mac, sizeof(bt_connected_mac), bt_connected_name, sizeof(bt_connected_name));
                            if (bt_connected_mac[0]) set_retroarch_audio_device(bt_connected_mac);
                            if (bt_enabled) {
                                bt_scanning = true;
                                bt_scan_start = SDL_GetTicks();
                                system("armiga-bt-scan >/dev/null 2>&1 &");
                            }
                            state = STATE_BLUETOOTH_CONFIG;
                            break;
                        case 10:
                            refresh_hz = next_refresh_hz(win, refresh_hz);
                            gamma_reapply_until = SDL_GetTicks() + 1500;
                            gamma_reapply_next = 0;
                            save_refresh_hz(refresh_hz);
                            set_retroarch_refresh_rate(refresh_hz);
                            break;
                        case 11:
                            confirm_target = SETTINGS_ACTION_FACTORY_RESET;
                            confirm_return_state = STATE_SETTINGS;
                            state = STATE_CONFIRM;
                            break;
                        case SETTINGS_ITEM_CONTROLLER_TEST:
                            state = STATE_CONTROLLER_TEST;
                            break;
                        case SETTINGS_ITEM_THEME:
                            theme_selected = read_theme_index();
                            state = STATE_THEME_CONFIG;
                            break;
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_MENU;
            }
            else if (state == STATE_BRIGHTNESS_CONFIG) {
                int brightness_pct_prev = brightness_pct;
                int gamma_prev = gamma_off;
                const bool gam_ok = panel_gamma_supported();
                int adj = 0, rowmv = 0;
                bool do_apply = false, do_cancel = false, do_reset = false;
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_LEFT) adj = -1;
                    if (ev.key.key == SDLK_RIGHT) adj = 1;
                    if (ev.key.key == SDLK_UP) rowmv = -1;
                    if (ev.key.key == SDLK_DOWN) rowmv = 1;
                    if (ev.key.key == SDLK_RETURN) do_apply = true;
                    if (ev.key.key == SDLK_ESCAPE) do_cancel = true;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_LEFT) adj = -1;
                    else if (ev.jhat.value == SDL_HAT_RIGHT) adj = 1;
                    else if (ev.jhat.value == SDL_HAT_UP) rowmv = -1;
                    else if (ev.jhat.value == SDL_HAT_DOWN) rowmv = 1;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN) {
                    if (ev.jbutton.button == BTN_SDL_A) do_apply = true;
                    if (ev.jbutton.button == BTN_SDL_B) do_cancel = true;
                    if (ev.jbutton.button == BTN_SDL_X) do_reset = true;
                }
                if (rowmv != 0 && gam_ok) calib_row = 1 - calib_row;
                if (!gam_ok) calib_row = 0;
                if (adj != 0) {
                    if (calib_row == 0) {
                        brightness_pct += adj * 5;
                        if (brightness_pct < 5) brightness_pct = 5;
                        if (brightness_pct > 100) brightness_pct = 100;
                    } else {
                        gamma_off += adj * GAMMA_STEP;
                        if (gamma_off < -GAMMA_MAX) gamma_off = -GAMMA_MAX;
                        if (gamma_off > GAMMA_MAX) gamma_off = GAMMA_MAX;
                    }
                }
                if (do_reset) {
                    if (calib_row == 0) brightness_pct = 80;
                    else gamma_off = 0;
                }
                if (do_apply) {
                    save_brightness_config(brightness_pct);
                    save_gamma_config(gamma_off);
                    state = STATE_SETTINGS;
                }
                if (do_cancel) {
                    brightness_pct = read_brightness_config();
                    gamma_off = g_cfg.gamma_offset;
                    state = STATE_SETTINGS;
                }
                if (brightness_pct != brightness_pct_prev)
                    write_brightness((int)((int64_t)2499 * brightness_pct / 100));
                if (gamma_off != gamma_prev)
                    panel_gamma_apply(gamma_off);
            }
            else if (state == STATE_PERF_CONFIG) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP || ev.key.key == SDLK_LEFT) {
                        perf_selected = (perf_selected - 1 + 3) % 3;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN || ev.key.key == SDLK_RIGHT) {
                        perf_selected = (perf_selected + 1) % 3;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_RETURN) {
                        save_perf_profile(perf_selected);
                        apply_perf_profile(perf_selected);
                        state = STATE_SETTINGS;
                    }
                    if (ev.key.key == SDLK_ESCAPE) {
                        perf_selected = g_cfg.perf_profile;
                        state = STATE_SETTINGS;
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP || ev.jhat.value == SDL_HAT_LEFT) {
                        perf_selected = (perf_selected - 1 + 3) % 3;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN || ev.jhat.value == SDL_HAT_RIGHT) {
                        perf_selected = (perf_selected + 1) % 3;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A) {
                    save_perf_profile(perf_selected);
                    apply_perf_profile(perf_selected);
                    state = STATE_SETTINGS;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B) {
                    perf_selected = g_cfg.perf_profile;
                    state = STATE_SETTINGS;
                }
            }
            else if (state == STATE_THEME_CONFIG) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        theme_selected = (theme_selected - 1 + THEME_COUNT) % THEME_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        theme_selected = (theme_selected + 1) % THEME_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_RETURN) {
                        save_theme_index(theme_selected);
                        g_theme = THEMES[theme_selected];
                        state = STATE_SETTINGS;
                    }
                    if (ev.key.key == SDLK_ESCAPE) {
                        theme_selected = read_theme_index();
                        state = STATE_SETTINGS;
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        theme_selected = (theme_selected - 1 + THEME_COUNT) % THEME_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        theme_selected = (theme_selected + 1) % THEME_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A) {
                    save_theme_index(theme_selected);
                    g_theme = THEMES[theme_selected];
                    state = STATE_SETTINGS;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B) {
                    theme_selected = read_theme_index();
                    state = STATE_SETTINGS;
                }
            }
            else if (state == STATE_GAME_LIST) {
                int gn = g_games_n;
                bool g_launch = false;
                if (s_del_path[0]) {
                    /* Confirmacion: [B] fisico borra, [A] cancela */
                    if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && ev.jbutton.button == BTN_SDL_A) {
                        if (cat_delete_game(s_del_path, s_del_crc)) {
                            if (has_last_game && strcmp(last_game_rom_path, s_del_path) == 0)
                                has_last_game = false;
                            catalog_load();
                            cover_reset();
                            if (games_selected > g_games_n - 1) games_selected = g_games_n - 1;
                            if (games_selected < 0) games_selected = 0;
                            toast(tr("Título borrado", "Title deleted"));
                        } else {
                            toast(tr("No se pudo borrar", "Could not delete"));
                        }
                        s_del_path[0] = '\0';
                    } else if ((ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && ev.jbutton.button == BTN_SDL_B) ||
                               (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE)) {
                        s_del_path[0] = '\0';
                    }
                    ev.type = SDL_EVENT_FIRST; /* el evento no llega al catalogo */
                    gn = 0;
                }
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP && gn > 0) {
                        games_selected = (games_selected - 1 + gn) % gn;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN && gn > 0) {
                        games_selected = (games_selected + 1) % gn;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_RETURN && gn > 0) g_launch = true;
                    if (ev.key.key == SDLK_ESCAPE) state = STATE_MENU;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION && gn > 0) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        games_selected = (games_selected - 1 + gn) % gn;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        games_selected = (games_selected + 1) % gn;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_LEFT) {
                        games_selected = cat_letter_jump(g_games, gn, games_selected, -1); s_letter_until = SDL_GetTicks() + 700;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_RIGHT) {
                        games_selected = cat_letter_jump(g_games, gn, games_selected, +1); s_letter_until = SDL_GetTicks() + 700;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && gn > 0) {
                    if (ev.jbutton.button == BTN_SDL_L1) {
                        games_selected -= 10;
                        if (games_selected < 0) games_selected = 0;
                        play_ui_click();
                    } else if (ev.jbutton.button == BTN_SDL_R1) {
                        games_selected += 10;
                        if (games_selected > gn - 1) games_selected = gn - 1;
                        play_ui_click();
                    } else if (ev.jbutton.button == BTN_SDL_A) {
                        g_launch = true;
                    } else if (ev.jbutton.button == BTN_SDL_X && !games_scan_running &&
                               games_selected >= 0 && games_selected < gn) {
                        safe_copy(s_del_path, g_games[games_selected].path, sizeof(s_del_path));
                        safe_copy(s_del_title, g_games[games_selected].title, sizeof(s_del_title));
                        s_del_crc = g_games[games_selected].crc;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_MENU;
                if (g_launch && games_selected >= 0 && games_selected < gn) {
                    play_ui_click();
                    safe_copy(direct_launch_rom_path, g_games[games_selected].path,
                              sizeof(direct_launch_rom_path));
                    direct_launch_core_path[0] = '\0';
                    s_return_to_catalog = true;
                    safe_copy(s_return_rom, g_games[games_selected].path, sizeof(s_return_rom));
                    direct_launch_rom = true;
                    relaunch_after_retroarch = true;
                    running = false;
                }
            }
            else if (state == STATE_SHOTS) {
                Uint64 sh_now = SDL_GetTicks();
                if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE) {
                    shots_release();
                    s_shots_confirm = false;
                    s_shots_full = false;
                    state = STATE_MENU;
                } else if (s_shots_confirm) {
                    if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN) {
                        if (ev.jbutton.button == BTN_SDL_A) {
                            shots_delete_current(); toast(tr("Captura borrada", "Screenshot deleted"));
                            s_shots_confirm = false;
                            s_shots_hud_until = sh_now + 2000;
                            play_ui_click();
                        } else if (ev.jbutton.button == BTN_SDL_B) {
                            s_shots_confirm = false;
                        }
                    }
                } else {
                    if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION && s_shots_n > 1) {
                        if (ev.jhat.value == SDL_HAT_LEFT) {
                            shots_move(-1, sh_now);
                            play_ui_click();
                        } else if (ev.jhat.value == SDL_HAT_RIGHT) {
                            shots_move(1, sh_now);
                            play_ui_click();
                        }
                    }
                    if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN) {
                        if (ev.jbutton.button == BTN_SDL_L1 && s_shots_n > 1) {
                            shots_move(-10, sh_now);
                            play_ui_click();
                        } else if (ev.jbutton.button == BTN_SDL_R1 && s_shots_n > 1) {
                            shots_move(10, sh_now);
                            play_ui_click();
                        } else if (ev.jbutton.button == BTN_SDL_A && s_shots_n > 0) {
                            s_shots_full = !s_shots_full;
                            s_shots_hud_until = sh_now + 2000;
                            play_ui_click();
                        } else if (ev.jbutton.button == BTN_SDL_X && s_shots_n > 0) {
                            s_shots_confirm = true;
                        } else if (ev.jbutton.button == BTN_SDL_B) {
                            if (s_shots_full) {
                                s_shots_full = false;
                            } else {
                                shots_release();
                                state = STATE_MENU;
                            }
                        }
                    }
                }
            }
            else if (state == STATE_BLUETOOTH_CONFIG) {
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_SELECT) {
                    bt_enabled = !bt_enabled;
                    save_bt_enabled(bt_enabled);
                    apply_bt_enabled(bt_enabled);
                    if (!bt_enabled) {
                        bt_scanning = false;
                        bt_device_count = 0;
                        bt_connected_mac[0] = 0;
                        bt_connected_name[0] = 0;
                        set_retroarch_audio_device(NULL);
                    }
                }
                if (!bt_connecting && bt_device_count > 0) {
                    if (ev.type == SDL_EVENT_KEY_DOWN) {
                        if (ev.key.key == SDLK_UP) {
                            bt_selected = (bt_selected - 1 + bt_device_count) % bt_device_count;
                            play_ui_click();
                        }
                        if (ev.key.key == SDLK_DOWN) {
                            bt_selected = (bt_selected + 1) % bt_device_count;
                            play_ui_click();
                        }
                    }
                    if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                        if (ev.jhat.value == SDL_HAT_UP) {
                            bt_selected = (bt_selected - 1 + bt_device_count) % bt_device_count;
                            play_ui_click();
                        } else if (ev.jhat.value == SDL_HAT_DOWN) {
                            bt_selected = (bt_selected + 1) % bt_device_count;
                            play_ui_click();
                        }
                    }
                    if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                        ev.jbutton.button == BTN_SDL_A) {
                        char cmd[128];
                        safe_copy(bt_connect_target_mac, bt_devices[bt_selected].mac, sizeof(bt_connect_target_mac));
                        snprintf(cmd, sizeof(cmd), "armiga-bt-connect %s >/dev/null 2>&1 &", bt_devices[bt_selected].mac);
                        system(cmd);
                        bt_connecting = true;
                        bt_connect_start = SDL_GetTicks();
                        bt_connect_status[0] = 0;
                    }
                }
                if ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE) ||
                    (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                     ev.jbutton.button == BTN_SDL_B)) {
                    if (bt_connecting) {
                        system("pkill -f armiga-bt-connect >/dev/null 2>&1");
                        bt_connecting = false;
                    }
                    state = STATE_SETTINGS;
                }
            }
            else if (state == STATE_AREXX_LIST) {
                if (arexx_count > 0) {
                    if (ev.type == SDL_EVENT_KEY_DOWN) {
                        if (ev.key.key == SDLK_UP) {
                            arexx_selected = (arexx_selected - 1 + arexx_count) % arexx_count;
                            play_ui_click();
                        }
                        if (ev.key.key == SDLK_DOWN) {
                            arexx_selected = (arexx_selected + 1) % arexx_count;
                            play_ui_click();
                        }
                    }
                    if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                        if (ev.jhat.value == SDL_HAT_UP) {
                            arexx_selected = (arexx_selected - 1 + arexx_count) % arexx_count;
                            play_ui_click();
                        } else if (ev.jhat.value == SDL_HAT_DOWN) {
                            arexx_selected = (arexx_selected + 1) % arexx_count;
                            play_ui_click();
                        }
                    }
                    if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                        ev.jbutton.button == BTN_SDL_A) {
                        free(arexx_output);
                        arexx_output = NULL;
                        arexx_output_len = 0;
                        arexx_output_cap = 0;
                        arexx_scroll = 0;
                        arexx_user_scrolled = 0;
                        start_arexx_script_async(arexx_scripts[arexx_selected].filename);
                        state = STATE_AREXX_RUN;
                    }
                }
                if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE)
                    state = STATE_MENU;
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_MENU;
            }
            else if (state == STATE_AREXX_RUN) {
                if (s_arexx_pid <= 0 &&
                    ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_RETURN) ||
                     (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && ev.jbutton.button == BTN_SDL_B)))
                    state = STATE_AREXX_LIST;
                if (s_arexx_pid <= 0) {
                    /* Teclado (PC): paso unico por pulsacion. D-pad/stick:
                     * gestionado como scroll continuo en el bloque de
                     * render de STATE_AREXX_RUN (poll de estado, no evento),
                     * para que mantener pulsado desplace sin soltar. */
                    int arexx_scroll_before = arexx_scroll;
                    if (ev.type == SDL_EVENT_KEY_DOWN) {
                        if (ev.key.key == SDLK_UP) arexx_scroll--;
                        if (ev.key.key == SDLK_DOWN) arexx_scroll++;
                    }
                    if (arexx_scroll < 0) arexx_scroll = 0;
                    if (arexx_scroll != arexx_scroll_before) arexx_user_scrolled = 1;
                }
            }
            else if (state == STATE_TIMEZONE_CONFIG) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        timezone_selected = (timezone_selected - 1 + TIMEZONE_LIST_COUNT) % TIMEZONE_LIST_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        timezone_selected = (timezone_selected + 1) % TIMEZONE_LIST_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        timezone_selected = (timezone_selected - 1 + TIMEZONE_LIST_COUNT) % TIMEZONE_LIST_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        timezone_selected = (timezone_selected + 1) % TIMEZONE_LIST_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN) {
                    if (ev.jbutton.button == BTN_SDL_L1) {
                        timezone_selected = (timezone_selected - 5 + TIMEZONE_LIST_COUNT) % TIMEZONE_LIST_COUNT;
                        play_ui_click();
                    } else if (ev.jbutton.button == BTN_SDL_R1) {
                        timezone_selected = (timezone_selected + 5) % TIMEZONE_LIST_COUNT;
                        play_ui_click();
                    }
                }
                if ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_RETURN) ||
                    (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && ev.jbutton.button == BTN_SDL_A)) {
                    strncpy(timezone_current, TIMEZONE_LIST[timezone_selected].tz_name,
                            sizeof(timezone_current) - 1);
                    timezone_current[sizeof(timezone_current) - 1] = 0;
                    setenv("TZ", timezone_current, 1);
                    tzset();
                    save_timezone_config(timezone_current);
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_SETTINGS;
            }
            else if (state == STATE_SCREENDIM_CONFIG) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        dim_field_selected = (dim_field_selected - 1 + 2) % 2;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        dim_field_selected = (dim_field_selected + 1) % 2;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_LEFT) {
                        if (dim_field_selected == 0) {
                            dim_timeout_selected = (dim_timeout_selected - 1 + DIM_TIMEOUT_COUNT) % DIM_TIMEOUT_COUNT;
                            play_ui_click();
                        } else {
                            dim_percent -= 5;
                            if (dim_percent < 5) dim_percent = 5;
                            write_brightness((int)((int64_t)2499 * brightness_pct / 100 * dim_percent / 100));
                        }
                    }
                    if (ev.key.key == SDLK_RIGHT) {
                        if (dim_field_selected == 0) {
                            dim_timeout_selected = (dim_timeout_selected + 1) % DIM_TIMEOUT_COUNT;
                            play_ui_click();
                        } else {
                            dim_percent += 5;
                            if (dim_percent > 95) dim_percent = 95;
                            write_brightness((int)((int64_t)2499 * brightness_pct / 100 * dim_percent / 100));
                        }
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        dim_field_selected = (dim_field_selected - 1 + 2) % 2;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        dim_field_selected = (dim_field_selected + 1) % 2;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_LEFT) {
                        if (dim_field_selected == 0) {
                            dim_timeout_selected = (dim_timeout_selected - 1 + DIM_TIMEOUT_COUNT) % DIM_TIMEOUT_COUNT;
                            play_ui_click();
                        } else {
                            dim_percent -= 5;
                            if (dim_percent < 5) dim_percent = 5;
                            write_brightness((int)((int64_t)2499 * brightness_pct / 100 * dim_percent / 100));
                        }
                    }
                    else if (ev.jhat.value == SDL_HAT_RIGHT) {
                        if (dim_field_selected == 0) {
                            dim_timeout_selected = (dim_timeout_selected + 1) % DIM_TIMEOUT_COUNT;
                            play_ui_click();
                        } else {
                            dim_percent += 5;
                            if (dim_percent > 95) dim_percent = 95;
                            write_brightness((int)((int64_t)2499 * brightness_pct / 100 * dim_percent / 100));
                        }
                    }
                }
                if ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_RETURN) ||
                    (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && ev.jbutton.button == BTN_SDL_A)) {
                    dim_timeout_sec = DIM_TIMEOUT_OPTIONS[dim_timeout_selected];
                    save_dim_config(dim_timeout_sec, dim_percent);
                    if (dim_active) {
                        write_brightness(dim_saved_brightness);
                        dim_active = false;
                        apply_perf_profile(perf_selected);
                    } else {
                        /* Restaurar brillo normal tras la preview en vivo
                         * del atenuado (screendim), que pudo dejar la
                         * pantalla mas oscura de lo normal. */
                        write_brightness((int)((int64_t)2499 * brightness_pct / 100));
                    }
                    last_input_ticks = SDL_GetTicks();
                    state = STATE_SETTINGS;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B) {
                    if (!dim_active) {
                        /* Mismo motivo que en el guardado: descartar
                         * cambios no debe dejar la pantalla atenuada por
                         * la preview en vivo. */
                        write_brightness((int)((int64_t)2499 * brightness_pct / 100));
                    }
                    state = STATE_SETTINGS;
                }
            }
            else if (state == STATE_BACKUP_MENU) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        backup_selected = (backup_selected - 1 + BACKUP_MENU_COUNT) % BACKUP_MENU_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        backup_selected = (backup_selected + 1) % BACKUP_MENU_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        backup_selected = (backup_selected - 1 + BACKUP_MENU_COUNT) % BACKUP_MENU_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        backup_selected = (backup_selected + 1) % BACKUP_MENU_COUNT;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A && backup_selected == 0 && !backup_creating) {
                    backup_creating = true;
                    backup_create_frame_shown = false;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A && backup_selected == 1) {
                    backup_count = list_backups(backup_list, BACKUP_LIST_MAX);
                    backup_list_selected = 0;
                    state = STATE_BACKUP_LIST;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_SETTINGS;
            }
            else if (state == STATE_LED_CONFIG) {
                int *led_vals[LED_SLIDER_COUNT] = {
                    &led_r_right, &led_g_right, &led_b_right,
                    &led_r_left,  &led_g_left,  &led_b_left,
                    &led_brightness
                };
                bool led_dirty = false;
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        led_selected = (led_selected - 1 + LED_SLIDER_COUNT) % LED_SLIDER_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        led_selected = (led_selected + 1) % LED_SLIDER_COUNT;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_LEFT) {
                        *led_vals[led_selected] -= 5;
                        if (*led_vals[led_selected] < 0) *led_vals[led_selected] = 0;
                        led_dirty = true;
                        led_repeat_dir = -1;
                        led_repeat_next = SDL_GetTicks() + 350;
                    }
                    if (ev.key.key == SDLK_RIGHT) {
                        *led_vals[led_selected] += 5;
                        if (*led_vals[led_selected] > 255) *led_vals[led_selected] = 255;
                        led_dirty = true;
                        led_repeat_dir = 1;
                        led_repeat_next = SDL_GetTicks() + 350;
                    }
                }
                if (ev.type == SDL_EVENT_KEY_UP &&
                    (ev.key.key == SDLK_LEFT || ev.key.key == SDLK_RIGHT)) {
                    led_repeat_dir = 0;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        led_selected = (led_selected - 1 + LED_SLIDER_COUNT) % LED_SLIDER_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        led_selected = (led_selected + 1) % LED_SLIDER_COUNT;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_LEFT) {
                        *led_vals[led_selected] -= 5;
                        if (*led_vals[led_selected] < 0) *led_vals[led_selected] = 0;
                        led_dirty = true;
                        led_repeat_dir = -1;
                        led_repeat_next = SDL_GetTicks() + 350;
                    }
                    else if (ev.jhat.value == SDL_HAT_RIGHT) {
                        *led_vals[led_selected] += 5;
                        if (*led_vals[led_selected] > 255) *led_vals[led_selected] = 255;
                        led_dirty = true;
                        led_repeat_dir = 1;
                        led_repeat_next = SDL_GetTicks() + 350;
                    }
                    else {
                        led_repeat_dir = 0;
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_L1) {
                    *led_vals[led_selected] -= 20;
                    if (*led_vals[led_selected] < 0) *led_vals[led_selected] = 0;
                    led_dirty = true;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_R1) {
                    *led_vals[led_selected] += 20;
                    if (*led_vals[led_selected] > 255) *led_vals[led_selected] = 255;
                    led_dirty = true;
                }
                if (led_dirty) {
                    send_led_payload(led_brightness,
                                      led_r_right, led_g_right, led_b_right,
                                      led_r_left, led_g_left, led_b_left);
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B) {
                    led_repeat_dir = 0;
                    save_led_conf(led_r_right, led_g_right, led_b_right,
                                  led_r_left, led_g_left, led_b_left, led_brightness);
                    state = STATE_SETTINGS;
                }
            }
            else if (state == STATE_BACKUP_LIST) {
                if (ev.type == SDL_EVENT_KEY_DOWN && backup_count > 0) {
                    if (ev.key.key == SDLK_UP) {
                        backup_list_selected = (backup_list_selected - 1 + backup_count) % backup_count;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        backup_list_selected = (backup_list_selected + 1) % backup_count;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION && backup_count > 0) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        backup_list_selected = (backup_list_selected - 1 + backup_count) % backup_count;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        backup_list_selected = (backup_list_selected + 1) % backup_count;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A && backup_count > 0) {
                    safe_copy(confirm_backup_filename, backup_list[backup_list_selected], sizeof(confirm_backup_filename));
                    confirm_target = BACKUP_ACTION_RESTORE;
                    confirm_return_state = STATE_BACKUP_LIST;
                    state = STATE_CONFIRM;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_X && backup_count > 0) {
                    safe_copy(confirm_backup_filename, backup_list[backup_list_selected], sizeof(confirm_backup_filename));
                    confirm_target = BACKUP_ACTION_DELETE;
                    confirm_return_state = STATE_BACKUP_LIST;
                    state = STATE_CONFIRM;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_BACKUP_MENU;
            }
            else if (state == STATE_WIFI_CONFIG) {
                if (ev.type == SDL_EVENT_KEY_DOWN) {
                    if (ev.key.key == SDLK_UP) {
                        wifi_field_selected = (wifi_field_selected - 1 + 3) % 3;
                        play_ui_click();
                    }
                    if (ev.key.key == SDLK_DOWN) {
                        wifi_field_selected = (wifi_field_selected + 1) % 3;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_UP) {
                        wifi_field_selected = (wifi_field_selected - 1 + 3) % 3;
                        play_ui_click();
                    } else if (ev.jhat.value == SDL_HAT_DOWN) {
                        wifi_field_selected = (wifi_field_selected + 1) % 3;
                        play_ui_click();
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_SELECT)
                    wifi_show_password = !wifi_show_password;
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A) {
                    if (wifi_field_selected == 2) {
                        wifi_enabled = !wifi_enabled;
                        save_wifi_enabled(wifi_enabled);
                        apply_wifi_enabled(wifi_enabled);
                    } else {
                        if (wifi_field_selected == 0)
                            strncpy(kb_buffer, wifi_ssid, sizeof(kb_buffer) - 1);
                        else
                            strncpy(kb_buffer, wifi_password, sizeof(kb_buffer) - 1);
                        kb_buffer[sizeof(kb_buffer) - 1] = 0;
                        kb_row = 0;
                        kb_col = 0;
                        kb_mode = KB_MODE_LOWER;
                        kb_return_state = STATE_WIFI_CONFIG;
                        state = STATE_KEYBOARD;
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B) {
                    save_wifi_conf(wifi_ssid, wifi_password);
                    state = STATE_SETTINGS;
                }
            }
            else if (state == STATE_KEYBOARD) {
                int row_len = kb_row_len(kb_mode, kb_row);
                if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    int dir_up = 0, dir_down = 0, dir_left = 0, dir_right = 0;
                    if (ev.type == SDL_EVENT_KEY_DOWN) {
                        dir_up    = (ev.key.key == SDLK_UP);
                        dir_down  = (ev.key.key == SDLK_DOWN);
                        dir_left  = (ev.key.key == SDLK_LEFT);
                        dir_right = (ev.key.key == SDLK_RIGHT);
                    } else {
                        dir_up    = (ev.jhat.value == SDL_HAT_UP);
                        dir_down  = (ev.jhat.value == SDL_HAT_DOWN);
                        dir_left  = (ev.jhat.value == SDL_HAT_LEFT);
                        dir_right = (ev.jhat.value == SDL_HAT_RIGHT);
                    }
                    if (dir_left)  kb_col = (kb_col - 1 + row_len) % row_len;
                    if (dir_right) kb_col = (kb_col + 1) % row_len;
                    if (dir_up || dir_down) {
                        int old_row_len = row_len;
                        if (dir_up)    kb_row = (kb_row - 1 + KB_ROWS) % KB_ROWS;
                        if (dir_down)  kb_row = (kb_row + 1) % KB_ROWS;
                        int new_row_len = kb_row_len(kb_mode, kb_row);
                        if (new_row_len == 1 && old_row_len > 1) {
                            /* entrando en fila de un solo elemento (espaciadora): recordar columna previa */
                            kb_prev_col = kb_col;
                            kb_col = 0;
                        } else if (old_row_len == 1 && new_row_len > 1) {
                            /* saliendo de la espaciadora: restaurar columna previa */
                            kb_col = (kb_prev_col < new_row_len) ? kb_prev_col : new_row_len - 1;
                        } else if (new_row_len > 0 && kb_col >= new_row_len) {
                            kb_col = new_row_len - 1;
                        }
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A) {
                    const char *k = kb_key_at(kb_mode, kb_row, kb_col);
                    if (k) {
                        size_t len = strlen(kb_buffer);
                        if (len + strlen(k) < sizeof(kb_buffer) - 1) {
                            strcat(kb_buffer, k);
                        }
                    }
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_L1) {
                    size_t len = strlen(kb_buffer);
                    if (len > 0) kb_buffer[len - 1] = 0;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_R1) {
                    if (wifi_field_selected == 0)
                        strncpy(wifi_ssid, kb_buffer, sizeof(wifi_ssid) - 1);
                    else
                        strncpy(wifi_password, kb_buffer, sizeof(wifi_password) - 1);
                    state = kb_return_state;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B) {
                    state = kb_return_state;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_SELECT) {
                    kb_mode = (kb_mode == KB_MODE_LOWER) ? KB_MODE_UPPER :
                              (kb_mode == KB_MODE_UPPER) ? KB_MODE_SYMBOLS : KB_MODE_LOWER;
                    int nl = kb_row_len(kb_mode, kb_row);
                    if (nl > 0 && kb_col >= nl) kb_col = nl - 1;
                }
            }
            else if (state == STATE_CONFIRM) {
                if (confirm_target == MENU_ACTION_POWER &&
                    ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION) {
                    if (ev.jhat.value == SDL_HAT_LEFT)  power_popup_selected = 0;
                    if (ev.jhat.value == SDL_HAT_RIGHT) power_popup_selected = 1;
                }
                if (confirm_target == MENU_ACTION_POWER) {
                    if ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_RETURN) ||
                        (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                         ev.jbutton.button == BTN_SDL_A)) {
                        if (joy && s_click_sound_enabled) {
                            SDL_RumbleJoystick(joy, 0xFFFF, 0, 60);
                            SDL_Delay(70); /* el apagado cierra el mando: dejar terminar la vibracion */
                        }
                        running = false;
                        exec_req = (power_popup_selected == 1) ? EXEC_REBOOT : EXEC_SHUTDOWN;
                    }
                    if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                        ev.jbutton.button == BTN_SDL_B)
                        state = confirm_return_state;
                } else {
                    if ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_RETURN) ||
                        (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                         ev.jbutton.button == BTN_SDL_A)) {
                        if (confirm_target == SETTINGS_ACTION_FACTORY_RESET) {
                            factory_reset();
                            running = false;
                            exec_req = EXEC_REBOOT;
                        } else if (confirm_target == BACKUP_ACTION_RESTORE) {
                            restore_backup(confirm_backup_filename);
                            running = false;
                            exec_req = EXEC_REBOOT;
                        } else if (confirm_target == BACKUP_ACTION_DELETE) {
                            delete_backup(confirm_backup_filename);
                            backup_count = list_backups(backup_list, BACKUP_LIST_MAX);
                            if (backup_list_selected >= backup_count)
                                backup_list_selected = backup_count > 0 ? backup_count - 1 : 0;
                            state = confirm_return_state;
                        } else {
                            running = false;
                            exec_req = (confirm_target == DEV_ACTION_REBOOT)
                                       ? EXEC_REBOOT : EXEC_SHUTDOWN;
                        }
                    }
                    if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                        ev.jbutton.button == BTN_SDL_B)
                        state = confirm_return_state;
                }
            }
            else if (state == STATE_SYSINFO) {
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B)
                    state = STATE_MENU;
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A && diag_pid == 0) {
                    diag_pid = fork();
                    if (diag_pid == 0) {
                        /* hijo: armiga-diag escribe la ruta del informe en stdout */
                        int dfd = open(DIAG_RESULT, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                        if (dfd >= 0) { dup2(dfd, STDOUT_FILENO); dup2(dfd, STDERR_FILENO); close(dfd); }
                        execl("/usr/bin/armiga-diag", "armiga-diag", (char *)NULL);
                        _exit(127);
                    }
                    if (diag_pid < 0) {
                        diag_pid = 0;
                        diag_msg_ok = false;
                        diag_msg_until = SDL_GetTicks() + 4000;
                    }
                }
            }
            else if (state == STATE_UPDATE) {
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_A) {
                    if (update_phase == UPD_CONFIRM)
                        update_phase = UPD_DOWNLOADING;
                    else if (update_phase == UPD_ERROR) {
                        /* Reintentar: vuelve a comprobar desde cero */
                        update_phase = UPD_CHECKING;
                        if (s_notes_pid > 0) { kill(s_notes_pid, SIGKILL); waitpid(s_notes_pid, NULL, 0); s_notes_pid = -1; }
                        s_notes_state = 0;
                        s_notes_scroll = 0;
                        update_checked = false;
                        upd_check_frame_shown = false;
                        upd_verify_dl_started = false;
                        upd_progress = 0.0f;
                    }
                    else if (update_phase != UPD_DOWNLOADING && update_phase != UPD_VERIFYING)
                        state = STATE_MENU;
                }
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    ev.jbutton.button == BTN_SDL_B &&
                    update_phase != UPD_DOWNLOADING)
                    state = STATE_MENU;
            }
            else if (state == STATE_CONTROLLER_TEST) {
                /* Salida via combo SELECT+START (no via un boton individual,
                 * ya que esta pantalla existe precisamente para testear
                 * TODOS los botones, incluido B). */
                if (ev.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN &&
                    (ev.jbutton.button == BTN_SDL_SELECT || ev.jbutton.button == BTN_SDL_START) &&
                    SDL_GetJoystickButton(joy, BTN_SDL_SELECT) &&
                    SDL_GetJoystickButton(joy, BTN_SDL_START))
                    state = STATE_SETTINGS;
                if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE)
                    state = STATE_SETTINGS;
            }
        }

        if (state == STATE_MENU && prev_state != STATE_MENU)
            menu_axis_prev = 0; /* evita movimiento fantasma al volver de un submenu (B05) */
        /* Vibracion corta al volver atras (boton de volver y cambio de pantalla) */
        if (back_pressed && state != prev_state && joy && s_click_sound_enabled)
            SDL_RumbleJoystick(joy, 0xFFFF, 0, 60);
        prev_state = state;

        /* Deteccion de combo SELECT+START+L1 mantenido 3s (solo desde STATE_MENU) */
        if (state == STATE_MENU && joy) {
            bool sel_held   = SDL_GetJoystickButton(joy, BTN_SDL_SELECT);
            bool start_held = SDL_GetJoystickButton(joy, BTN_SDL_START);
            bool l1_held    = SDL_GetJoystickButton(joy, BTN_SDL_L1);
            bool combo_now  = sel_held && start_held && l1_held;

            if (combo_now && !devmode_combo_held) {
                devmode_hold_start = SDL_GetTicks();
                devmode_combo_held = true;
            } else if (!combo_now) {
                devmode_combo_held = false;
                devmode_hold_start = 0;
            } else if (devmode_combo_held && devmode_hold_start != 0 &&
                       SDL_GetTicks() - devmode_hold_start >= DEVMODE_HOLD_MS) {
                state = STATE_DEVMODE;
                dev_selected = 0;
                devmode_combo_held = false;
                devmode_hold_start = 0;
                read_ip_address(dev_ip, sizeof(dev_ip));
                read_uptime(dev_uptime, sizeof(dev_uptime));
                read_ram_usage(dev_ram, sizeof(dev_ram));
                g_devmode_temp_history_count = 0;
                dev_last_temp_sample = 0;
            }
        } else if (state != STATE_MENU) {
            devmode_combo_held = false;
            devmode_hold_start = 0;
        }

        /* Combo screenshot: SELECT + R2 pulsados simultaneamente (cualquier
         * estado excepto Controller Test, donde R2 debe poder probarse sin
         * disparar una captura de pantalla). Antes era SELECT+R1; cambiado
         * para evitar colisiones con R1 en pantallas que ya lo usan
         * (paginacion, saltos de lista). */
        if (joy && state != STATE_CONTROLLER_TEST) {
            bool sel = SDL_GetJoystickButton(joy, BTN_SDL_SELECT);
            bool r1  = SDL_GetJoystickButton(joy, BTN_SDL_R2);
            bool combo_now = sel && r1;
            if (combo_now && !screenshot_combo_held) {
                /* Flanco de subida: dispara una unica vez, sin bucle de
                 * espera. Mientras screenshot_combo_held siga a true no
                 * se puede retriggerar aunque se mantengan pulsados. */
                screenshot_combo_held = true;
                /* No capturar aqui: en este punto del bucle (antes de que
                 * este frame dibuje nada) el backbuffer puede contener
                 * estado indefinido tras el ultimo Present (double
                 * buffering). Solo se marca la peticion; la captura real
                 * ocurre al final del frame, justo antes de dibujar el
                 * flash y draw_screen_corners, cuando el contenido de ESTE
                 * frame ya esta completamente dibujado y es valido. */
                screenshot_capture_pending = true;
                screenshot_flash_until = SDL_GetTicks() + 500; toast(tr("Captura guardada", "Screenshot saved"));
            } else if (!combo_now) {
                screenshot_combo_held = false;
            }
        }

        if (action != ACTION_NONE) {
            if (action == ACTION_SHELL) {
                /* "Apagar dispositivo" en menu principal: ahora abre un
                 * popup con Apagar/Reiniciar en vez de apagar directo. */
                confirm_target = MENU_ACTION_POWER;
                confirm_return_state = STATE_MENU;
                power_popup_selected = 0;
                state = STATE_CONFIRM;
            } else if (action == ACTION_ROMS) {
                running = false;
                relaunch_after_retroarch = true;
            } else if (action == ACTION_UPDATE) {
                state = STATE_UPDATE;
                update_phase = UPD_CHECKING;
                if (s_notes_pid > 0) { kill(s_notes_pid, SIGKILL); waitpid(s_notes_pid, NULL, 0); s_notes_pid = -1; }
                s_notes_state = 0;
                s_notes_scroll = 0;
                update_checked = false;
                upd_check_frame_shown = false;
                upd_progress = 0.0f;
                upd_verify_dl_started = false;
            } else if (action == ACTION_INFO) {
                state = STATE_SYSINFO;
                last_sysinfo_update = 0; /* forzar refresco inmediato */
            } else if (action == ACTION_AREXX) {
                state = STATE_AREXX_LIST;
                arexx_selected = 0;
                arexx_count = list_arexx_scripts(arexx_scripts, AREXX_MAX_SCRIPTS);
            } else if (action == ACTION_SETTINGS) {
                state = STATE_SETTINGS;
            } else if (action == ACTION_SHOTS) {
                state = STATE_SHOTS;
                shots_scan();
                s_shots_full = false;
                s_shots_confirm = false;
                s_shots_hud_until = SDL_GetTicks() + 2000;
            } else if (action == ACTION_GAMES) {
                state = STATE_GAME_LIST;
                games_selected = 0;
                games_pt_idx = -1;
                games_pt_str[0] = '\0';
                cover_reset();
                (void)catalog_scan_poll();
                catalog_load();
                catalog_scan_start();
                games_scan_running = (s_catalog_pid > 0);
            }
            action = ACTION_NONE;
        }

        Uint64 now_ticks = SDL_GetTicks();
        if (last_status_update == 0 || now_ticks - last_status_update > 3000) {
            update_status(status_time, sizeof(status_time),
                         &status_wifi_up, &status_battery);
            status_bt_up = (bool)bt_enabled;
            /* Selecciona el icono de bateria segun el rango real:
             * 0-19 / 20-39 / 40-59 / 60-79 / 80-100. */
            if (status_battery >= 0) {
                int bi = status_battery / 20;
                if (bi > 4) bi = 4;
                if (bi < 0) bi = 0;
                battery_icon_tex = battery_icon_levels[bi];
            }
            last_status_update = now_ticks;
        }
        /* Enrutado transparente de audio BT -> RetroArch: comprobacion
         * ligera en background cada ~6s (sea cual sea la pantalla actual),
         * sin bloquear nunca el hilo principal. Si el conectado cambia
         * respecto a lo ya aplicado, actualiza retroarch.cfg. */
        /* Nunca competir con la pantalla Bluetooth: ella ya gestiona su
         * propio ciclo de escaneo/emparejamiento/conexion con sesiones
         * bluetoothctl propias. Lanzar este check ahi tambien causaba
         * fallos de conexion por contencion. Solo activo fuera de esa
         * pantalla y sin una conexion en curso. */
        if (bt_enabled && !bt_connecting && state != STATE_BLUETOOTH_CONFIG &&
            (last_bt_check_trigger == 0 || now_ticks - last_bt_check_trigger > 6000)) {
            system("armiga-bt-connected-check >/dev/null 2>&1 &");
            last_bt_check_trigger = now_ticks;
        }
        /* Deteccion de transicion conectado->desconectado: SIEMPRE activa,
         * en cualquier pantalla (incluida la de Bluetooth), para que el
         * vinculo se elimine sin importar donde estuviera el usuario en el
         * momento exacto de la desconexion. Solo el lanzamiento del check
         * en background se restringe fuera de la pantalla BT (para no
         * competir con su propio ciclo de escaneo). Se lee el fichero como
         * mucho cada 500ms (antes: cada frame, hasta 120 veces/seg) — un
         * retraso de deteccion de 500ms es imperceptible para el usuario. */
        if (last_bt_connected_poll == 0 || now_ticks - last_bt_connected_poll > 500) {
            last_bt_connected_poll = now_ticks;
            char live_mac[18] = "";
            read_bt_connected(live_mac, sizeof(live_mac), NULL, 0);
            if (!bt_enabled) live_mac[0] = 0;
            if (!rt_bt_applied_init || strcmp(live_mac, rt_bt_applied_mac) != 0) {
                if (rt_bt_applied_init && rt_bt_applied_mac[0] && !live_mac[0]) {
                    /* Transicion conectado -> desconectado: eliminar el
                     * vinculo (bonding) para que el auricular no se
                     * reconecte solo la proxima vez que se encienda.
                     * Vince quiere conexion siempre elegida manualmente. */
                    char rm_cmd[80];
                    snprintf(rm_cmd, sizeof(rm_cmd), "bluetoothctl remove %s >/dev/null 2>&1 &", rt_bt_applied_mac);
                    system(rm_cmd);
                }
                set_retroarch_audio_device(live_mac[0] ? live_mac : NULL);
                safe_copy(rt_bt_applied_mac, live_mac, sizeof(rt_bt_applied_mac));
                rt_bt_applied_init = true;
            }
        }
        /* Check de actualizacion en background: se lanza una sola vez,
         * 2s despues de arrancar (da tiempo a que el WiFi conecte),
         * sin bloquear la UI ni interferir con STATE_UPDATE. */
        if (!bg_update_checked) {
            if (bg_check_start_delay == 0) bg_check_start_delay = now_ticks;
            if (s_bgcheck_pid == -1 && status_wifi_up &&
                now_ticks - bg_check_start_delay >= 2000) {
                unlink(BG_CHECK_JSON_TMP);
                s_bgcheck_pid = spawn_curl_to_file(GITHUB_API_URL, BG_CHECK_JSON_TMP, "10");
            } else if (s_bgcheck_pid != -1) {
                int r = poll_curl_pid(&s_bgcheck_pid, BG_CHECK_JSON_TMP, 1);
                if (r != 0) {
                    if (r > 0) {
                        bg_update_checked = true;
                        int res = finish_check_update(BG_CHECK_JSON_TMP, s_version,
                                               bg_new_ver, sizeof(bg_new_ver),
                                               bg_dl_url,  sizeof(bg_dl_url),
                                               bg_sha_url, sizeof(bg_sha_url));
                        bg_update_available = (res == 1);
                    } else {
                        /* Fallo (sin red aun, timeout, etc): reintentar
                         * en 15s en vez de dar el check por definitivo. */
                        bg_check_start_delay = now_ticks + 15000;
                    }
                }
            }
        }
        if (dim_timeout_sec > 0 && !dim_active &&
            (now_ticks - last_input_ticks) >= (Uint64)(dim_timeout_sec * 1000)) {
            dim_saved_brightness = read_current_brightness();
            if (dim_saved_brightness >= 0) {
                int target = (int)((int64_t)dim_saved_brightness * dim_percent / 100);
                if (target < 1) target = 1; /* nunca apagar del todo, sigue siendo legible */
                write_brightness(target);
                dim_active = true;
                set_cpu_governor("powersave");
            }
        }
        if (state == STATE_GAME_LIST && g_games_n > 0) {
            int hd = gl_hat_dir ? gl_hat_dir : stick_axis_prev;
            if (hd != gl_hold_dir) {
                gl_hold_dir = hd;
                gl_hold_next = gl_hold_t0 = now_ticks + 350;
            } else if (hd != 0 && now_ticks >= gl_hold_next) {
                int ns = games_selected + hd;
                if (ns >= 0 && ns < g_games_n) games_selected = ns;
                gl_hold_next = now_ticks + (now_ticks - gl_hold_t0 < 1000 ? 60 : now_ticks - gl_hold_t0 < 2500 ? 35 : 20);
            }
        } else {
            gl_hold_dir = 0;
        }
        if (state == STATE_LED_CONFIG && led_repeat_dir != 0 &&
            now_ticks >= led_repeat_next) {
            int *led_vals[LED_SLIDER_COUNT] = {
                &led_r_right, &led_g_right, &led_b_right,
                &led_r_left,  &led_g_left,  &led_b_left,
                &led_brightness
            };
            *led_vals[led_selected] += led_repeat_dir * 5;
            if (*led_vals[led_selected] < 0) *led_vals[led_selected] = 0;
            if (*led_vals[led_selected] > 255) *led_vals[led_selected] = 255;
            send_led_payload(led_brightness,
                              led_r_right, led_g_right, led_b_right,
                              led_r_left, led_g_left, led_b_left);
            led_repeat_next = now_ticks + 60;
        }
        /* LEDs reactivos: atenuar al entrar en dim, restaurar al salir. */
        if (dim_active && !led_dimmed) {
            int dim_b = led_brightness / 8;
            if (dim_b < 5) dim_b = 5;
            send_led_payload(dim_b, led_r_right, led_g_right, led_b_right,
                              led_r_left, led_g_left, led_b_left);
            led_dimmed = true;
        } else if (!dim_active && led_dimmed) {
            send_led_payload(led_brightness, led_r_right, led_g_right, led_b_right,
                              led_r_left, led_g_left, led_b_left);
            led_dimmed = false;
        }
        /* LEDs reactivos: alerta bateria critica (<=15%, no cargando, sin dim activo) */
        if (!dim_active && status_battery > 0 && status_battery <= 15 && !s_status_charging) {
            if (led_lowbat_timer == 0 || now_ticks - led_lowbat_timer > 1000) {
                bool pulse = (now_ticks / 1000) % 2 == 0;
                if (pulse) {
                    send_led_payload(led_brightness, 64, 0, 0, 64, 0, 0);
                } else {
                    send_led_payload(0, 0, 0, 0, 0, 0, 0);
                }
                led_lowbat_timer = now_ticks;
            }
        }

        /* Creacion de backup async (B01/B02 pattern): tar corre en
         * background, se sondea cada frame sin bloquear la UI. */
        if (backup_creating) {
            if (!backup_create_frame_shown) {
                backup_create_frame_shown = true;
                start_backup_async(backup_created_name, sizeof(backup_created_name));
            } else {
                int r = poll_backup_progress();
                if (r != 0) {
                    backup_creating = false;
                    backup_msg_until = SDL_GetTicks() + 3000;
                    if (r < 0) backup_created_name[0] = '\0'; /* error: sin nombre que mostrar */
                }
            }
        }
        /* Lógica OTA (async: fork+exec en background, sondeo por frame,
         * la UI nunca bloquea y la animacion de puntos avanza de verdad) */
        if (state == STATE_UPDATE) {
            if (update_phase == UPD_CHECKING && !update_checked && !upd_check_frame_shown) {
                upd_check_frame_shown = true;
                upd_check_start = now_ticks;
                start_check_update_async();
            } else if (update_phase == UPD_CHECKING && !update_checked) {
                int r = poll_curl_pid(&s_checkjson_pid, CHECK_JSON_TMP, 1);
                if (r != 0) {
                    update_checked = true;
                    if (r > 0) {
                        int res = finish_check_update(CHECK_JSON_TMP, s_version,
                                               upd_new_ver, sizeof(upd_new_ver),
                                               upd_dl_url,  sizeof(upd_dl_url),
                                               upd_sha_url, sizeof(upd_sha_url));
                        if (res == 1)     { update_phase = UPD_CONFIRM; notes_start(upd_new_ver); }
                        else if (res == 0)  update_phase = UPD_NO_UPDATE;
                        else { update_phase = UPD_ERROR;
                               safe_copy(upd_msg, tr("Error al conectar con el servidor.", "Error connecting to server."), sizeof(upd_msg)); }
                    } else {
                        update_phase = UPD_ERROR;
                        safe_copy(upd_msg, tr("Error al conectar con el servidor.", "Error connecting to server."), sizeof(upd_msg));
                    }
                }
            }
            if (update_phase == UPD_DOWNLOADING) {
                if (upd_progress == 0.0f) {
                    download_update(upd_dl_url, &upd_progress);
                    upd_progress = 0.001f; /* centinela: descarga iniciada */
                    /* Dar tiempo a curl para arrancar antes de comprobar progreso */
                    SDL_Delay(500);
                } else {
                    float p = get_download_progress(upd_dl_url);
                    if (p >= 0.0f) upd_progress = p;
                    if (s_upd_sp_t == 0 || now_ticks < s_upd_sp_t) {
                        s_upd_sp_t = now_ticks; s_upd_sp_b = s_upd_bytes;
                    } else if (now_ticks - s_upd_sp_t >= 1000) {
                        float inst = (float)(s_upd_bytes - s_upd_sp_b) * 1000.0f / (float)(now_ticks - s_upd_sp_t);
                        s_upd_speed = (s_upd_speed <= 0.0f) ? inst : s_upd_speed * 0.7f + inst * 0.3f;
                        s_upd_sp_t = now_ticks; s_upd_sp_b = s_upd_bytes;
                        s_upd_eta = (s_upd_size > 0 && s_upd_speed > 1024.0f)
                                  ? (int)((double)(s_upd_size - s_upd_bytes) / (double)s_upd_speed) : -1;
                    }
                    if (p == 1.0f) update_phase = UPD_VERIFYING;
                    if (p < 0.0f && upd_progress > 0.0f) {
                        update_phase = UPD_ERROR;
                        safe_copy(upd_msg, tr("Error en la descarga.", "Download error."), sizeof(upd_msg));
                    }
                }
            }
            if (update_phase == UPD_VERIFYING) {
                if (!upd_verify_dl_started) {
                    upd_verify_dl_started = true;
                    s_vfy_expected[0] = '\0';
                    s_vfy_src[0] = '\0';
                    s_vfy_phase = -1;
                    if (strlen(s_upd_digest) == 64) {
                        safe_copy(s_vfy_expected, s_upd_digest, sizeof(s_vfy_expected));
                        vfy_lower(s_vfy_expected);
                        safe_copy(s_vfy_src, "api", sizeof(s_vfy_src));
                        if (verify_start() == 0) s_vfy_phase = 2;
                    } else if (upd_sha_url[0]) {
                        unlink(UPDATE_SHA256);
                        s_sha_pid = spawn_curl_to_file(upd_sha_url, UPDATE_SHA256, "10");
                        safe_copy(s_vfy_src, "file", sizeof(s_vfy_src));
                        s_vfy_phase = 1;
                    }
                    if (s_vfy_phase < 0) {
                        upd_log_line("verify: no checksum available (no digest in API, no .sha256 url)");
                        update_phase = UPD_ERROR;
                        safe_copy(upd_msg, tr("No se pudo obtener el checksum.", "Could not get the checksum."), sizeof(upd_msg));
                    }
                } else if (s_vfy_phase == 1) {
                    int r = poll_curl_pid(&s_sha_pid, UPDATE_SHA256, 64);
                    if (r != 0) {
                        char hx[80] = "";
                        FILE *sf = (r == 1) ? fopen(UPDATE_SHA256, "r") : NULL;
                        if (sf) {
                            if (fscanf(sf, "%64[0-9a-fA-F]", hx) != 1) hx[0] = '\0';
                            fclose(sf);
                        }
                        if (strlen(hx) == 64 && verify_start() == 0) {
                            safe_copy(s_vfy_expected, hx, sizeof(s_vfy_expected));
                            vfy_lower(s_vfy_expected);
                            s_vfy_phase = 2;
                        } else {
                            s_vfy_phase = -1;
                            upd_log_line("verify: could not download or parse the .sha256 file (image kept)");
                            update_phase = UPD_ERROR;
                            safe_copy(upd_msg, tr("No se pudo obtener el checksum.", "Could not get the checksum."), sizeof(upd_msg));
                        }
                    }
                } else if (s_vfy_phase == 2) {
                    int r = verify_poll();
                    if (r != 0) {
                        struct stat vst;
                        long long disk = (stat(UPDATE_IMG, &vst) == 0) ? (long long)vst.st_size : -1;
                        char lg[320];
                        s_vfy_phase = 0;
                        if (r == 1 && strcmp(s_vfy_got, s_vfy_expected) == 0) {
                            snprintf(lg, sizeof(lg), "verify OK: src=%s size_disk=%lld size_api=%lld sha256=%s",
                                     s_vfy_src, disk, s_upd_size, s_vfy_got);
                            upd_log_line(lg);
                            write_update_flag();
                            update_phase = UPD_READY;
                        } else if (r == 1) {
                            snprintf(lg, sizeof(lg), "verify MISMATCH: src=%s size_disk=%lld size_api=%lld expected=%s got=%s",
                                     s_vfy_src, disk, s_upd_size, s_vfy_expected, s_vfy_got);
                            upd_log_line(lg);
                            update_phase = UPD_ERROR;
                            safe_copy(upd_msg, tr("Error de verificación SHA256.", "SHA256 verification error."), sizeof(upd_msg));
                            unlink(UPDATE_IMG);
                            unlink(UPDATE_SHA256);
                            s_last_download_url[0] = '\0';
                        } else {
                            snprintf(lg, sizeof(lg), "verify READ ERROR: src=%s size_disk=%lld size_api=%lld (image kept)",
                                     s_vfy_src, disk, s_upd_size);
                            upd_log_line(lg);
                            update_phase = UPD_ERROR;
                            safe_copy(upd_msg, tr("Error al leer la imagen descargada.", "Error reading the downloaded image."), sizeof(upd_msg));
                        }
                    }
                }
            }
        }

        if (brightness_save_pending && now_ticks - brightness_save_pending_since > 400) {
            save_brightness_config(brightness_pct);
            brightness_save_pending = false;
        }
        if (volume_save_pending && now_ticks - volume_save_pending_since > 400) {
            save_volume_config(volume_pct);
            volume_save_pending = false;
        }
        if (diag_pid > 0) {
            int dst = 0;
            if (waitpid(diag_pid, &dst, WNOHANG) == diag_pid) {
                diag_pid = 0;
                diag_msg_ok = WIFEXITED(dst) && WEXITSTATUS(dst) == 0;
                diag_msg[0] = '\0';
                if (diag_msg_ok) {
                    FILE *df = fopen(DIAG_RESULT, "r");
                    if (df) {
                        char dl[200];
                        if (fgets(dl, sizeof(dl), df)) {
                            dl[strcspn(dl, "\r\n")] = '\0';
                            const char *bn = strrchr(dl, '/');
                            snprintf(diag_msg, sizeof(diag_msg), "%s", bn ? bn + 1 : dl);
                        }
                        fclose(df);
                    }
                    if (diag_msg[0] == '\0') diag_msg_ok = false;
                }
                diag_msg_until = now_ticks + 4000;
            }
        }
        if ((state == STATE_MENU || state == STATE_SYSINFO) &&
            (last_cpu_temp_sample == 0 || now_ticks - last_cpu_temp_sample > 1000)) {
            read_cpu_temp(dash_cpu_temp, sizeof(dash_cpu_temp));
            safe_copy(sysinfo_temp, dash_cpu_temp, sizeof(sysinfo_temp));
            { int td = 0; if (read_sysfs_int("/sys/class/thermal/thermal_zone2/temp", &td)) sysinfo_temp_pct = td / 1000; if (sysinfo_temp_pct > 100) sysinfo_temp_pct = 100; }
            last_cpu_temp_sample = now_ticks;
        }
        if (state == STATE_MENU &&
            (last_menu_refresh == 0 || now_ticks - last_menu_refresh > 1000)) {
            read_disk_free_short("/media/amiga_data", menu_disk_free, sizeof(menu_disk_free));
            read_cpu_usage(dash_cpu_load, sizeof(dash_cpu_load), NULL);
            read_ram_usage(dash_ram, sizeof(dash_ram));
            last_menu_refresh = now_ticks;
        }
        if (state == STATE_SYSINFO &&
            (last_sysinfo_update == 0 || now_ticks - last_sysinfo_update > 1000)) {
            read_ip_address(dev_ip, sizeof(dev_ip));
            read_uptime(dev_uptime, sizeof(dev_uptime));
            read_ram_usage(dev_ram, sizeof(dev_ram));
            read_disk_usage("/media/amiga_data", sysinfo_disk_data, sizeof(sysinfo_disk_data));
            read_disk_usage("/", sysinfo_disk_root, sizeof(sysinfo_disk_root));
            read_cpu_usage(sysinfo_cpu_usage, sizeof(sysinfo_cpu_usage), &sysinfo_cpu_pct);
            read_loadavg(sysinfo_loadavg, sizeof(sysinfo_loadavg));
            read_wifi_signal(sysinfo_wifi_sig, sizeof(sysinfo_wifi_sig), &sysinfo_wifi_pct);
            read_mac_address(sysinfo_mac, sizeof(sysinfo_mac));
            snprintf(sysinfo_build, sizeof(sysinfo_build), "%s (%s)", s_build_date, s_build_number);
            {
                FILE *fm = fopen("/proc/meminfo", "r");
                if (fm) {
                    long mt = -1, ma = -1; char ln[128];
                    while (fgets(ln, sizeof(ln), fm)) {
                        if (!strncmp(ln, "MemTotal:",    9)) sscanf(ln, "MemTotal: %ld",    &mt);
                        if (!strncmp(ln, "MemAvailable:",13)) sscanf(ln, "MemAvailable: %ld",&ma);
                    }
                    fclose(fm);
                    if (mt > 0 && ma >= 0) sysinfo_ram_pct = (int)(100 * (mt - ma) / mt);
                }
            }
            {
                struct statvfs st;
                if (statvfs("/", &st) == 0 && st.f_blocks > 0)
                    sysinfo_disk_root_pct = (int)(100 - 100ULL * st.f_bfree / st.f_blocks);
            }
            {
                struct statvfs st;
                if (statvfs("/media/amiga_data", &st) == 0 && st.f_blocks > 0) {
                    sysinfo_disk_data_pct = (int)(100 - 100ULL * st.f_bfree / st.f_blocks);
                    unsigned long long free_mb = (unsigned long long)st.f_bfree * st.f_frsize / (1024*1024);
                    if (free_mb >= 1024) snprintf(sysinfo_data_free_str, sizeof(sysinfo_data_free_str), "%.1f GB", free_mb / 1024.0);
                    else                 snprintf(sysinfo_data_free_str, sizeof(sysinfo_data_free_str), "%llu MB", free_mb);
                }
            }
            last_sysinfo_update = now_ticks;
        }
        if (state == STATE_DEVMODE &&
            (dev_last_temp_sample == 0 || now_ticks - dev_last_temp_sample > 1000)) {
            int t = 0;
            if (read_sysfs_int("/sys/class/thermal/thermal_zone2/temp", &t))
                devmode_push_temp(t / 1000);
            read_sysfs_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", &dev_cpu_cur_freq);
            dev_last_temp_sample = now_ticks;
        }
        if (state == STATE_BLUETOOTH_CONFIG &&
            (bt_last_poll == 0 || now_ticks - bt_last_poll > 1000)) {
            bt_device_count = bt_parse_devices(bt_devices, BT_MAX_DEVICES);
            read_bt_connected(bt_connected_mac, sizeof(bt_connected_mac), bt_connected_name, sizeof(bt_connected_name));
            /* El dispositivo conectado/emparejado ya se muestra en la
             * pildora de arriba: se excluye por completo de "disponibles"
             * (ni se dibuja ni es navegable ahi), evita informacion
             * duplicada y una fila fantasma. */
            if (bt_connected_mac[0]) {
                for (int bi = 0; bi < bt_device_count; bi++) {
                    if (!strcmp(bt_devices[bi].mac, bt_connected_mac)) {
                        memmove(&bt_devices[bi], &bt_devices[bi + 1],
                                sizeof(BTDevice) * (bt_device_count - bi - 1));
                        bt_device_count--;
                        break;
                    }
                }
            }
            if (bt_scanning && now_ticks - bt_scan_start > 10000)
                bt_scanning = false;
            if (!bt_scanning && !bt_connecting && now_ticks - bt_scan_start > 15000) {
                bt_scanning = true;
                bt_scan_start = now_ticks;
                system("armiga-bt-scan >/dev/null 2>&1 &");
            }
            /* Chequeo ligero (sin escaneo activo) del conectado, mas
             * frecuente que el ciclo completo de arriba, para que una
             * desconexion se refleje antes en la pildora/fila. Nunca se
             * solapa con escaneo o conexion en curso. */
            if (!bt_scanning && !bt_connecting && bt_enabled &&
                (bt_light_check_trigger == 0 || now_ticks - bt_light_check_trigger > 4000)) {
                system("armiga-bt-connected-check >/dev/null 2>&1 &");
                bt_light_check_trigger = now_ticks;
            }
            if (bt_connecting) {
                FILE *fc = fopen("/tmp/armiga-bt-connect.log", "r");
                if (fc) {
                    char buf[4096];
                    size_t rd = fread(buf, 1, sizeof(buf) - 1, fc);
                    buf[rd] = 0;
                    fclose(fc);
                    /* "Failed to pair: ...AlreadyExists" es benigno: el
                     * dispositivo ya estaba emparejado de una sesion previa,
                     * el flujo de trust/connect continua y suele acabar en
                     * exito unos segundos despues. No cortar el polling por
                     * este mensaje concreto (confirmado en log real). */
                    bool bt_pair_failed_real = strstr(buf, "Failed to pair") && !strstr(buf, "AlreadyExists");
                    if (strstr(buf, "Connection successful")) {
                        safe_copy(bt_connect_status, tr("Conectado", "Connected"), sizeof(bt_connect_status));
                        safe_copy(bt_connected_mac, bt_connect_target_mac, sizeof(bt_connected_mac));
                        set_retroarch_audio_device(bt_connect_target_mac);
                        bt_connecting = false;
                    } else if (strstr(buf, "Failed to connect") || bt_pair_failed_real) {
                        safe_copy(bt_connect_status, tr("Fallo de conexion", "Connection failed"), sizeof(bt_connect_status));
                        bt_connecting = false;
                    }
                }
                if (bt_connecting && now_ticks - bt_connect_start > 20000) {
                    safe_copy(bt_connect_status, tr("Tiempo agotado", "Timed out"), sizeof(bt_connect_status));
                    bt_connecting = false;
                }
            }
            if (bt_selected >= bt_device_count) bt_selected = bt_device_count > 0 ? bt_device_count - 1 : 0;
            bt_last_poll = now_ticks;
        }

        /* RENDER */
        SDL_SetRenderDrawColor(ren, c_bg.r, c_bg.g, c_bg.b, 255);
        SDL_RenderClear(ren);
        /* Paleta de tema (Fase 1: centralizada aqui, antes redeclarada
         * ~35 veces en distintos bloques de estado con el mismo valor
         * literal). Preparacion para futuro soporte de temas. */
        SDL_Color c_menu_gold  = g_theme.text_on_accent;
        SDL_Color c_menu_beige = g_theme.text_light;
        SDL_Color c_menu_selbg = c_selbg;

        if (state == STATE_MENU || (state == STATE_CONFIRM && confirm_target == MENU_ACTION_POWER)) {
        /* Logo */
        if (logo_tex) {
            SDL_FRect logo_dst = {mx, 10.0f, (float)LOGO_W, (float)LOGO_H};
            SDL_SetTextureColorMod(logo_tex, g_theme.text_light.r, g_theme.text_light.g, g_theme.text_light.b);
            SDL_RenderTexture(ren, logo_tex, NULL, &logo_dst);
        }


        draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);

        /* Menú */
        {
            float target_y = menu_y0 + selected * item_h;
            menu_cursor_y = target_y;
        }
        for (int i = 0; i < MENU_COUNT; i++) {
            float iy = menu_y0 + i * item_h;
            const char *menu_label = MENU_ITEMS[i][current_lang];
            int label_w = 0, label_h = 0;
            TTF_GetStringSize(f_mnu, menu_label, 0, &label_w, &label_h);
            float ty = iy - 5.0f + (item_h - 4.0f - (float)label_h) / 2.0f; /* centro de la pildora */
            /* Ancho de la pildora (real o "virtual" si no esta seleccionada),
             * usado tambien para posicionar el contador de ROMs siempre al
             * mismo sitio, se mueva o no la seleccion. */
            float item_pill_w = 46.0f + (float)label_w + 32.0f;
            if (i == selected) {
                float sel_w = item_pill_w; /* icono+texto, aire lateral moderado */
                float pill_h = item_h - 4.0f;
                float pill_radius = pill_h / 2.0f;
                draw_rounded_rect_filled(ren, mx - 10.0f, menu_cursor_y - 5.0f,
                                 sel_w, pill_h, pill_radius, c_menu_selbg);
                if (menu_icon_tex[MENU_ICON_IDX[i]]) {
                    /* Respiracion sutil: pulso senoidal 20px-23px, ~1.8s de ciclo */
                    float breath = (SDL_sinf((float)now_ticks * 0.0035f) + 1.0f) * 0.5f;
                    float icon_sz = 22.0f + (breath * 3.0f);
                    float icon_offset = (icon_sz - 22.0f) / 2.0f;
                    float icon_x = (mx + 8.0f) - icon_offset;
                    float icon_y = iy - icon_offset - 1.0f;
                    SDL_SetTextureColorMod(menu_icon_tex[MENU_ICON_IDX[i]], c_menu_gold.r, c_menu_gold.g, c_menu_gold.b);
                    SDL_FRect icon_dst = {icon_x, icon_y, icon_sz, icon_sz};
                    SDL_RenderTexture(ren, menu_icon_tex[MENU_ICON_IDX[i]], NULL, &icon_dst);
                }
                draw_text(ren, f_mnu, menu_label, c_menu_gold, mx + 46.0f, ty);
            } else {
                if (menu_icon_tex[MENU_ICON_IDX[i]]) {
                    SDL_SetTextureColorMod(menu_icon_tex[MENU_ICON_IDX[i]], c_menu_beige.r, c_menu_beige.g, c_menu_beige.b);
                    SDL_FRect icon_dst = {mx + 8.0f, iy - 1.0f, 22.0f, 22.0f};
                    SDL_RenderTexture(ren, menu_icon_tex[MENU_ICON_IDX[i]], NULL, &icon_dst);
                }
                draw_text(ren, f_mnu, menu_label, c_menu_beige, mx + 46.0f, ty);
            }

            /* Contador total de ROMs, fuera de la pildora de seleccion
             * (color neutro fijo, no cambia con la seleccion). */
            if (i == 0) {
                char rom_count_buf[16];
                snprintf(rom_count_buf, sizeof(rom_count_buf), "(%d)", total_roms);
                draw_text(ren, f_mnu, rom_count_buf, c_menu_beige, mx - 10.0f + item_pill_w + 10.0f, ty);
            }

        }

        /* Panel derecho: contexto de la opcion seleccionada */
        {
            /* Descripcion: reemplaza el separador de linea original por espacio,
             * y envuelve el texto completo sin truncar nunca. */
            char desc_flat[128];
            snprintf(desc_flat, sizeof(desc_flat), "%s", MENU_DESC[selected][current_lang]);
            for (char *p = desc_flat; *p; p++) if (*p == '\n') *p = ' ';
            /* Loseta de la opcion seleccionada: altura adaptada al texto */
            float d_tile_x = rx - 10.0f;
            float d_tile_y = menu_y0 - 8.0f;
            float d_tile_w = (SCREEN_W - 20.0f) - d_tile_x;
            float d_txt_w = d_tile_w - 20.0f;
            int n_lines = count_text_wrapped(f_ftr, desc_flat, d_txt_w);
            float d_tile_h = 34.0f + (float)n_lines * 16.0f;
            draw_rounded_rect_filled(ren, d_tile_x, d_tile_y, d_tile_w, d_tile_h, 12.0f, g_theme.row_bg);
            draw_text_truncated(ren, f_ftr, MENU_ITEMS[selected][current_lang], g_theme.accent, rx, menu_y0, d_txt_w);
            draw_text_wrapped(ren, f_ftr, desc_flat, c_gray, rx, menu_y0 + 18.0f, d_txt_w, 16.0f);
            /* Fichas de estado del sistema (2x2): etiqueta, cifra grande y unidad */
            {
                const char *t_lbl[4] = { tr("Temp. CPU", "CPU temp"), tr("Carga CPU", "CPU load"),
                                         tr("RAM", "RAM"), tr("Espacio libre", "Free space") };
                const char *t_src[4] = { dash_cpu_temp, dash_cpu_load, dash_ram, menu_disk_free };
                const float t_gap = 8.0f, t_pad = 10.0f;
                float t_x0 = rx - 10.0f;
                float t_w = ((SCREEN_W - 20.0f) - t_x0 - t_gap) / 2.0f;
                float t_h = 54.0f;
                float t_y0 = d_tile_y + d_tile_h + t_gap;
                SDL_Color t_lblc = cat_mix(g_theme.row_bg, g_theme.text_light, 0.60f);
                int t_uh = TTF_GetFontHeight(f_gsm);
                for (int ti = 0; ti < 4; ti++) {
                    float tx = t_x0 + (float)(ti % 2) * (t_w + t_gap);
                    float tyy = t_y0 + (float)(ti / 2) * (t_h + t_gap);
                    draw_rounded_rect_filled(ren, tx, tyy, t_w, t_h, 12.0f, g_theme.row_bg);
                    draw_text(ren, f_gsm, t_lbl[ti], t_lblc, tx + t_pad, tyy + 7.0f);
                    char t_num[24], t_unit[24];
                    const char *ts = t_src[ti];
                    size_t tk = 0;
                    while (ts[tk] && (isdigit((unsigned char)ts[tk]) || ts[tk] == '.') && tk < sizeof(t_num) - 1) {
                        t_num[tk] = ts[tk];
                        tk++;
                    }
                    t_num[tk] = '\0';
                    if (tk == 0) {
                        safe_copy(t_num, ts, sizeof(t_num));
                        t_unit[0] = '\0';
                    } else {
                        const char *tu = ts + tk;
                        while (*tu == ' ') tu++;
                        safe_copy(t_unit, tu, sizeof(t_unit));
                    }
                    int t_nw = 0, t_nh = 0;
                    TTF_GetStringSize(f_title, t_num, 0, &t_nw, &t_nh);
                    float t_ny = tyy + 23.0f;
                    draw_text(ren, f_title, t_num, g_theme.accent, tx + t_pad, t_ny);
                    if (t_unit[0]) {
                        float t_ux = tx + t_pad + (float)t_nw + 3.0f;
                        draw_text_truncated(ren, f_gsm, t_unit, g_theme.text_light, t_ux,
                                            t_ny + (float)(t_nh - t_uh) - 1.0f, tx + t_w - t_pad - t_ux);
                    }
                }
                /* Ficha de rendimiento, a lo ancho de las dos columnas. */
                {
                    const int pp = g_cfg.perf_profile;
                    const char *val = pp == 0 ? tr("Máximo", "Maximum") :
                                      pp == 2 ? tr("Ahorro", "Battery saver") : tr("Equilibrado", "Balanced");
                    float py = t_y0 + 2.0f * (t_h + t_gap), ph = 34.0f;
                    float pw = 2.0f * t_w + t_gap;
                    int vw = 0, vh = 0;
                    TTF_GetStringSize(f_gsm, val, 0, &vw, &vh);
                    float ty = py + (ph - (float)vh) / 2.0f;
                    draw_rounded_rect_filled(ren, t_x0, py, pw, ph, 12.0f, g_theme.row_bg);
                    draw_text(ren, f_gsm, tr("Rendimiento", "Performance"), t_lblc, t_x0 + t_pad, ty);
                    draw_text_right(ren, f_gsm, val, g_theme.accent, t_x0 + pw - t_pad, ty);
                }
            }
        }
        /* Pildora "Ultima partida", centrada, ancho ajustado al contenido.
         * Solo visible con Catalogo Amiga seleccionado (selected==0). */
        if (state == STATE_MENU && selected == 0) {
            char last_game_pill_buf[160];
            if (has_last_game && last_game_name[0]) {
                snprintf(last_game_pill_buf, sizeof(last_game_pill_buf), "%s  %s",
                         last_game_name, tr("[X] Continuar partida", "[X] Resume game"));
            } else {
                safe_copy(last_game_pill_buf, tr("Sin partidas recientes", "No recent games"), sizeof(last_game_pill_buf));
            }
            int pill_text_w = 0, pill_text_h = 0;
            TTF_GetStringSize(f_ftr, last_game_pill_buf, 0, &pill_text_w, &pill_text_h);
            float pill_max_w = SCREEN_W - 40.0f;
            float pill_w = (float)pill_text_w;
            if (pill_w > pill_max_w) pill_w = pill_max_w;
            float pill_x = (SCREEN_W - (float)pill_text_w) / 2.0f;
            float pill_y = 438.0f - 10.0f - (float)pill_text_h;
            draw_text_truncated(ren, f_ftr, last_game_pill_buf, c_dkgreen, pill_x, pill_y, pill_max_w);

            /* Etiquetas de la ultima partida (carpeta de origen y tiempo de juego), con el mismo
             * estilo que las del catalogo, alineadas a la izquierda del nombre de la partida. */
            if (has_last_game && last_game_source[0]) {
                SDL_Color lg_bg = g_theme.row_bg;
                char lg_src[32], lg_tim[32];
                size_t lk;
                for (lk = 0; last_game_source[lk] && lk < sizeof(lg_src) - 1; lk++)
                    lg_src[lk] = (char)tolower((unsigned char)last_game_source[lk]);
                lg_src[lk] = '\0';
                for (lk = 0; last_game_time[lk] && lk < sizeof(lg_tim) - 1; lk++)
                    lg_tim[lk] = (char)tolower((unsigned char)last_game_time[lk]);
                lg_tim[lk] = '\0';
                float lg_w = 0.0f, lg_h = 0.0f;
                chip_size(f_gsm, lg_src, &lg_w, &lg_h);
                float lg_w2 = 0.0f, lg_h2 = 0.0f;
                if (lg_tim[0]) chip_size(f_gsm, lg_tim, &lg_w2, &lg_h2);
                float lg_tot = lg_w + (lg_tim[0] ? 5.0f + lg_w2 : 0.0f);
                float lg_x = pill_x + pill_w - lg_tot, lg_y = pill_y - lg_h - 4.0f;
                lg_x += draw_chip(ren, f_gsm, lg_src, lg_x, lg_y, g_theme.text_light, lg_bg) + 5.0f;
                if (lg_tim[0])
                    draw_chip(ren, f_gsm, lg_tim, lg_x, lg_y, g_theme.text_light, lg_bg);
            }
        }

        /* Barra inferior */
        draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
        draw_footer(ren, f_ftr, tr("[B] Seleccionar  [DPAD] Navegar  [L1] Idioma  [MODE+A] Feedback", "[B] Select  [DPAD] Navigate  [L1] Language  [MODE+A] Feedback"), s_version);

        /* Barra de progreso del hold de modo dev (si se está manteniendo) */
        if (devmode_combo_held && devmode_hold_start != 0) {
            Uint64 elapsed = SDL_GetTicks() - devmode_hold_start;
            float frac = (float)elapsed / (float)DEVMODE_HOLD_MS;
            if (frac > 1.0f) frac = 1.0f;
            float bar_w = 200.0f;
            float bar_x = (SCREEN_W - bar_w) / 2.0f;
            float bar_y = SCREEN_H - 104.0f; /* +40px arriba en total (antes +30), se solapaba con otro texto */
            SDL_Color c_devbar_lime = c_selbg;
            draw_bar_rounded(ren, bar_x, bar_y, bar_w, 4.0f, frac, c_devbar_lime, c_white);
        }

        /* Overlay Apagar/Reiniciar sobre el contenido principal ya dibujado */
        if (state == STATE_CONFIRM && confirm_target == MENU_ACTION_POWER) {
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 150);
            SDL_FRect dim_rect = {0, 0, (float)SCREEN_W, (float)SCREEN_H};
            SDL_RenderFillRect(ren, &dim_rect);
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);

            float box_w = 320.0f, box_h = 150.0f;
            float box_x = (SCREEN_W - box_w) / 2.0f;
            float box_y = (SCREEN_H - box_h) / 2.0f;
            draw_rounded_rect_filled(ren, box_x, box_y, box_w, box_h, 16.0f, g_theme.row_bg);

            draw_text_centered(ren, f_gpw, tr("¿Qué quieres hacer?", "What do you want to do?"),
                               g_theme.text_light, SCREEN_W / 2.0f, box_y + 18.0f);

            float opt_w = 130.0f, opt_h = 48.0f;
            float opt_gap = 16.0f;
            float opt_y = box_y + 51.0f;
            float opt_x0 = SCREEN_W / 2.0f - opt_w - opt_gap / 2.0f;
            float opt_x1 = SCREEN_W / 2.0f + opt_gap / 2.0f;

            SDL_Color sel_bg = g_theme.accent;
            SDL_Color unsel_bg = g_theme.bg;
            SDL_Color sel_fg = g_theme.text_on_accent;
            SDL_Color unsel_fg = g_theme.text_light;

            draw_rounded_rect_filled(ren, opt_x0, opt_y, opt_w, opt_h, opt_h / 2.0f,
                                     power_popup_selected == 0 ? sel_bg : unsel_bg);
            draw_text_centered(ren, f_gpw, tr("Apagar", "Power Off"),
                               power_popup_selected == 0 ? sel_fg : unsel_fg,
                               opt_x0 + opt_w / 2.0f, opt_y + (opt_h - (float)TTF_GetFontHeight(f_gpw)) / 2.0f);

            if (power_popup_selected == 1) {
                draw_rounded_rect_filled(ren, opt_x1, opt_y, opt_w, opt_h, opt_h / 2.0f, sel_bg);
            } else {
                draw_rounded_rect_outline(ren, opt_x1, opt_y, opt_w, opt_h, opt_h / 2.0f,
                                           2.0f, c_selbg, unsel_bg);
            }
            draw_text_centered(ren, f_gpw, tr("Reiniciar", "Reboot"),
                               power_popup_selected == 1 ? sel_fg : unsel_fg,
                               opt_x1 + opt_w / 2.0f, opt_y + (opt_h - (float)TTF_GetFontHeight(f_gpw)) / 2.0f);

            draw_text_centered(ren, f_gpw, tr("[DPAD] Elegir  [B] Confirmar  [A] Cancelar",
                                             "[DPAD] Choose  [B] Confirm  [A] Cancel"),
                               g_theme.text_light, SCREEN_W / 2.0f, box_y + 116.0f);
        }

        } else if (state == STATE_SETTINGS || (state == STATE_CONFIRM && confirm_return_state == STATE_SETTINGS)) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 2, tr("Configuración", "Settings"));

            float settings_y0 = 64.0f;
            float settings_item_h = 32.0f;
            int settings_visible = 11;
            int settings_scroll = 0;
            if (settings_selected >= settings_visible)
                settings_scroll = settings_selected - settings_visible + 1;
            if (settings_scroll > SETTINGS_MENU_COUNT - settings_visible)
                settings_scroll = SETTINGS_MENU_COUNT - settings_visible;
            if (settings_scroll < 0) settings_scroll = 0;
            {
                float target_y = settings_y0 + (settings_selected - settings_scroll) * settings_item_h;
                settings_cursor_y = target_y;
            }
            for (int row = 0; row < settings_visible && (row + settings_scroll) < SETTINGS_MENU_COUNT; row++) {
                int i = row + settings_scroll;
                float iy = settings_y0 + row * settings_item_h;
                char item_label[64];
                if (i == 6) {
                    snprintf(item_label, sizeof(item_label), "%s: %s",
                             SETTINGS_MENU_ITEMS[i][current_lang],
                             ssh_enabled ? tr("Activado", "Enabled") : tr("Desactivado", "Disabled"));
                } else if (i == 7) {
                    snprintf(item_label, sizeof(item_label), "%s: %s",
                             SETTINGS_MENU_ITEMS[i][current_lang],
                             samba_enabled ? tr("Activado", "Enabled") : tr("Desactivado", "Disabled"));
                } else if (i == 10) {
                    snprintf(item_label, sizeof(item_label), "%s: %dHz",
                             SETTINGS_MENU_ITEMS[i][current_lang],
                             refresh_hz);
                } else {
                    safe_copy(item_label, SETTINGS_MENU_ITEMS[i][current_lang], sizeof(item_label));
                }
                float ty = iy - 5.0f + (settings_item_h - 4.0f - (float)TTF_GetFontHeight(f_gset)) / 2.0f;
                if (i == settings_selected) {
                    int text_w = 0, text_h = 0;
                    TTF_GetStringSize(f_gset, item_label, 0, &text_w, &text_h);
                    float sel_w = 46.0f + (float)text_w + 32.0f;
                    float pill_h = settings_item_h - 4.0f;
                    draw_rounded_rect_filled(ren, mx - 10.0f, settings_cursor_y - 5.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                    if (menu_icon_tex[4]) {
                        SDL_SetTextureColorMod(menu_icon_tex[4], c_menu_gold.r, c_menu_gold.g, c_menu_gold.b);
                        SDL_FRect icon_dst = {mx + 8.0f, iy - 2.0f, 22.0f, 22.0f};
                        SDL_RenderTexture(ren, menu_icon_tex[4], NULL, &icon_dst);
                    }
                    draw_text(ren, f_gset, item_label, c_menu_gold, mx + 46.0f, ty);
                } else {
                    if (menu_icon_tex[4]) {
                        SDL_SetTextureColorMod(menu_icon_tex[4], c_menu_beige.r, c_menu_beige.g, c_menu_beige.b);
                        SDL_FRect icon_dst = {mx + 8.0f, iy - 2.0f, 22.0f, 22.0f};
                        SDL_RenderTexture(ren, menu_icon_tex[4], NULL, &icon_dst);
                    }
                    draw_text(ren, f_gset, item_label, c_menu_beige, mx + 46.0f, ty);
                }
            }
            /* Panel de detalle (derecha): estado y descripcion del ajuste seleccionado. */
            {
                const float pn_x = 340.0f, pn_y = 68.0f, pn_w = SCREEN_W - 20.0f - 340.0f, pn_h = 352.0f;
                const float pn_ix = pn_x + 16.0f, pn_iw = pn_w - 32.0f;
                const SDL_Color pn_val = g_theme.text_light;
                const SDL_Color pn_dim = { (Uint8)((g_theme.row_bg.r * 45 + g_theme.text_light.r * 55) / 100),
                                           (Uint8)((g_theme.row_bg.g * 45 + g_theme.text_light.g * 55) / 100),
                                           (Uint8)((g_theme.row_bg.b * 45 + g_theme.text_light.b * 55) / 100), 255 };
                static int pn_sel = -1;
                static Uint64 pn_t = 0;
                static char pn_ssid[64] = "", pn_ip[32] = "", pn_sig[32] = "", pn_tz[64] = "", pn_bk_last[64] = "";
                static char pn_bk_names[64][64];
                static int pn_pct = -1, pn_bk_n = 0;
                if (pn_sel != settings_selected || now_ticks < pn_t || now_ticks - pn_t > 2000) {
                    pn_sel = settings_selected;
                    pn_t = now_ticks;
                    if (pn_sel == 0) {
                        char pn_pw[64];
                        read_wifi_conf(pn_ssid, sizeof(pn_ssid), pn_pw, sizeof(pn_pw));
                        memset(pn_pw, 0, sizeof(pn_pw));
                        read_ip_address(pn_ip, sizeof(pn_ip));
                        read_wifi_signal(pn_sig, sizeof(pn_sig), &pn_pct);
                    } else if (pn_sel == 1) {
                        pn_bk_n = list_backups(pn_bk_names, 64);
                        safe_copy(pn_bk_last, pn_bk_n > 0 ? pn_bk_names[0] : "", sizeof(pn_bk_last));
                    } else if (pn_sel == 3) {
                        read_current_tz(pn_tz, sizeof(pn_tz));
                    } else if (pn_sel == 6 || pn_sel == 7) {
                        read_ip_address(pn_ip, sizeof(pn_ip));
                    }
                }
                float pn_cy = pn_y + 14.0f;
                const char *pn_desc = "";
                draw_rounded_rect_filled(ren, pn_x, pn_y, pn_w, pn_h, 12.0f, g_theme.row_bg);
                draw_text_truncated(ren, f_gset, SETTINGS_MENU_ITEMS[settings_selected][current_lang], g_theme.accent, pn_ix, pn_cy, pn_iw);
                pn_cy += 36.0f;
#define PN_KV(lbl, val) do { \
    draw_text(ren, f_ftr, (lbl), pn_dim, pn_ix, pn_cy); \
    draw_text_truncated(ren, f_ftr, (val), pn_val, pn_ix + 92.0f, pn_cy, pn_iw - 92.0f); \
    pn_cy += 24.0f; \
} while (0)
#define PN_ONOFF(on) ((on) ? tr("Activado", "Enabled") : tr("Desactivado", "Disabled"))
                switch (settings_selected) {
                case 0:
                    PN_KV(tr("Estado", "Status"), status_wifi_up ? tr("Conectado", "Connected") : tr("Desconectado", "Disconnected"));
                    PN_KV(tr("Red", "Network"), pn_ssid[0] ? pn_ssid : "--");
                    PN_KV("IP", pn_ip[0] ? pn_ip : "--");
                    draw_text(ren, f_ftr, tr("Señal", "Signal"), pn_dim, pn_ix, pn_cy);
                    if (pn_pct >= 0)
                        draw_bar_rounded(ren, pn_ix + 92.0f, pn_cy + 4.0f, pn_iw - 92.0f, 8.0f, (float)pn_pct / 100.0f, g_theme.bg, g_theme.accent);
                    else
                        draw_text(ren, f_ftr, "--", pn_val, pn_ix + 92.0f, pn_cy);
                    pn_cy += 24.0f;
                    pn_desc = tr("Conecta con una red Wi-Fi y gestiona sus datos.", "Connect to a Wi-Fi network and manage its details.");
                    break;
                case 1: {
                    char pn_b[16];
                    snprintf(pn_b, sizeof(pn_b), "%d", pn_bk_n);
                    PN_KV(tr("Copias", "Backups"), pn_b);
                    PN_KV(tr("Última", "Latest"), pn_bk_last[0] ? pn_bk_last : "--");
                    pn_desc = tr("Crea, restaura y borra copias de seguridad.", "Create, restore and delete backups.");
                    break; }
                case 2:
                    pn_desc = tr("Color y brillo de los LED de los sticks analógicos.", "Color and brightness of the analog stick LEDs.");
                    break;
                case 3:
                    PN_KV(tr("Zona", "Zone"), pn_tz[0] ? pn_tz : "UTC");
                    PN_KV(tr("Hora local", "Local time"), status_time);
                    pn_desc = tr("Zona horaria que usa el reloj del sistema.", "Time zone used by the system clock.");
                    break;
                case 4: {
                    const char *pn_to = DIM_TIMEOUT_LABELS[0][current_lang];
                    for (int k = 0; k < DIM_TIMEOUT_COUNT; k++)
                        if (DIM_TIMEOUT_OPTIONS[k] == g_cfg.dim_timeout_sec) pn_to = DIM_TIMEOUT_LABELS[k][current_lang];
                    char pn_b[16];
                    snprintf(pn_b, sizeof(pn_b), "%d%%", g_cfg.dim_percent);
                    PN_KV(tr("Tras", "After"), pn_to);
                    PN_KV(tr("Nivel", "Level"), pn_b);
                    pn_desc = tr("Atenúa la pantalla tras un tiempo sin actividad.", "Dims the screen after a period of inactivity.");
                    break; }
                case 5:
                    draw_upd_bar_ex(ren, f_ftr, pn_ix, pn_cy, pn_iw, 22.0f, (float)brightness_pct / 100.0f, g_theme.bg);
                    pn_cy += 30.0f;
                    pn_desc = tr("Ajusta la luz de fondo de la pantalla.", "Adjusts the screen backlight.");
                    break;
                case 6: {
                    char pn_b[48];
                    snprintf(pn_b, sizeof(pn_b), "root@%s", pn_ip[0] ? pn_ip : "--");
                    PN_KV(tr("Acceso", "Access"), pn_b);
                    pn_desc = tr("Acceso remoto por terminal a través de la red.", "Remote terminal access over the network.");
                    break; }
                case 7:
                    {
                        char pn_b[48];
                        snprintf(pn_b, sizeof(pn_b), "\\\\%s", pn_ip[0] ? pn_ip : "armiga");
                        PN_KV(tr("Acceso", "Access"), pn_b);
                    }
                    pn_desc = tr("Compartición de archivos en red (SMB) con tu PC.", "Network file sharing (SMB) with your PC.");
                    break;
                case 8: {
                    static const char *const pn_perf_n[3][2] = {
                        {"Rendimiento máximo", "Maximum performance"}, {"Equilibrado", "Balanced"}, {"Ahorro de batería", "Battery saver"} };
                    static const char *const pn_perf_d[3][2] = {
                        {"CPU y GPU siempre a máxima frecuencia. Mayor consumo.", "CPU and GPU always at max frequency. Higher consumption."},
                        {"CPU adaptativa, GPU a máxima frecuencia. Buen balance.", "Adaptive CPU, max GPU frequency. Good balance."},
                        {"CPU y GPU a frecuencia mínima. Mayor autonomía.", "CPU and GPU at minimum frequency. Longer battery life."} };
                    int pp = g_cfg.perf_profile;
                    if (pp < 0 || pp > 2) pp = 1;
                    PN_KV(tr("Perfil", "Profile"), pn_perf_n[pp][current_lang]);
                    pn_desc = pn_perf_d[pp][current_lang];
                    break; }
                case 9:
                    PN_KV(tr("Estado", "Status"), PN_ONOFF(g_cfg.bt_enabled));
                    pn_desc = tr("Activa o desactiva el Bluetooth.", "Enable or disable Bluetooth.");
                    break;
                case 10:
                    pn_desc = tr("Frecuencia de refresco para los juegos.", "Refresh rate used for games.");
                    break;
                case 11:
                    pn_desc = tr("Restaura todos los ajustes. Se conservan ROMs, Kickstarts, partidas, copias y capturas.",
                                 "Restores all settings. ROMs, Kickstarts, saves, backups and screenshots are kept.");
                    break;
                case 12:
                    pn_desc = tr("Prueba botones, sticks y gatillos del mando.", "Test the buttons, sticks and triggers of the controller.");
                    break;
                case 13:
                    if (g_cfg.theme_index >= 0 && g_cfg.theme_index < THEME_COUNT)
                        PN_KV(tr("Actual", "Current"), THEME_NAMES[g_cfg.theme_index][current_lang]);
                    pn_desc = tr("Cambia la paleta de colores de la interfaz.", "Changes the interface color palette.");
                    break;
                default:
                    break;
                }
                if (pn_desc[0]) {
                    int pn_nl = count_text_wrapped(f_ftr, pn_desc, pn_iw);
                    draw_text_wrapped(ren, f_ftr, pn_desc, pn_dim, pn_ix, pn_y + pn_h - 14.0f - (float)pn_nl * 17.0f, pn_iw, 17.0f);
                }
#undef PN_KV
#undef PN_ONOFF
            }
            if (settings_scroll > 0) {
                draw_text(ren, f_gxs, tr("más arriba ↑", "more above ↑"), c_menu_selbg,
                          mx + 8.0f, LIST_MORE_ABOVE_Y);
            }
            if (settings_scroll + settings_visible < SETTINGS_MENU_COUNT) {
                draw_text(ren, f_gxs, tr("más abajo ↓", "more below ↓"), c_menu_selbg,
                          mx + 8.0f, LIST_MORE_BELOW_Y);
            }

            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr, tr("[B] Seleccionar  [A] Volver", "[B] Select  [A] Back"), s_version);

            /* Overlay de confirmacion (factory reset) sobre Settings ya
             * dibujado, mismo patron que el popup de Apagar/Reiniciar. */
            if (state == STATE_CONFIRM && confirm_return_state == STATE_SETTINGS) {
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 150);
                SDL_FRect dim_rect = {0, 0, (float)SCREEN_W, (float)SCREEN_H};
                SDL_RenderFillRect(ren, &dim_rect);
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);

                float box_w = 380.0f, box_h = 130.0f;
                float box_x = (SCREEN_W - box_w) / 2.0f;
                float box_y = (SCREEN_H - box_h) / 2.0f;
                draw_rounded_rect_filled(ren, box_x, box_y, box_w, box_h, 16.0f, g_theme.row_bg);
                draw_text_centered(ren, f_gpw, tr("¿Restablecer valores de fábrica?", "Factory reset?"),
                                   g_theme.text_light, SCREEN_W / 2.0f, box_y + 22.0f);
                draw_text_centered(ren, f_gpw, tr("Se reiniciará. Juegos y partidas no se borran.", "It will reboot. Games and saves are kept."),
                                   g_theme.text_light, SCREEN_W / 2.0f, box_y + 52.0f);
                draw_text_centered(ren, f_gpw, tr("[B] Si        [A] No", "[B] Yes       [A] No"),
                                   g_theme.accent, SCREEN_W / 2.0f, box_y + 98.0f);
            }

        } else if (state == STATE_BRIGHTNESS_CONFIG) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Calibrado de pantalla", "Screen Calibration"));

            {
                const bool gam_ok = panel_gamma_supported();
                const float RX = mx, RW = (float)SCREEN_W - 2.0f * mx;
                const float bw = RW - 32.0f;
                for (int r = 0; r < (gam_ok ? 2 : 1); r++) {
                    float ry = 60.0f + (float)r * 74.0f;
                    bool sel = (calib_row == r);
                    if (sel)
                        draw_rounded_rect_filled(ren, RX, ry, RW, 64.0f, 12.0f, g_theme.accent);
                    draw_rounded_rect_filled(ren, RX + (sel ? 2.0f : 0.0f), ry + (sel ? 2.0f : 0.0f),
                                             RW - (sel ? 4.0f : 0.0f), 64.0f - (sel ? 4.0f : 0.0f),
                                             sel ? 10.0f : 12.0f, g_theme.row_bg);
                    char vb[32];
                    const char *lbl;
                    float frac;
                    if (r == 0) {
                        lbl = tr("Brillo", "Brightness");
                        snprintf(vb, sizeof(vb), "%d%%", brightness_pct);
                        frac = brightness_pct / 100.0f;
                    } else {
                        lbl = "Gamma";
                        if (gamma_off == 0)
                            snprintf(vb, sizeof(vb), "%s", tr("0 (por defecto)", "0 (default)"));
                        else
                            snprintf(vb, sizeof(vb), "%+d", gamma_off / GAMMA_STEP);
                        frac = (float)(gamma_off + GAMMA_MAX) / (2.0f * (float)GAMMA_MAX);
                    }
                    draw_text(ren, f_gsm, lbl, sel ? g_theme.accent : g_theme.text_light, RX + 16.0f, ry + 9.0f);
                    draw_text_right(ren, f_ftr, vb, g_theme.text_light, RX + RW - 16.0f, ry + 8.0f);
                    draw_bar_rounded(ren, RX + 16.0f, ry + 36.0f, bw, 10.0f, frac, g_theme.accent, g_theme.text_light);
                    if (r == 1) {
                        draw_line(ren, RX + 16.0f + bw / 2.0f, ry + 32.0f, RX + 16.0f + bw / 2.0f, ry + 50.0f, g_theme.text_light);
                        draw_text(ren, f_gxs, tr("Más claro", "Lighter"), c_gray, RX + 16.0f, ry + 49.0f);
                        draw_text_right(ren, f_gxs, tr("Más oscuro", "Darker"), c_gray, RX + RW - 16.0f, ry + 49.0f);
                    }
                }

                /* Carta de ajuste: degradado, 16 escalones de gris y barras de color */
                draw_text(ren, f_gsm, tr("Carta de ajuste", "Test chart"), c_gray, RX, 216.0f);
                for (int i = 0; i < 150; i++) {
                    Uint8 v = (Uint8)(i * 255 / 149);
                    calib_fill(ren, RX + (float)i * 4.0f, 236.0f, 4.0f, 30.0f, v, v, v);
                }
                for (int i = 0; i < 16; i++) {
                    Uint8 v = (Uint8)(i * 17);
                    calib_fill(ren, RX + (float)i * 37.5f, 274.0f, 37.5f, 30.0f, v, v, v);
                }
                static const Uint8 bars[8][3] = {
                    {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {0, 255, 255},
                    {255, 0, 255}, {255, 255, 0}, {255, 255, 255}, {0, 0, 0}
                };
                for (int i = 0; i < 8; i++)
                    calib_fill(ren, RX + (float)i * 75.0f, 312.0f, 75.0f, 30.0f, bars[i][0], bars[i][1], bars[i][2]);
                draw_text(ren, f_ftr, tr("Elige el aspecto que prefieras. Los cambios se aplican al instante.",
                                         "Choose the look you like best. Changes apply instantly."),
                          c_gray, RX, 356.0f);
            }

            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            if (panel_gamma_supported())
                draw_footer(ren, f_ftr,
                    tr("[ARR/ABA] Elegir  [<>] Ajustar  [X] Restablecer  [B] Aplicar  [A] Volver",
                       "[UP/DOWN] Select  [<>] Adjust  [X] Reset  [B] Apply  [A] Back"), s_version);
            else
                draw_footer(ren, f_ftr,
                    tr("[<>] Ajustar  [X] Restablecer  [B] Aplicar  [A] Volver",
                       "[<>] Adjust  [X] Reset  [B] Apply  [A] Back"), s_version);

        } else if (state == STATE_PERF_CONFIG) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Rendimiento", "Performance"));
            /* Tres fichas en columnas: x 20..620, 240 px de alto, hueco de 8 px. */
            {
                SDL_Texture *const icons[3] = { perf_bolt_tex, perf_scale_tex, perf_battery_tex };
                const char *const name[3][2] = {
                    {"Máximo", "Maximum"}, {"Equilibrado", "Balanced"}, {"Ahorro", "Battery saver"} };
                const char *const desc[3][3][2] = {
                    { {"Máxima velocidad.", "Full speed."}, {"Mayor consumo", "Higher battery"}, {"de batería.", "consumption."} },
                    { {"La CPU se adapta", "CPU adapts"}, {"a la carga.", "to the load."}, {"Buen balance.", "Good balance."} },
                    { {"Mínima velocidad.", "Lowest speed."}, {"Mayor", "Longer battery"}, {"autonomía.", "life."} } };
                const char *const cpu[3][2] = { {"Máx", "Max"}, {"Adaptativa", "Adaptive"}, {"Mín", "Min"} };
                const char *const gpu[3][2] = { {"Máx", "Max"}, {"Máx", "Max"}, {"Mín", "Min"} };
                const float cgap = 8.0f, cw = (600.0f - 2.0f * cgap) / 3.0f, ch = 240.0f, cy0 = 108.0f;
                const SDL_Color dimc = cat_mix(g_theme.row_bg, g_theme.text_light, 0.60f);
                const float fh = (float)TTF_GetFontHeight(f_ftr);
                for (int i = 0; i < 3; i++) {
                    const float x = 20.0f + (float)i * (cw + cgap), cx = x + cw / 2.0f;
                    const bool sel = (i == perf_selected);
                    const SDL_Color fg = sel ? g_theme.text_on_accent : g_theme.text_light;
                    const SDL_Color sub = sel ? g_theme.text_on_accent : dimc;
                    draw_rounded_rect_filled(ren, x, cy0, cw, ch, 12.0f, sel ? g_theme.accent : g_theme.row_bg);
                    if (icons[i]) {
                        const SDL_Color ic = sel ? g_theme.text_on_accent : g_theme.accent;
                        SDL_FRect dst = { cx - 20.0f, cy0 + 22.0f, 40.0f, 40.0f };
                        SDL_SetTextureColorMod(icons[i], ic.r, ic.g, ic.b);
                        SDL_RenderTexture(ren, icons[i], NULL, &dst);
                    }
                    draw_text_centered(ren, f_title, name[i][current_lang], fg, cx,
                                       cy0 + 86.0f - (float)TTF_GetFontHeight(f_title) / 2.0f);
                    for (int k = 0; k < 3; k++)
                        draw_text_centered(ren, f_ftr, desc[i][k][current_lang], sub, cx,
                                           cy0 + 112.0f + (float)k * 17.0f - fh / 2.0f);
                    draw_line(ren, x + 14.0f, cy0 + 168.0f, x + cw - 14.0f, cy0 + 168.0f, sub);
                    draw_text(ren, f_ftr, "CPU", sub, x + 18.0f, cy0 + 186.0f - fh / 2.0f);
                    draw_text_right(ren, f_ftr, cpu[i][current_lang], fg, x + cw - 18.0f, cy0 + 186.0f - fh / 2.0f);
                    draw_text(ren, f_ftr, "GPU", sub, x + 18.0f, cy0 + 205.0f - fh / 2.0f);
                    draw_text_right(ren, f_ftr, gpu[i][current_lang], fg, x + cw - 18.0f, cy0 + 205.0f - fh / 2.0f);
                    if (i == g_cfg.perf_profile) {
                        draw_rounded_rect_filled(ren, cx - 3.0f, cy0 + ch + 12.0f, 6.0f, 6.0f, 3.0f, g_theme.accent);
                        draw_text_centered(ren, f_ftr, tr("En uso", "In use"), g_theme.accent, cx,
                                           cy0 + ch + 30.0f - fh / 2.0f);
                    }
                }
            }
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[DPAD] Elegir  [B] Aplicar  [A] Volver", "[DPAD] Choose  [B] Apply  [A] Back"), s_version);

        } else if (state == STATE_THEME_CONFIG) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Tema", "Theme"));
            float theme_item_h = 40.0f;
            float theme_y0 = 64.0f;
            int theme_visible = 8;
            int theme_scroll = 0;
            if (theme_selected >= theme_visible)
                theme_scroll = theme_selected - theme_visible + 1;
            if (theme_scroll > THEME_COUNT - theme_visible)
                theme_scroll = THEME_COUNT - theme_visible;
            if (theme_scroll < 0) theme_scroll = 0;
            for (int row = 0; row < theme_visible && (row + theme_scroll) < THEME_COUNT; row++) {
                int i = row + theme_scroll;
                float iy = theme_y0 + row * theme_item_h;
                bool sel = (i == theme_selected);
                SDL_Color swatch_c = THEMES[i].accent;
                SDL_Color labelc = sel ? THEMES[i].text_on_accent : c_menu_beige;
                int lw = 0, lh = 0;
                TTF_GetStringSize(f_ftr, THEME_NAMES[i][current_lang], 0, &lw, &lh);
                float pill_h = theme_item_h - 6.0f;
                float pill_top = iy - 3.0f;
                float text_y = pill_top + (pill_h - (float)lh) / 2.0f;
                float dot_y = pill_top + (pill_h - 20.0f) / 2.0f;
                if (sel) {
                    float pill_w = 48.0f + (float)lw + 30.0f;
                    draw_rounded_rect_filled(ren, mx - 10.0f, pill_top, pill_w, pill_h, pill_h / 2.0f, swatch_c);
                }
                draw_rounded_rect_filled(ren, mx + 8.0f, dot_y, 20.0f, 20.0f, 10.0f, swatch_c);
                draw_text(ren, f_ftr, THEME_NAMES[i][current_lang], labelc, mx + 40.0f, text_y);
            }
            if (theme_scroll > 0) {
                draw_text(ren, f_gxs, tr("más arriba ↑", "more above ↑"), c_menu_selbg,
                          mx + 8.0f, LIST_MORE_ABOVE_Y);
            }
            if (theme_scroll + theme_visible < THEME_COUNT) {
                draw_text(ren, f_gxs, tr("más abajo ↓", "more below ↓"), c_menu_selbg,
                          mx + 8.0f, LIST_MORE_BELOW_Y);
            }
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[DPAD] Elegir  [B] Aplicar  [A] Volver", "[DPAD] Choose  [B] Apply  [A] Back"), s_version);

        } else if (state == STATE_GAME_LIST) {
            if (games_scan_running && catalog_scan_poll()) {
                char keep[300] = "";
                if (games_selected >= 0 && games_selected < g_games_n)
                    safe_copy(keep, g_games[games_selected].path, sizeof(keep));
                catalog_load();
                games_scan_running = false;
                for (int gi = 0; gi < g_games_n; gi++)
                    if (strcmp(g_games[gi].path, keep) == 0) { games_selected = gi; break; }
                if (games_selected >= g_games_n)
                    games_selected = g_games_n ? g_games_n - 1 : 0;
                games_pt_idx = -1;
                cover_reset();
            }
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 2, tr("Catálogo Amiga", "Amiga Catalog"));
            const float g_item_h = 35.0f, g_y0 = 64.0f;
            const float g_lx = mx - 10.0f, g_list_w = 286.0f;
            const int g_visible = 10;
            const float g_ltop = g_y0 - 3.0f;
            const float g_lbot = g_y0 + (float)(g_visible - 1) * g_item_h + (g_item_h - 6.0f) - 3.0f;
            const float g_th = g_lbot - g_ltop;
            const float g_sb_x = g_lx + g_list_w + 8.0f;
            SDL_Color c_card = g_theme.row_bg;
            SDL_Color c_track = cat_mix(c_bg, c_menu_selbg, 0.30f);
            if (g_games_n == 0) {
                draw_text(ren, f_gsm,
                          games_scan_running ? tr("Escaneando biblioteca...", "Scanning library...")
                                             : tr("No hay juegos en la carpeta whdload", "No games in the whdload folder"),
                          c_gray, mx + 8.0f, g_y0);
            }
            int g_scroll = 0;
            if (games_selected >= g_visible) g_scroll = games_selected - g_visible + 1;
            if (g_scroll > g_games_n - g_visible) g_scroll = g_games_n - g_visible;
            if (g_scroll < 0) g_scroll = 0;
            int g_lh = TTF_GetFontHeight(f_gmed);
            for (int row = 0; row < g_visible && (row + g_scroll) < g_games_n; row++) {
                int i = row + g_scroll;
                float iy = g_y0 + row * g_item_h;
                bool sel = (i == games_selected);
                float pill_h = g_item_h - 6.0f;
                float pill_top = iy - 3.0f;
                float text_y = pill_top + (pill_h - (float)g_lh) / 2.0f;
                char st[96];
                cat_short_title(g_games[i].title, st, sizeof(st));
                if (sel) {
                    int st_w = 0, st_h = 0;
                    TTF_GetStringSize(f_gmed, st, 0, &st_w, &st_h);
                    float sel_w = (float)st_w + 28.0f;
                    if (sel_w > g_list_w) sel_w = g_list_w;
                    draw_rounded_rect_filled(ren, g_lx, pill_top, sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                {
                    SDL_Color tcol = sel ? c_menu_gold : c_menu_beige;
                    float tx = g_lx + 14.0f, t_avail = g_list_w - 28.0f;
                    int fw = 0, fh = 0;
                    if (sel) TTF_GetStringSize(f_gmed, st, 0, &fw, &fh);
                    if (sel && (float)fw > t_avail) {
                        /* Titulo largo: pausa, desplazamiento suave hasta el final, pausa y vuelta. */
                        float travel = (float)fw - t_avail;
                        static int mq_sel = -1;
                        static Uint64 mq_t0 = 0;
                        if (mq_sel != games_selected) { mq_sel = games_selected; mq_t0 = SDL_GetTicks(); }
                        const float pause_ms = 900.0f, leg_ms = travel / 45.0f * 1000.0f;
                        Uint64 cyc = (Uint64)(2.0f * (pause_ms + leg_ms)) + 1;
                        float t = (float)((SDL_GetTicks() - mq_t0) % cyc), u;
                        if (t < pause_ms) u = 0.0f;
                        else if (t < pause_ms + leg_ms) { u = (t - pause_ms) / leg_ms; u = u * u * (3.0f - 2.0f * u); }
                        else if (t < 2.0f * pause_ms + leg_ms) u = 1.0f;
                        else { u = 1.0f - (t - 2.0f * pause_ms - leg_ms) / leg_ms; u = u * u * (3.0f - 2.0f * u); }
                        SDL_Rect clip = { (int)tx, (int)pill_top, (int)t_avail, (int)pill_h };
                        SDL_SetRenderClipRect(ren, &clip);
                        draw_text(ren, f_gmed, st, tcol, tx - u * travel, text_y);
                        SDL_SetRenderClipRect(ren, NULL);
                    } else {
                        draw_text_truncated(ren, f_gmed, st, tcol, tx, text_y, t_avail);
                    }
                }
            }
            if (g_games_n > g_visible) {
                float th = g_th * (float)g_visible / (float)g_games_n;
                if (th < 24.0f) th = 24.0f;
                float pos = (float)g_scroll / (float)(g_games_n - g_visible);
                draw_rounded_rect_filled(ren, g_sb_x, g_ltop, 4.0f, g_th, 2.0f, c_track);
                draw_rounded_rect_filled(ren, g_sb_x, g_ltop + pos * (g_th - th), 4.0f, th, 2.0f, c_menu_selbg);
            }
            if (g_games_n > 0 && games_selected < g_games_n) {
                const CatGame *g = &g_games[games_selected];
                char pos_a[12], pos_b[16];
                snprintf(pos_a, sizeof(pos_a), "%d", games_selected + 1);
                snprintf(pos_b, sizeof(pos_b), " / %d", g_games_n);
                int pa_w = 0, pb_w = 0, pp_h = 0;
                TTF_GetStringSize(f_gsm, pos_a, 0, &pa_w, &pp_h);
                TTF_GetStringSize(f_gsm, pos_b, 0, &pb_w, &pp_h);
                float pos_x = g_sb_x + 4.0f - (float)(pa_w + pb_w);
                draw_text(ren, f_gsm, pos_a, c_menu_beige, pos_x, g_lbot + 6.0f);
                draw_text(ren, f_gsm, pos_b, c_gray, pos_x + (float)pa_w, g_lbot + 6.0f);

                float rx_g = g_sb_x + 4.0f + 12.0f;
                float rw_g = SCREEN_W - 20.0f - rx_g;

                /* Tarjeta superior: caratula + ficha */
                float c1_y = g_ltop, c1_h = 148.0f;
                draw_rounded_rect_filled(ren, rx_g, c1_y, rw_g, c1_h, 10.0f, c_card);
                float cb_x = rx_g + 10.0f, cb_y = c1_y + 2.0f, cb_w = 120.0f, cb_h = c1_h - 4.0f;
                cover_tick(ren, g, games_selected);
                float tw = 0.0f, th2 = 0.0f;
                if (s_cover_tex) SDL_GetTextureSize(s_cover_tex, &tw, &th2);
                if (s_cover_tex && tw > 0.0f && th2 > 0.0f) {
                    float sc = cb_w / tw;
                    if (cb_h / th2 < sc) sc = cb_h / th2;
                    float dw = tw * sc, dh = th2 * sc;
                    SDL_FRect cdst = { cb_x + (cb_w - dw) / 2.0f, cb_y + (cb_h - dh) / 2.0f, dw, dh };
                    SDL_RenderTexture(ren, s_cover_tex, NULL, &cdst);
                } else {
                    const char *ph_txt = (s_cover_state == COVER_NONE || s_cover_state == COVER_FAILED)
                        ? tr("SIN CARATULA", "NO COVER")
                        : tr("CARGANDO...", "LOADING...");
                    int ph_w = 0, ph_h = 0;
                    TTF_GetStringSize(f_gsm, ph_txt, 0, &ph_w, &ph_h);
                    draw_rounded_rect_outline(ren, cb_x, cb_y, cb_w, cb_h, 6.0f, 1.0f, c_track, c_card);
                    draw_text(ren, f_gsm, ph_txt, cat_mix(c_card, c_menu_beige, 0.40f),
                              cb_x + (cb_w - (float)ph_w) / 2.0f, cb_y + (cb_h - (float)ph_h) / 2.0f);
                }
                float sep_x = cb_x + cb_w + 8.0f;
                draw_line(ren, sep_x, c1_y + 10.0f, sep_x, c1_y + c1_h - 10.0f, c_track);
                float inf_x = sep_x + 12.0f, inf_r = rx_g + rw_g - 12.0f;

                char v_sys[24], v_ver[16], v_lang[16], v_size[24];
                if (g->identified) {
                    safe_copy(v_sys, (g->flags & GF_CD32) ? "CD32" : (g->flags & GF_CDTV) ? "CDTV"
                                     : (g->flags & GF_AGA) ? "AGA" : "OCS/ECS", sizeof(v_sys));
                    if (g->ver[0]) snprintf(v_ver, sizeof(v_ver), "V%s", g->ver);
                    else safe_copy(v_ver, "--", sizeof(v_ver));
                    if (g->lang[0]) {
                        v_lang[0] = (char)toupper((unsigned char)g->lang[0]);
                        v_lang[1] = (char)toupper((unsigned char)g->lang[1]);
                        v_lang[2] = '\0';
                    } else {
                        cat_langs_from_title(g->title, v_lang, sizeof(v_lang));
                        if (!v_lang[0]) safe_copy(v_lang, "EN", sizeof(v_lang));
                    }
                } else {
                    safe_copy(v_sys, "--", sizeof(v_sys));
                    safe_copy(v_ver, "--", sizeof(v_ver));
                    safe_copy(v_lang, "--", sizeof(v_lang));
                }
                if (g->size >= 1048576L) snprintf(v_size, sizeof(v_size), "%.1f MB", (double)g->size / 1048576.0);
                else snprintf(v_size, sizeof(v_size), "%ld KB", g->size / 1024L);
                const char *lbl[5] = { tr("SISTEMA", "SYSTEM"), tr("VERSIÓN", "VERSION"),
                                       tr("IDIOMA", "LANGUAGE"), tr("TIPO", "TYPE"), tr("TAMAÑO", "SIZE") };
                const char *val[5] = { v_sys, v_ver, v_lang, "WHDLoad", v_size };
                int xs_h = TTF_GetFontHeight(f_gsm), sm_h = TTF_GetFontHeight(f_gsm);
                for (int k = 0; k < 5; k++) {
                    float ry = c1_y + 12.0f + (float)k * 25.0f;
                    int lw = 0, lh = 0, vw = 0, vh = 0;
                    TTF_GetStringSize(f_gsm, lbl[k], 0, &lw, &lh);
                    TTF_GetStringSize(f_gsm, val[k], 0, &vw, &vh);
                    draw_text(ren, f_gsm, lbl[k], cat_mix(c_card, c_menu_beige, 0.40f), inf_x, ry + (25.0f - (float)xs_h) / 2.0f);
                    float vmax = (inf_r - inf_x) - (float)lw - 8.0f;
                    if ((float)vw > vmax)
                        draw_text_truncated(ren, f_gsm, val[k], c_menu_beige, inf_x + (float)lw + 8.0f,
                                            ry + (25.0f - (float)sm_h) / 2.0f, vmax);
                    else
                        draw_text(ren, f_gsm, val[k], c_menu_beige, inf_r - (float)vw,
                                  ry + (25.0f - (float)sm_h) / 2.0f);
                }

                /* Tarjeta central: titulo completo (+ NTSC/BETA) */
                float c3_h = 34.0f, c3_y = g_lbot - c3_h;
                float c2_y = c1_y + c1_h + 8.0f, c2_h = c3_y - 8.0f - c2_y;
                draw_rounded_rect_filled(ren, rx_g, c2_y, rw_g, c2_h, 10.0f, c_card);
                TTF_Font *f_ttl = f_title ? f_title : f_gmed;
                int ttl_lines = draw_text_wrapped(ren, f_ttl, g->title, c_menu_beige, rx_g + 12.0f, c2_y + 10.0f,
                                  rw_g - 24.0f, (float)(TTF_GetFontHeight(f_ttl) + 2));
                float fb_x = rx_g + 12.0f, fb_y = c2_y + c2_h - 28.0f;
                {
                    const MetaEntry *me = metadata_lookup(g->crc, g->title);
                    if (me) {
                        char chip[10][64];
                        int nchip = metadata_chips(me, chip, 10);
                        SDL_Color c_chip_bg = cat_mix(c_card, c_menu_beige, 0.30f);
                        float cx0 = rx_g + 12.0f, cx_max = rx_g + rw_g - 12.0f;
                        float cy = c2_y + 10.0f + (float)ttl_lines * (float)(TTF_GetFontHeight(f_ttl) + 2) + 4.0f;
                        float cy_max = (!g->identified || (g->flags & (GF_NTSC | GF_BETA)))
                                       ? fb_y - 4.0f : c2_y + c2_h - 8.0f;
                        float cx = cx0;
                        for (int ci = 0; ci < nchip; ci++) {
                            float bw = 0.0f, bh = 0.0f;
                            chip_fit(f_gsm, chip[ci], sizeof(chip[ci]), cx_max - cx0);
                            chip_size(f_gsm, chip[ci], &bw, &bh);
                            if (cx + bw > cx_max && cx > cx0) { cx = cx0; cy += bh + 5.0f; }
                            if (cy + bh > cy_max) break;
                            if (cx + bw > cx_max) continue;
                            cx += draw_chip(ren, f_gsm, chip[ci], cx, cy, c_menu_beige, c_chip_bg) + 5.0f;
                        }
                    }
                }
                if (!g->identified) {
                    draw_text(ren, f_gsm, tr("Sin identificar en los DAT", "Not found in the DATs"),
                              c_gray, fb_x, fb_y + 4.0f);
                } else {
                    if (g->flags & GF_NTSC)
                        fb_x += draw_badge(ren, f_badge, "NTSC", fb_x, fb_y, c_selbg, c_card) + 4.0f;
                    if (g->flags & GF_BETA)
                        fb_x += draw_badge(ren, f_badge, "BETA", fb_x, fb_y, c_selbg, c_card) + 4.0f;
                }

                /* Tarjeta inferior: tiempo de juego */
                if (games_pt_idx != games_selected) {
                    unsigned long pt = playtime_get(g->path, g->crc);
                    snprintf(games_pt_str, sizeof(games_pt_str), "%02luH %02luM %02luS",
                             pt / 3600, (pt % 3600) / 60, pt % 60);
                    games_pt_idx = games_selected;
                }
                draw_rounded_rect_filled(ren, rx_g, c3_y, rw_g, c3_h, 10.0f, c_card);
                int pt_tw_g = 0, pt_th_g = 0;
                TTF_GetStringSize(f_ttl, games_pt_str, 0, &pt_tw_g, &pt_th_g);
                float ck = 18.0f, cky = c3_y + (c3_h - ck) / 2.0f;
                float ckx = rx_g + (rw_g - (ck + 10.0f + (float)pt_tw_g)) / 2.0f;
                draw_rounded_rect_filled(ren, ckx, cky, ck, ck, ck / 2.0f, c_menu_selbg);
                float cxm = ckx + ck / 2.0f, cym = cky + ck / 2.0f;
                draw_line(ren, cxm, cym, cxm, cym - 5.0f, c_card);
                draw_line(ren, cxm + 1.0f, cym, cxm + 1.0f, cym - 5.0f, c_card);
                draw_line(ren, cxm, cym, cxm + 4.0f, cym, c_card);
                draw_line(ren, cxm, cym + 1.0f, cxm + 4.0f, cym + 1.0f, c_card);
                draw_text(ren, f_ttl, games_pt_str, c_menu_beige, ckx + ck + 10.0f,
                          c3_y + (c3_h - (float)TTF_GetFontHeight(f_ttl)) / 2.0f);
            }
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            /* Letra grande al saltar con izquierda/derecha */
            if (SDL_GetTicks() < s_letter_until && games_selected >= 0 && games_selected < g_games_n) {
                static TTF_Font *f_big = NULL;
                if (!f_big) f_big = TTF_OpenFont(FONT_PATH_BOLD, 56.0f);
                if (f_big) {
                    int ch = (unsigned char)g_games[games_selected].title[0];
                    char s[2] = { (char)(ch < 128 && SDL_isalpha(ch) ? SDL_toupper(ch) : '#'), '\0' };
                    int w = 0, hh = 0;
                    TTF_GetStringSize(f_big, s, 0, &w, &hh);
                    draw_rounded_rect_filled(ren, (SCREEN_W - 96.0f) / 2.0f, 192.0f, 96.0f, 96.0f, 12.0f, g_theme.row_bg);
                    /* Centrar la letra dibujada, no la caja de linea */
                    float lx = (SCREEN_W - (float)w) / 2.0f, ly = 240.0f - (float)hh / 2.0f;
                    int x0, x1, y0, y1, adv;
                    if (TTF_GetGlyphMetrics(f_big, (Uint32)s[0], &x0, &x1, &y0, &y1, &adv)) {
                        lx = SCREEN_W / 2.0f - (float)(x0 + x1) / 2.0f;
                        ly = 240.0f - ((float)TTF_GetFontAscent(f_big) - (float)(y0 + y1) / 2.0f);
                    }
                    draw_text(ren, f_big, s, g_theme.accent, lx, ly);
                }
            }
            if (s_del_path[0]) {
                SDL_FRect shade = { 0.0f, 58.0f, (float)SCREEN_W, 376.0f };
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 170);
                SDL_RenderFillRect(ren, &shade);
                /* Ancho segun el texto mas largo; lineas centradas */
                const char *l1 = tr("¿Borrar este título?", "Delete this title?");
                const char *l3 = tr("Se borran el fichero, la carátula, las partidas y el tiempo jugado.",
                                    "Deletes the file, cover art, saves and play time.");
                int w1 = 0, w2 = 0, w3 = 0, th = 0;
                TTF_GetStringSize(f_ftr, l1, 0, &w1, &th);
                TTF_GetStringSize(f_ftr, s_del_title, 0, &w2, &th);
                TTF_GetStringSize(f_ftr, l3, 0, &w3, &th);
                float tw = (float)SDL_max(w1, SDL_max(w2, w3));
                if (tw > 560.0f) tw = 560.0f;
                float bw = tw + 40.0f, bx = (SCREEN_W - bw) / 2.0f;
                float t2 = (float)w2 < tw ? (float)w2 : tw;
                draw_rounded_rect_filled(ren, bx, 176.0f, bw, 128.0f, 12.0f, g_theme.row_bg);
                draw_text(ren, f_ftr, l1, g_theme.accent, (SCREEN_W - (float)w1) / 2.0f, 194.0f);
                draw_text_truncated(ren, f_ftr, s_del_title, g_theme.text_light, (SCREEN_W - t2) / 2.0f, 230.0f, tw);
                draw_text(ren, f_ftr, l3, g_theme.text_light, (SCREEN_W - (float)w3) / 2.0f, 268.0f);
            }
            draw_footer(ren, f_ftr, s_del_path[0] ? tr("[B] Borrar  [A] Cancelar", "[B] Delete  [A] Cancel") :
                tr("[B] Lanzar  [X] Borrar  [DPAD] Navegar  [L1/R1] Pagina  [A] Volver",
                   "[B] Launch  [X] Delete  [DPAD] Navigate  [L1/R1] Page  [A] Back"), s_version);

        } else if (state == STATE_BLUETOOTH_CONFIG) {
            SDL_Color c_bt_card    = c_selbg;
            SDL_Color c_bt_dim     = {90, 84, 66, 255};
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Bluetooth", "Bluetooth"));
            {
                float toggle_y = 64.0f;
                float toggle_h = 34.0f;
                int lw = 0, lh = 0;
                TTF_GetStringSize(f_ftr, "Bluetooth", 0, &lw, &lh);
                const char *bt_status = bt_enabled ? tr("ACTIVADO", "ENABLED") : tr("DESACTIVADO", "DISABLED");
                int sw = 0, sh = 0;
                TTF_GetStringSize(f_ftr, bt_status, 0, &sw, &sh);
                float badge_pad = 10.0f;
                float badge_w = (float)sw + badge_pad * 2.0f;
                float badge_h = (float)sh + 6.0f;
                float label_pad = 16.0f;
                float badge_gap = 16.0f;
                float toggle_w = label_pad + (float)lw + badge_gap + badge_w + 12.0f;
                draw_rounded_rect_filled(ren, mx, toggle_y, toggle_w, toggle_h, toggle_h / 2.0f, c_bt_card);
                draw_text(ren, f_ftr, "Bluetooth", c_menu_gold, mx + label_pad, toggle_y + (toggle_h - (float)TTF_GetFontHeight(f_ftr)) / 2.0f);
                float badge_x = mx + toggle_w - 12.0f - badge_w;
                float badge_y = toggle_y + (toggle_h - badge_h) / 2.0f;
                SDL_Color badge_bg = bt_enabled ? g_theme.bg : g_theme.row_bg;
                draw_rounded_rect_filled(ren, badge_x, badge_y, badge_w, badge_h, badge_h / 2.0f, badge_bg);
                SDL_Color bt_status_c = bt_enabled ? c_green : c_white;
                draw_text(ren, f_ftr, bt_status, bt_status_c, badge_x + badge_pad, badge_y + 3.0f);
                if (bt_connected_mac[0] && bt_connected_name[0]) {
                    char paired_buf[80];
                    snprintf(paired_buf, sizeof(paired_buf), "%s %s", tr("Conectado a", "Connected to"), bt_connected_name);
                    int pw = 0, ph = 0;
                    TTF_GetStringSize(f_ftr, paired_buf, 0, &pw, &ph);
                    float pbadge_pad = 12.0f;
                    float pbadge_max_w = SCREEN_W - mx - (mx + toggle_w + 16.0f);
                    float pbadge_w = (float)pw + pbadge_pad * 2.0f;
                    if (pbadge_w > pbadge_max_w) pbadge_w = pbadge_max_w;
                    float pbadge_h = toggle_h;
                    draw_rounded_rect_filled(ren, mx + toggle_w + 16.0f, toggle_y, pbadge_w, pbadge_h, pbadge_h / 2.0f, c_bt_card);
                    draw_text_truncated(ren, f_ftr, paired_buf, c_menu_gold, mx + toggle_w + 16.0f + pbadge_pad, toggle_y + (pbadge_h - (float)ph) / 2.0f,
                                         pbadge_w - pbadge_pad * 2.0f);
                }
            }
            if (!bt_enabled) {
                draw_text(ren, f_ftr, tr("Bluetooth desactivado", "Bluetooth disabled"), c_menu_beige, mx, 116.0f);
            } else {
                draw_text(ren, f_ftr, tr("DISPOSITIVOS DISPONIBLES", "AVAILABLE DEVICES"), c_menu_selbg, mx, 112.0f);
                float bt_y0 = 134.0f;
                float bt_item_h = 30.0f;
                int bt_visible = 9;
                bool bt_show_up_indicator = false; /* se decide tras calcular bt_scroll */
                bool bt_has_more = bt_device_count > bt_visible;
                /* Si hay mas de los que caben, se reserva la ultima fila
                 * solo para el indicador "+N mas" (nunca comparte fila con
                 * un dispositivo real, evita solapar con su dBm). */
                int bt_list_rows = bt_has_more ? bt_visible - 1 : bt_visible;
                int bt_scroll = 0;
                if (bt_selected >= bt_list_rows)
                    bt_scroll = bt_selected - bt_list_rows + 1;
                if (bt_scroll > bt_device_count - bt_list_rows)
                    bt_scroll = bt_device_count - bt_list_rows;
                if (bt_scroll < 0) bt_scroll = 0;
                bt_show_up_indicator = (bt_scroll > 0);
                if (bt_show_up_indicator) {
                    draw_text_right(ren, f_gxs, tr("más arriba ↑", "more above ↑"), c_menu_selbg,
                                     SCREEN_W - mx - 6.0f, 112.0f);
                }
                {
                    float target_y = bt_y0 + (bt_selected - bt_scroll) * bt_item_h;
                    bt_cursor_y = target_y;
                }
                for (int row = 0; row < bt_list_rows && (row + bt_scroll) < bt_device_count; row++) {
                    int i = row + bt_scroll;
                    float iy = bt_y0 + row * bt_item_h;
                    float row_h = bt_item_h - 4.0f;
                    float ty = iy - 4.0f + (row_h - (float)TTF_GetFontHeight(f_ftr)) / 2.0f;
                    const char *label = bt_devices[i].name[0] ? bt_devices[i].name : bt_devices[i].mac;
                    bool sel = (i == bt_selected);
                    bool connected = (bt_connected_mac[0] && !strcmp(bt_connected_mac, bt_devices[i].mac));
                    if (connected) {
                        /* Sin capsula de fondo aqui: el estado de
                         * emparejado/conectado ya se muestra en la pildora
                         * de arriba; el texto en verde/dorado de la fila
                         * basta como indicador, evita informacion duplicada. */
                    } else if (sel) {
                        int lbl_w = 0, lbl_h = 0;
                        TTF_GetStringSize(f_ftr, label, 0, &lbl_w, &lbl_h);
                        float pill_pad = 10.0f;
                        float pill_x = mx + 4.0f - pill_pad;
                        float pill_w = (float)lbl_w + pill_pad * 2.0f;
                        draw_rounded_rect_filled(ren, pill_x, bt_cursor_y - 4.0f, pill_w, row_h, row_h / 2.0f, c_menu_selbg);
                    }
                    SDL_Color labelc = connected ? c_menu_gold : (sel ? c_menu_gold : c_menu_beige);
                    draw_text(ren, f_ftr, label, labelc, mx + 4.0f, ty);
                    if (connected) {
                        /* Sin badge aqui: ya se muestra "Emparejado: <nombre>"
                         * en la pildora de arriba, este texto era redundante. */
                    } else if (bt_devices[i].has_rssi) {
                        char rbuf[16];
                        snprintf(rbuf, sizeof(rbuf), "%d dBm", bt_devices[i].rssi);
                        draw_text_right(ren, f_ftr, rbuf, c_menu_selbg, SCREEN_W - mx - 6.0f, ty);
                    }
                }
                if (bt_scroll + bt_list_rows < bt_device_count) {
                    char more_buf[32];
                    snprintf(more_buf, sizeof(more_buf), "+ %d %s", bt_device_count - (bt_scroll + bt_list_rows), tr("dispositivos mas", "more devices"));
                    draw_text(ren, f_gxs, more_buf, c_menu_selbg, mx + 4.0f, bt_y0 + bt_list_rows * bt_item_h + 4.0f);
                }
                if (bt_device_count == 0 && !bt_scanning) {
                    draw_text(ren, f_ftr, tr("Ningun dispositivo encontrado", "No devices found"), c_menu_beige, mx, bt_y0);
                }
                if (bt_connecting) {
                    char cbuf[96];
                    snprintf(cbuf, sizeof(cbuf), "%s %s...", tr("Conectando a", "Connecting to"), bt_devices[bt_selected].name[0] ? bt_devices[bt_selected].name : bt_devices[bt_selected].mac);
                    draw_text(ren, f_ftr, cbuf, c_menu_selbg, mx, 392.0f);
                } else if (bt_connect_status[0]) {
                    draw_text(ren, f_ftr, bt_connect_status, c_menu_selbg, mx, 392.0f);
                }
                if (bt_scanning) {
                    float sp_cx = mx + 6.0f;
                    float sp_cy = 423.0f;
                    float sp_r = 6.0f;
                    int active = (int)((now_ticks / 100) % 8);
                    for (int d = 0; d < 8; d++) {
                        float ang = (float)d * (2.0f * 3.14159265f / 8.0f);
                        float dx = sp_cx + sp_r * SDL_cosf(ang);
                        float dy = sp_cy + sp_r * SDL_sinf(ang);
                        int dist = (d - active + 8) % 8;
                        float sp_t = (float)(7 - dist) / 7.0f; /* 0=mas tenue, 1=punto activo */
                        SDL_Color dotc = {
                            (Uint8)(60 + sp_t * (183 - 60)),
                            (Uint8)(80 + sp_t * (221 - 80)),
                            (Uint8)(50 + sp_t * (91 - 50)),
                            255
                        };
                        draw_rect_filled(ren, dx - 1.5f, dy - 1.5f, 3.0f, 3.0f, dotc);
                    }
                    draw_text(ren, f_ftr, tr("Buscando dispositivos...", "Searching for devices..."), c_menu_beige, mx + 20.0f, 416.0f);
                }
            }
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[DPAD] Elegir  [B] Conectar  [SELECT] Activar  [A] Volver", "[DPAD] Choose  [B] Connect  [SELECT] Toggle  [A] Back"), s_version);
        } else if (state == STATE_TIMEZONE_CONFIG) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Zona horaria", "Time Zone"));

            float tz_y0 = 60.0f;
            float tz_item_h = 20.0f;
            int tz_visible = 18;
            int tz_scroll = 0;
            if (timezone_selected >= tz_visible)
                tz_scroll = timezone_selected - tz_visible + 1;
            if (tz_scroll > TIMEZONE_LIST_COUNT - tz_visible)
                tz_scroll = TIMEZONE_LIST_COUNT - tz_visible;
            if (tz_scroll < 0) tz_scroll = 0;

            if (tz_scroll > 0) {
                draw_text(ren, f_gxs, tr("más arriba ↑", "more above ↑"), c_menu_selbg,
                          mx + 8.0f, LIST_MORE_ABOVE_Y);
            }
            if (tz_scroll + tz_visible < TIMEZONE_LIST_COUNT) {
                draw_text(ren, f_gxs, tr("más abajo ↓", "more below ↓"), c_menu_selbg,
                          mx + 8.0f, LIST_MORE_BELOW_Y);
            }

            {
                float target_y = tz_y0 + (timezone_selected - tz_scroll) * tz_item_h;
                tz_cursor_y = target_y;
            }

            for (int row = 0; row < tz_visible && (row + tz_scroll) < TIMEZONE_LIST_COUNT; row++) {
                int i = row + tz_scroll;
                float iy = tz_y0 + row * tz_item_h;
                bool sel = (i == timezone_selected);
                bool active = !strcmp(TIMEZONE_LIST[i].tz_name, timezone_current);
                int text_w = 0, text_h = 0;
                TTF_GetStringSize(f_ftr, TIMEZONE_LIST[i].label[current_lang], 0, &text_w, &text_h);
                float ty = iy - 3.0f + (tz_item_h + 2.0f - (float)TTF_GetFontHeight(f_ftr)) / 2.0f;
                if (sel) {
                    float sel_w = (float)text_w + 42.0f;
                    float pill_h = tz_item_h + 2.0f;
                    draw_rounded_rect_filled(ren, mx - 10.0f, tz_cursor_y - 3.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                SDL_Color labelc = sel ? c_menu_gold : c_menu_beige;
                draw_text(ren, f_ftr, TIMEZONE_LIST[i].label[current_lang], labelc, mx + 8.0f, ty);
                if (active)
                    {
                        SDL_Color ckc = sel ? c_menu_gold : c_menu_selbg;
                        float ckx = mx + 8.0f + (float)text_w + 10.0f;
                        float cky = iy + 8.0f;
                        draw_line(ren, ckx, cky, ckx + 4.0f, cky + 4.0f, ckc);
                        draw_line(ren, ckx, cky + 1.0f, ckx + 4.0f, cky + 5.0f, ckc);
                        draw_line(ren, ckx + 4.0f, cky + 4.0f, ckx + 11.0f, cky - 4.0f, ckc);
                        draw_line(ren, ckx + 4.0f, cky + 5.0f, ckx + 11.0f, cky - 3.0f, ckc);
                    }
            }

            /* Panel derecho: hora en vivo de la zona resaltada por el cursor */
            {
                float tzp_x = mx + mw + 30.0f;
                if (timezone_selected != tz_preview_last_sel || now_ticks - tz_preview_last_time > 1000) {
                    get_time_in_tz(TIMEZONE_LIST[timezone_selected].tz_name, tz_preview_buf, sizeof(tz_preview_buf));
                    tz_preview_last_sel = timezone_selected;
                    tz_preview_last_time = now_ticks;
                }
                draw_text(ren, f_ftr, tr("Hora actual", "Current time"), c_menu_beige, tzp_x, tz_y0);
                draw_text(ren, f_glg, tz_preview_buf, c_menu_selbg, tzp_x, tz_y0 + 22.0f);
                draw_text(ren, f_ftr, TIMEZONE_LIST[timezone_selected].label[current_lang], c_menu_beige, tzp_x, tz_y0 + 66.0f);
            }

            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[B] Aplicar  [A] Volver  [L1/R1] Salto x5", "[B] Apply  [A] Back  [L1/R1] Jump x5"), s_version);

        } else if (state == STATE_SCREENDIM_CONFIG) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Ahorro de pantalla", "Screen Dimming"));

            float dim_y0 = 70.0f;
            float dim_item_h = 46.0f;
            float dim_bar_w = 220.0f;
            float dim_bar_h = 10.0f;

            {
                float target_y = dim_y0 + dim_field_selected * dim_item_h;
                dim_cursor_y = target_y;
            }

            {
                float iy = dim_y0;
                bool sel = (dim_field_selected == 0);
                SDL_Color labelc = sel ? c_menu_gold : c_menu_beige;
                const char *dim_val_disp = DIM_TIMEOUT_LABELS[dim_timeout_selected][current_lang];
                if (sel) {
                    int lw = 0, lh = 0, vw = 0, vh = 0;
                    TTF_GetStringSize(f_ftr, tr("Atenuar tras", "Dim after"), 0, &lw, &lh);
                    TTF_GetStringSize(f_ftr, dim_val_disp, 0, &vw, &vh);
                    float sel_w = (float)(lw > vw ? lw : vw) + 40.0f;
                    float pill_h = dim_item_h - 2.0f;
                    draw_rounded_rect_filled(ren, mx - 14.0f, dim_cursor_y - 4.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                float hh0 = (float)TTF_GetFontHeight(f_ftr);
                float ty0 = iy - 4.0f + (dim_item_h - 2.0f - (16.0f + hh0)) / 2.0f;
                draw_text(ren, f_ftr, tr("Atenuar tras", "Dim after"), labelc, mx + 8.0f, ty0);
                draw_text(ren, f_ftr, dim_val_disp, labelc, mx + 8.0f, ty0 + 16.0f);
            }

            {
                float iy = dim_y0 + dim_item_h;
                bool sel = (dim_field_selected == 1);
                SDL_Color labelc = sel ? c_menu_gold : c_menu_beige;
                if (sel) {
                    int lw = 0, lh = 0;
                    TTF_GetStringSize(f_ftr, tr("Brillo al atenuar", "Brightness when dimmed"), 0, &lw, &lh);
                    float bar_total_w = dim_bar_w + 10.0f + 40.0f; /* barra + gap + "100%" aprox */
                    float sel_w = ((float)lw > bar_total_w ? (float)lw : bar_total_w) + 40.0f;
                    float pill_h = dim_item_h + 2.0f;
                    draw_rounded_rect_filled(ren, mx - 14.0f, dim_cursor_y - 8.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                float hh1 = (float)TTF_GetFontHeight(f_ftr);
                float blk1 = (16.0f + hh1 > 30.0f) ? 16.0f + hh1 : 30.0f;
                float ty1 = iy - 8.0f + (dim_item_h + 2.0f - blk1) / 2.0f;
                draw_text(ren, f_ftr, tr("Brillo al atenuar", "Brightness when dimmed"),
                          labelc, mx + 8.0f, ty1);
                float bar_x = mx + 8.0f;
                float bar_y = ty1 + 20.0f;
                float frac = dim_percent / 100.0f;
                draw_bar_rounded(ren, bar_x, bar_y, dim_bar_w, dim_bar_h, frac, c_selbg, labelc);
                char valbuf[8];
                snprintf(valbuf, sizeof(valbuf), "%d%%", dim_percent);
                draw_text(ren, f_ftr, valbuf, labelc, bar_x + dim_bar_w + 10.0f, ty1 + 16.0f);
            }

            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[B] Guardar  [A] Volver", "[B] Save  [A] Back"), s_version);

        } else if (state == STATE_BACKUP_MENU) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Copia de seguridad", "Backup"));
            float bkm_y0 = 64.0f;
            float bkm_item_h = 34.0f;
            {
                float target_y = bkm_y0 + backup_selected * bkm_item_h;
                bkm_cursor_y = target_y;
            }
            for (int i = 0; i < BACKUP_MENU_COUNT; i++) {
                float iy = bkm_y0 + i * bkm_item_h;
                float ty = iy - 5.0f + (bkm_item_h - 4.0f - (float)TTF_GetFontHeight(f_ftr)) / 2.0f;
                if (i == backup_selected) {
                    int text_w = 0, text_h = 0;
                    TTF_GetStringSize(f_ftr, BACKUP_MENU_ITEMS[i][current_lang], 0, &text_w, &text_h);
                    float sel_w = (float)text_w + 32.0f;
                    float pill_h = bkm_item_h - 4.0f;
                    draw_rounded_rect_filled(ren, mx - 10.0f, bkm_cursor_y - 5.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                    draw_text(ren, f_ftr, BACKUP_MENU_ITEMS[i][current_lang], c_menu_gold, mx + 8.0f, ty);
                } else {
                    draw_text(ren, f_ftr, BACKUP_MENU_ITEMS[i][current_lang], c_menu_beige, mx + 8.0f, ty);
                }
            }
            if (backup_creating) {
                draw_text_animdots(ren, f_ftr, tr("Generando copia de seguridad", "Creating backup"),
                          c_white, mx, bkm_y0 + BACKUP_MENU_COUNT * bkm_item_h + 20.0f, now_ticks);
            } else if (backup_msg_until > 0 && SDL_GetTicks() < backup_msg_until) {
                char msgbuf[128];
                SDL_Color msgc;
                SDL_Color c_red = g_theme.alert;
                if (backup_created_name[0]) {
                    snprintf(msgbuf, sizeof(msgbuf), "%s: %s%s",
                             tr("Copia creada", "Backup created"),
                             BACKUP_DIR "/", backup_created_name);
                    msgc = c_green;
                } else {
                    safe_copy(msgbuf, tr("Error al crear la copia de seguridad", "Error creating backup"), sizeof(msgbuf));
                    msgc = c_red;
                }
                draw_text_truncated(ren, f_ftr, msgbuf,
                          msgc, mx, bkm_y0 + BACKUP_MENU_COUNT * bkm_item_h + 20.0f, SCREEN_W - 40.0f);
            }
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr, tr("[B] Seleccionar  [A] Volver", "[B] Select  [A] Back"), s_version);

        } else if (state == STATE_BACKUP_LIST || (state == STATE_CONFIRM && confirm_return_state == STATE_BACKUP_LIST)) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 4, tr("Restaurar copia", "Restore Backup"));
            float bkl_y0 = 64.0f;
            float bkl_item_h = 26.0f;
            if (backup_count == 0) {
                draw_text(ren, f_ftr, tr("No hay copias disponibles", "No backups available"), c_gray, mx, bkl_y0);
            } else {
                {
                    float target_y = bkl_y0 + backup_list_selected * bkl_item_h;
                    bkl_cursor_y = target_y;
                }
                for (int i = 0; i < backup_count; i++) {
                    float iy = bkl_y0 + i * bkl_item_h;
                    if (i == backup_list_selected) {
                        int text_w = 0, text_h = 0;
                        TTF_GetStringSize(f_ftr, backup_list[i], 0, &text_w, &text_h);
                        float sel_w = (float)text_w + 32.0f;
                        float pill_h = 32.0f;
                        float pill_y = bkl_cursor_y - (pill_h - bkl_item_h) / 2.0f - 5.0f;
                        float text_y = pill_y + (pill_h - (float)text_h) / 2.0f;
                        draw_rounded_rect_filled(ren, mx - 10.0f, pill_y,
                                         sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                        draw_text(ren, f_ftr, backup_list[i], c_menu_gold, mx + 8.0f, text_y);
                    } else {
                        draw_text(ren, f_ftr, backup_list[i], c_gray, mx + 8.0f, iy);
                    }
                }
            }
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr, tr("[B] Restaurar  [X] Eliminar  [A] Volver", "[B] Restore  [X] Delete  [A] Back"), s_version);

            /* Overlay de confirmacion (restaurar/eliminar backup) sobre la
             * lista de copias ya dibujada, mismo patron que el popup de
             * Apagar/Reiniciar. */
            if (state == STATE_CONFIRM &&
                (confirm_target == BACKUP_ACTION_RESTORE || confirm_target == BACKUP_ACTION_DELETE)) {
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 150);
                SDL_FRect dim_rect = {0, 0, (float)SCREEN_W, (float)SCREEN_H};
                SDL_RenderFillRect(ren, &dim_rect);
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);

                char bkl_confirm_label[144];
                snprintf(bkl_confirm_label, sizeof(bkl_confirm_label),
                         confirm_target == BACKUP_ACTION_RESTORE
                             ? tr("¿Restaurar %s?", "Restore %s?")
                             : tr("¿Eliminar %s?", "Delete %s?"),
                         confirm_backup_filename);

                float box_w = 320.0f, box_h = 100.0f;
                float box_x = (SCREEN_W - box_w) / 2.0f;
                float box_y = (SCREEN_H - box_h) / 2.0f;
                draw_rounded_rect_filled(ren, box_x, box_y, box_w, box_h, 16.0f, g_theme.row_bg);
                draw_text_centered(ren, f_ftr, bkl_confirm_label, g_theme.text_light,
                                   SCREEN_W / 2.0f, box_y + 30.0f);
                draw_text_centered(ren, f_ftr, tr("[B] Si        [A] No", "[B] Yes       [A] No"),
                                   g_theme.accent, SCREEN_W / 2.0f, box_y + 66.0f);
            }

        } else if (state == STATE_AREXX_LIST) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 2, tr("ARexx Scripts", "ARexx Scripts"));
            float arx_y0 = 64.0f;
            float arx_item_h = 34.0f;
            if (arexx_count == 0) {
                draw_text(ren, f_ftr, tr("No hay scripts disponibles", "No scripts available"), c_gray, mx, arx_y0);
            } else {
                SDL_Color c_white_icon = {255, 255, 255, 255};
                float icon_size = 20.0f;
                float icon_gap = 26.0f;
                float pill_h_ref = 26.0f;
                float text_x = mx + icon_size + icon_gap;
                for (int i = 0; i < arexx_count; i++) {
                    float iy = arx_y0 + i * arx_item_h;
                    if (arexx_icon_tex) {
                        SDL_SetTextureColorMod(arexx_icon_tex, c_white_icon.r, c_white_icon.g, c_white_icon.b);
                        SDL_FRect icon_dst = {mx, iy + (pill_h_ref - icon_size) / 2.0f, icon_size, icon_size};
                        SDL_RenderTexture(ren, arexx_icon_tex, NULL, &icon_dst);
                    }
                    int text_w = 0, text_h = 0;
                    TTF_GetStringSize(f_garx, arexx_scripts[i].filename, 0, &text_w, &text_h);
                    float row_h = 26.0f;
                    float text_y = iy + (row_h - (float)text_h) / 2.0f;
                    if (i == arexx_selected) {
                        float sel_w = (float)text_w + 32.0f;
                        float pill_x0 = text_x - 16.0f;
                        float text_draw_x = pill_x0 + (sel_w - (float)text_w) / 2.0f;
                        draw_rounded_rect_filled(ren, pill_x0, iy, sel_w, row_h, row_h / 2.0f, c_menu_selbg);
                        draw_text(ren, f_garx, arexx_scripts[i].filename, c_menu_gold, text_draw_x, text_y);
                    } else {
                        draw_text(ren, f_garx, arexx_scripts[i].filename, c_gray, text_x, text_y);
                    }
                }
                if (arexx_md5_cached_for != arexx_selected) {
                    compute_script_md5(arexx_scripts[arexx_selected].filename, arexx_md5, sizeof(arexx_md5));
                    arexx_md5_cached_for = arexx_selected;
                }
                char md5_line[64];
                snprintf(md5_line, sizeof(md5_line), "MD5: %s", arexx_md5);
                const char *desc_line = arexx_scripts[arexx_selected].desc[current_lang];
                float box_pad = 16.0f;
                int md5_w = 0, md5_h = 0;
                TTF_GetStringSize(f_ftr, md5_line, 0, &md5_w, &md5_h);
                float box_w = (float)md5_w + box_pad * 2.0f;
                if (box_w < 240.0f) box_w = 240.0f;
                if (box_w > SCREEN_W - mx * 2.0f) box_w = SCREEN_W - mx * 2.0f;
                float desc_max_w = box_w - box_pad * 2.0f;
                float desc_line_h = 16.0f;
                float desc_max_line_w = 0.0f;
                if (arexx_desc_cached_for != arexx_selected || arexx_desc_cached_lang != current_lang) {
                    arexx_desc_lines_cached = measure_text_wrapped(f_ftr, desc_line, desc_max_w, &arexx_desc_max_line_w_cached);
                    arexx_desc_cached_for = arexx_selected;
                    arexx_desc_cached_lang = current_lang;
                }
                int desc_lines = arexx_desc_lines_cached;
                desc_max_line_w = arexx_desc_max_line_w_cached;
                float box_h = box_pad + (float)desc_lines * desc_line_h + 6.0f + (float)md5_h + box_pad;
                float box_x = SCREEN_W - mx - box_w;
                float box_y = 438.0f - 12.0f - box_h;
                draw_rounded_rect_filled(ren, box_x, box_y, box_w, box_h, 12.0f, g_theme.row_bg);
                draw_text_wrapped(ren, f_ftr, desc_line, c_gray, box_x + box_pad, box_y + box_pad, desc_max_w, desc_line_h);
                draw_text(ren, f_ftr, md5_line, c_gray, box_x + box_pad, box_y + box_pad + (float)desc_lines * desc_line_h + 6.0f);
            }
            char arx_counter[24];
            snprintf(arx_counter, sizeof(arx_counter), "%d %s %d", arexx_count, tr("de", "of"), AREXX_MAX_SCRIPTS);
            draw_text(ren, f_ftr, arx_counter, c_gray, mx, 418.0f);
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr, tr("[B] Ejecutar  [A] Volver", "[B] Run  [A] Back"), s_version);

        } else if (state == STATE_AREXX_RUN) {
            int arexx_still_running = (poll_arexx_script(&arexx_output, &arexx_output_len, &arexx_output_cap) == 0);
            /* Scroll continuo mientras se mantiene D-pad/stick, leido por
             * estado (no por evento) para no depender de transiciones ni
             * de rafagas de eventos del hardware. Velocidad fija por
             * ARXR_SCROLL_REPEAT_MS, sin delay inicial: arranca en cuanto
             * se detecta la direccion mantenida. */
            if (!arexx_still_running && joy) {
                Uint8 arxr_hat = SDL_GetJoystickHat(joy, 0);
                Sint16 arxr_ay = SDL_GetJoystickAxis(joy, 1);
                int arxr_dir = 0;
                if ((arxr_hat & SDL_HAT_UP) || arxr_ay < -16000) arxr_dir = -1;
                else if ((arxr_hat & SDL_HAT_DOWN) || arxr_ay > 16000) arxr_dir = 1;
                if (arxr_dir != 0) {
                    if (now_ticks >= arxr_scroll_next_tick) {
                        arexx_scroll += arxr_dir;
                        if (arexx_scroll < 0) arexx_scroll = 0;
                        arexx_user_scrolled = 1;
                        arxr_scroll_next_tick = now_ticks + ARXR_SCROLL_REPEAT_MS;
                    }
                } else {
                    arxr_scroll_next_tick = 0;
                }
            }
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Ejecutando Script", "Running Script"));
            draw_text(ren, f_ftr, arexx_scripts[arexx_selected].filename, c_menu_selbg, mx, 60.0f);
            if (arexx_still_running) {
                int fname_w = 0, fname_h = 0;
                TTF_GetStringSize(f_ftr, arexx_scripts[arexx_selected].filename, 0, &fname_w, &fname_h);
                draw_text_animdots(ren, f_gxs, tr("Ejecutando", "Running"), c_gray, mx + (float)fname_w + 16.0f, 62.0f, SDL_GetTicks());
            }
            float arxr_y0 = 90.0f;
            float arxr_line_h = 18.0f;
            if (arexx_output && arexx_output_len > 0 && arexx_output_len != arxr_cached_len) {
                free(arxr_cached_lines);
                free(arxr_cached_wrap);
                free(arxr_cached_tmp);
                arxr_cached_lines = NULL;
                arxr_cached_wrap = NULL;
                arxr_cached_wrap_n = 0;
                arxr_cached_nlines = 0;
                arxr_cached_tmp = malloc(arexx_output_len + 1);
                if (arxr_cached_tmp) {
                    memcpy(arxr_cached_tmp, arexx_output, arexx_output_len + 1);
                    int est_lines = 1;
                    for (size_t k = 0; k < arexx_output_len; k++)
                        if (arxr_cached_tmp[k] == '\n') est_lines++;
                    arxr_cached_lines = malloc(sizeof(char *) * (size_t)est_lines);
                    if (arxr_cached_lines) {
                        char *tok = strtok(arxr_cached_tmp, "\n");
                        while (tok && arxr_cached_nlines < est_lines) {
                            arxr_cached_lines[arxr_cached_nlines++] = tok;
                            tok = strtok(NULL, "\n");
                        }
                    }
                }
                if (arxr_cached_nlines > 0) {
                    /* Wrap real (no truncado): cada linea logica larga se parte en
                     * N segmentos visuales que caben en pantalla, cortando en el
                     * ultimo espacio disponible para no partir palabras. Cada
                     * segmento guarda el indice de su linea logica de origen
                     * (arxr_cached_lines[di]) para heredar el color correcto. */
                    const float arxr_avail_w = (float)SCREEN_W - mx - mx;
                    int wrap_cap = arxr_cached_nlines * 2;
                    arxr_cached_wrap = malloc(sizeof(ArxrWrapSeg) * (size_t)wrap_cap);
                    arxr_cached_wrap_n = 0;
                    if (arxr_cached_wrap) {
                        for (int di = 0; di < arxr_cached_nlines; di++) {
                            const char *src = arxr_cached_lines[di];
                            const char *cursor = src;
                            size_t remaining_len = strlen(src);
                            do {
                                int fit_w = 0; size_t fit_len = 0;
                                if (remaining_len > 0)
                                    TTF_MeasureString(f_gsm, cursor, remaining_len, (int)arxr_avail_w, &fit_w, &fit_len);
                                if (remaining_len > 0 && fit_len == 0) fit_len = 1; /* progreso garantizado */
                                size_t break_len = fit_len;
                                if (fit_len < remaining_len) {
                                    size_t last_space = 0; int found_space = 0;
                                    for (size_t k = 0; k < fit_len; k++)
                                        if (cursor[k] == ' ') { last_space = k; found_space = 1; }
                                    if (found_space && last_space > 0) break_len = last_space;
                                }
                                if (arxr_cached_wrap_n >= wrap_cap) {
                                    wrap_cap *= 2;
                                    ArxrWrapSeg *tmp = realloc(arxr_cached_wrap, sizeof(ArxrWrapSeg) * (size_t)wrap_cap);
                                    if (!tmp) break;
                                    arxr_cached_wrap = tmp;
                                }
                                size_t copy_len = break_len < sizeof(arxr_cached_wrap[0].text) - 1 ? break_len : sizeof(arxr_cached_wrap[0].text) - 1;
                                memcpy(arxr_cached_wrap[arxr_cached_wrap_n].text, cursor, copy_len);
                                arxr_cached_wrap[arxr_cached_wrap_n].text[copy_len] = 0;
                                arxr_cached_wrap[arxr_cached_wrap_n].src = di;
                                arxr_cached_wrap_n++;
                                cursor += break_len;
                                remaining_len -= break_len;
                                while (remaining_len > 0 && *cursor == ' ') { cursor++; remaining_len--; }
                            } while (remaining_len > 0);
                        }
                    }
                }
                arxr_cached_len = arexx_output_len;
            }
            int arxr_nlines = arxr_cached_wrap_n;
            ArxrWrapSeg *arxr_wrap = arxr_cached_wrap;
            if (arexx_output_len == 0) { arxr_nlines = 0; arxr_wrap = NULL; } /* run recien reiniciado: pantalla en blanco, igual que el comportamiento original */
            int arxr_max_visible = (int)((438.0f - arxr_y0) / arxr_line_h);
            if (arxr_max_visible < 1) arxr_max_visible = 1;
            int arxr_max_scroll = (arxr_nlines <= arxr_max_visible) ? 0 : (arxr_nlines - arxr_max_visible);
            if (!arexx_user_scrolled) {
                arexx_scroll = arxr_max_scroll;
            } else if (arexx_scroll > arxr_max_scroll) {
                arexx_scroll = arxr_max_scroll;
            }
            int arxr_start = arexx_scroll;
            KsData ks_d;
            bool ks_view = false;
            const bool ks_script = strcmp(arexx_scripts[arexx_selected].filename, "kickstart_check.sh") == 0;
            if (ks_script && !arexx_still_running && arexx_output && arexx_output_len > 0)
                ks_view = ks_parse(arexx_output, &ks_d);
            SDL_Color c_arxr_lime = c_selbg;
            SDL_Color c_arxr_red  = g_theme.alert;
            if (ks_view) {
                int ks_fw = 0, ks_fh = 0;
                TTF_GetStringSize(f_ftr, arexx_scripts[arexx_selected].filename, 0, &ks_fw, &ks_fh);
                ks_draw(ren, &ks_d, mx, mx + (float)ks_fw + 14.0f, f_title, f_gmed, f_gsm, f_gxsm);
            } else if (arxr_wrap && !(ks_script && arexx_still_running))
                for (int i = arxr_start; i < arxr_nlines && (i - arxr_start) < arxr_max_visible; i++) {
                    const char *src_line = arxr_cached_lines[arxr_wrap[i].src];
                    SDL_Color line_c = c_gray;
                    if (strstr(src_line, "[CORRECTO]") || strstr(src_line, "[OK]")) line_c = c_arxr_lime;
                    else if (strstr(src_line, "[INCORRECTO]") || strstr(src_line, "[CRITICO]") ||
                             strstr(src_line, "[NO EXISTE]")) line_c = c_arxr_red;
                    else if (strstr(src_line, "[AVISO]")) line_c = g_theme.accent;
                    draw_text(ren, f_gsm, arxr_wrap[i].text, line_c, mx, arxr_y0 + (i - arxr_start) * arxr_line_h);
                }
            if (!arexx_still_running && arxr_nlines > arxr_max_visible) {
                char scroll_info[32];
                snprintf(scroll_info, sizeof(scroll_info), "%d-%d/%d",
                         arxr_start + 1,
                         (arxr_start + arxr_max_visible < arxr_nlines) ? arxr_start + arxr_max_visible : arxr_nlines,
                         arxr_nlines);
                draw_text_right(ren, f_gxs, scroll_info, c_gray, SCREEN_W - 20.0f, 70.0f);
            }
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            if (!arexx_still_running && arxr_nlines > arxr_max_visible)
                draw_footer(ren, f_ftr, tr("[DPAD] Navegar  [A] Volver", "[DPAD] Scroll  [A] Back"), s_version);
            else
                draw_footer(ren, f_ftr, tr("[A] Volver", "[A] Back"), s_version);

        } else if (state == STATE_WIFI_CONFIG) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("Red inalámbrica", "Wireless Network"));

            float wifi_y0 = 64.0f;
            float wifi_item_h = 44.0f;

            {
                float target_y = wifi_y0 + wifi_field_selected * wifi_item_h;
                wifi_cursor_y = target_y;
            }

            {
                float iy = wifi_y0;
                bool sel = (wifi_field_selected == 0);
                SDL_Color labelc = sel ? c_menu_gold : c_menu_beige;
                const char *ssid_disp = wifi_ssid[0] ? wifi_ssid : "--";
                if (sel) {
                    int lw = 0, lh = 0, vw = 0, vh = 0;
                    TTF_GetStringSize(f_ftr, "SSID", 0, &lw, &lh);
                    TTF_GetStringSize(f_ftr, ssid_disp, 0, &vw, &vh);
                    float sel_w = (float)(lw > vw ? lw : vw) + 40.0f;
                    float pill_h = wifi_item_h + 4.0f;
                    draw_rounded_rect_filled(ren, mx - 14.0f, wifi_cursor_y - 8.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                                float wty = iy - 8.0f + (wifi_item_h + 4.0f - (16.0f + (float)TTF_GetFontHeight(f_ftr))) / 2.0f;
draw_text(ren, f_ftr, "SSID", labelc, mx + 8.0f, wty);
                draw_text(ren, f_ftr, ssid_disp, labelc, mx + 8.0f, wty + 16.0f);
            }

            {
                float iy = wifi_y0 + wifi_item_h;
                bool sel = (wifi_field_selected == 1);
                SDL_Color labelc = sel ? c_menu_gold : c_menu_beige;
                char masked[64];
                if (wifi_show_password || !wifi_password[0]) {
                    strncpy(masked, wifi_password[0] ? wifi_password : "--", sizeof(masked) - 1);
                    masked[sizeof(masked)-1] = 0;
                } else {
                    size_t len = strlen(wifi_password);
                    if (len >= sizeof(masked)) len = sizeof(masked) - 1;
                    for (size_t k = 0; k < len; k++) masked[k] = '*';
                    masked[len] = 0;
                }
                if (sel) {
                    int lw = 0, lh = 0, vw = 0, vh = 0;
                    TTF_GetStringSize(f_ftr, tr("CONTRASEÑA", "PASSWORD"), 0, &lw, &lh);
                    TTF_GetStringSize(f_ftr, masked, 0, &vw, &vh);
                    float sel_w = (float)(lw > vw ? lw : vw) + 40.0f;
                    float pill_h = wifi_item_h + 4.0f;
                    draw_rounded_rect_filled(ren, mx - 14.0f, wifi_cursor_y - 8.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                                float wty = iy - 8.0f + (wifi_item_h + 4.0f - (16.0f + (float)TTF_GetFontHeight(f_ftr))) / 2.0f;
draw_text(ren, f_ftr, tr("CONTRASEÑA", "PASSWORD"), labelc, mx + 8.0f, wty);
                draw_text(ren, f_ftr, masked, labelc, mx + 8.0f, wty + 16.0f);
            }

            {
                float iy = wifi_y0 + 2 * wifi_item_h;
                bool sel = (wifi_field_selected == 2);
                SDL_Color labelc = sel ? c_menu_gold : c_menu_beige;
                const char *wifi_status_disp = wifi_enabled ? tr("ACTIVADO", "ENABLED") : tr("DESACTIVADO", "DISABLED");
                if (sel) {
                    int lw = 0, lh = 0, vw = 0, vh = 0;
                    TTF_GetStringSize(f_ftr, "WIFI", 0, &lw, &lh);
                    TTF_GetStringSize(f_ftr, wifi_status_disp, 0, &vw, &vh);
                    float sel_w = (float)(lw > vw ? lw : vw) + 40.0f;
                    float pill_h = wifi_item_h + 4.0f;
                    draw_rounded_rect_filled(ren, mx - 14.0f, wifi_cursor_y - 8.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                                float wty = iy - 8.0f + (wifi_item_h + 4.0f - (16.0f + (float)TTF_GetFontHeight(f_ftr))) / 2.0f;
draw_text(ren, f_ftr, "WIFI", labelc, mx + 8.0f, wty);
                draw_text(ren, f_ftr, wifi_status_disp, labelc, mx + 8.0f, wty + 16.0f);
            }

            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[B] Editar/Alternar  [SELECT] Ver/Ocultar  [A] Guardar", "[B] Edit/Toggle  [SELECT] Show/Hide  [A] Save"),
                s_version);

        } else if (state == STATE_LED_CONFIG) {
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 3, tr("LEDs RGB analógicos", "Analog Stick LEDs"));

            static const char *LED_SLIDER_LABELS[][2] = {
                {"R (derecho)", "R (right)"},
                {"G (derecho)", "G (right)"},
                {"B (derecho)", "B (right)"},
                {"R (izquierdo)", "R (left)"},
                {"G (izquierdo)", "G (left)"},
                {"B (izquierdo)", "B (left)"},
                {"Brillo", "Brightness"},
            };
            int led_vals_r[LED_SLIDER_COUNT] = {
                led_r_right, led_g_right, led_b_right,
                led_r_left,  led_g_left,  led_b_left,
                led_brightness
            };
            SDL_Color led_bar_colors[LED_SLIDER_COUNT] = {
                {220, 60, 60, 255}, {60, 220, 60, 255}, {60, 60, 220, 255},
                {220, 60, 60, 255}, {60, 220, 60, 255}, {60, 60, 220, 255},
                c_gray
            };

            float led_y0 = 62.0f;
            float led_item_h = 34.0f;
            float led_bar_w = 220.0f;
            float led_bar_h = 10.0f;

            {
                float target_y = led_y0 + led_selected * led_item_h;
                led_cursor_y = target_y;
            }

            for (int i = 0; i < LED_SLIDER_COUNT; i++) {
                float iy = led_y0 + i * led_item_h;
                bool sel = (led_selected == i);
                SDL_Color labelc = sel ? c_menu_gold : c_menu_beige;
                char valbuf[8];
                snprintf(valbuf, sizeof(valbuf), "%d", led_vals_r[i]);
                int valw = 0, valh = 0;
                TTF_GetStringSize(f_ftr, valbuf, 0, &valw, &valh);
                float bar_x = mx + 180.0f;
                float row_pill_h = led_item_h - 6.0f;
                float ty = iy - 5.0f + (row_pill_h - (float)TTF_GetFontHeight(f_ftr)) / 2.0f;
                if (sel) {
                    float pill_h = led_item_h - 6.0f;
                    float pill_w = (bar_x - (mx - 10.0f)) + led_bar_w + 10.0f + (float)valw + 20.0f;
                    draw_rounded_rect_filled(ren, mx - 10.0f, led_cursor_y - 5.0f,
                                     pill_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                }
                draw_text(ren, f_ftr, LED_SLIDER_LABELS[i][current_lang], labelc, mx + 8.0f, ty);

                float bar_y = iy - 5.0f + (row_pill_h - led_bar_h) / 2.0f;
                SDL_Color c_bar_empty = {20, 18, 14, 255};
                float frac = led_vals_r[i] / 255.0f;
                draw_bar_rounded(ren, bar_x, bar_y, led_bar_w, led_bar_h, frac, c_bar_empty, led_bar_colors[i]);

                draw_text(ren, f_ftr, valbuf, labelc, bar_x + led_bar_w + 10.0f, ty);
            }

            /* La preview debe reflejar el brillo global igual que el LED
             * fisico: el protocolo escala cada canal RGB por brightness/255
             * en firmware (ver send_led_payload), asi que se replica aqui
             * para que "Vista previa" no muestre siempre el color a maxima
             * intensidad independientemente del slider de brillo. */
            int pr_r = (led_r_right * led_brightness) / 255;
            int pr_g = (led_g_right * led_brightness) / 255;
            int pr_b = (led_b_right * led_brightness) / 255;
            int pl_r = (led_r_left  * led_brightness) / 255;
            int pl_g = (led_g_left  * led_brightness) / 255;
            int pl_b = (led_b_left  * led_brightness) / 255;
            SDL_Color preview_right = {(Uint8)pr_r, (Uint8)pr_g, (Uint8)pr_b, 255};
            SDL_Color preview_left  = {(Uint8)pl_r, (Uint8)pl_g, (Uint8)pl_b, 255};
            float preview_y = led_y0 + LED_SLIDER_COUNT * led_item_h + 16.0f;
            draw_text(ren, f_ftr, tr("Vista previa", "Preview"), c_menu_beige, mx, preview_y);
            float sw_size = 60.0f;
            float sw_gap = 24.0f;
            float sw_y = preview_y + 22.0f;
            float sw_total_w = sw_size * 2.0f + sw_gap;
            float sw_left_x = (SCREEN_W - sw_total_w) / 2.0f;
            float sw_right_x = sw_left_x + sw_size + sw_gap;
            draw_rounded_rect_filled(ren, sw_left_x, sw_y, sw_size, 40.0f, 6.0f, preview_left);
            draw_rounded_rect_filled(ren, sw_right_x, sw_y, sw_size, 40.0f, 6.0f, preview_right);
            {
                int lw = 0, lh = 0;
                TTF_GetStringSize(f_ftr, tr("Izquierdo", "Left"), 0, &lw, &lh);
                draw_text(ren, f_ftr, tr("Izquierdo", "Left"), c_menu_beige, sw_left_x + (sw_size - (float)lw) / 2.0f, sw_y + 46.0f);
                TTF_GetStringSize(f_ftr, tr("Derecho", "Right"), 0, &lw, &lh);
                draw_text(ren, f_ftr, tr("Derecho", "Right"), c_menu_beige, sw_right_x + (sw_size - (float)lw) / 2.0f, sw_y + 46.0f);
            }

            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[<>] Ajustar  [L1/R1] +/-20  [A] Volver", "[<>] Adjust  [L1/R1] +/-20  [A] Back"),
                s_version);

        } else if (state == STATE_KEYBOARD) {
            draw_text(ren, f_ftr,
                wifi_field_selected == 0 ? "SSID" : tr("CONTRASEÑA", "PASSWORD"),
                c_green, mx, 20.0f);
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);

            draw_rect_filled(ren, mx, 56.0f, SCREEN_W - 40.0f, 30.0f, c_selbg);
            SDL_Color c_kb_val = c_menu_gold;
            char kb_display[64];
            if (wifi_field_selected == 1 && !wifi_show_password && kb_buffer[0]) {
                size_t klen = strlen(kb_buffer);
                if (klen >= sizeof(kb_display)) klen = sizeof(kb_display) - 1;
                memset(kb_display, '*', klen);
                kb_display[klen] = 0;
            } else {
                safe_copy(kb_display, kb_buffer, sizeof(kb_display));
            }
            float kb_box_max_w = (SCREEN_W - 40.0f) - 16.0f;
            float kty = 56.0f + (30.0f - (float)TTF_GetFontHeight(f_ftr)) / 2.0f;
            draw_text_truncated(ren, f_ftr, kb_display[0] ? kb_display : "", c_kb_val, mx + 8.0f, kty, kb_box_max_w);
            if ((SDL_GetTicks() / 500) % 2 == 0) {
                int dw = 0, dh = 0;
                TTF_GetStringSize(f_ftr, kb_display, 0, &dw, &dh);
                float cursor_x = mx + 8.0f + (float)dw + 2.0f;
                if (cursor_x < mx + 8.0f + kb_box_max_w) {
                    draw_text(ren, f_ftr, "|", c_kb_val, cursor_x, kty);
                }
            }

            SDL_Color c_keybg = COL_KEY_BG;
            float kb_y0 = 130.0f;
            float key_w = 48.0f;
            float key_h = 42.0f;
            float key_gap = 6.0f;
            float kb_grid_w = 10.0f * key_w + 9.0f * key_gap;
            float kb_area_w = SCREEN_W - 40.0f;
            float kb_x0 = mx + (kb_area_w - kb_grid_w) / 2.0f;
            float space_w = 6.0f * key_w + 5.0f * key_gap;
            float space_x0 = kb_x0 + 2.0f * (key_w + key_gap);
            for (int r = 0; r < KB_ROWS; r++) {
                int rlen = kb_row_len(kb_mode, r);
                for (int c = 0; c < rlen; c++) {
                    const char *k = kb_key_at(kb_mode, r, c);
                    if (!k) continue;
                    bool is_space_row = (r == 3);
                    float kx = is_space_row ? space_x0 : kb_x0 + c * (key_w + key_gap);
                    float kw = is_space_row ? space_w : key_w;
                    float ky = kb_y0 + r * (key_h + key_gap);
                    bool sel = (r == kb_row && c == kb_col);
                    const char *label = is_space_row ? tr("ESPACIO", "SPACE") : k;
                    if (sel) {
                        SDL_Color c_kb_sel_text = c_menu_gold;
                        draw_rounded_rect_filled(ren, kx, ky, kw, key_h, 4.0f, c_selbg);
                        draw_text_centered(ren, f_ftr, label, c_kb_sel_text, kx + kw/2.0f, ky + (key_h - (float)TTF_GetFontHeight(f_ftr)) / 2.0f);
                    } else {
                        draw_rounded_rect_filled(ren, kx, ky, kw, key_h, 4.0f, c_keybg);
                        draw_text_centered(ren, f_ftr, label, c_gray, kx + kw/2.0f, ky + (key_h - (float)TTF_GetFontHeight(f_ftr)) / 2.0f);
                    }
                }
            }

            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr,
                tr("[B] Insertar [L1] Borrar [R1] Aceptar [A] Cancelar [SELECT] Mayus/Num", "[B] Insert [L1] Delete [R1] Accept [A] Cancel [SELECT] Caps/Num"),
                s_version);

        } else if (state == STATE_DEVMODE || (state == STATE_CONFIRM && confirm_return_state == STATE_DEVMODE)) {
            /* Titulo pequeño arriba a la izquierda */
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, mx, 25.0f, 2, tr("Modo Desarrollador", "Dev Mode"));

            /* Menú (columna izquierda), mismo estilo que el menu principal */
            float dev_y0 = 64.0f;
            float dev_item_h = 34.0f;

            for (int i = 0; i < DEV_MENU_COUNT; i++) {
                float iy = dev_y0 + i * dev_item_h;
                char dev_label_buf[40];
                const char *dev_label = DEV_MENU_ITEMS[i];
                if (i == DEV_ACTION_FPS_TOGGLE) {
                    snprintf(dev_label_buf, sizeof(dev_label_buf), "FPS Counter: %s",
                             show_fps_counter ? "ON" : "OFF");
                    dev_label = dev_label_buf;
                }
                float ty = iy - 5.0f + (dev_item_h - 4.0f - (float)TTF_GetFontHeight(f_ftr)) / 2.0f;
                if (i == dev_selected) {
                    int text_w = 0, text_h = 0;
                    TTF_GetStringSize(f_ftr, dev_label, 0, &text_w, &text_h);
                    float sel_w = (float)text_w + 32.0f;
                    float pill_h = dev_item_h - 4.0f;
                    draw_rounded_rect_filled(ren, mx - 10.0f, iy - 5.0f,
                                     sel_w, pill_h, pill_h / 2.0f, c_menu_selbg);
                    draw_text(ren, f_ftr, dev_label, c_menu_gold, mx + 8.0f, ty);
                } else {
                    draw_text(ren, f_ftr, dev_label, c_menu_beige, mx + 8.0f, ty);
                }
            }

            /* Panel derecho: info tecnica, agrupada en 2 columnas */
            {
                float ry0 = 68.0f;
                float row_h = 50.0f;
                char batt_buf[8];
                if (status_battery >= 0)
                    snprintf(batt_buf, sizeof(batt_buf), "%d%%", status_battery);
                else
                    strncpy(batt_buf, "--", sizeof(batt_buf));
                struct { const char *label; const char *val; } left_col[4] = {
                    {"IP", dev_ip},
                    {"UPTIME", dev_uptime},
                    {"RAM", dev_ram},
                    {tr("BATERÍA", "BATTERY"), batt_buf},
                };
                struct { const char *label; const char *val; } right_col[4] = {
                    {"KERNEL", s_kernel},
                    {"MESA", s_mesa},
                    {"RETROARCH", s_retroarch},
                    {"SDL3", s_sdl3},
                };
                float dm_rx = rx - 140.0f;
                float dm_x1 = SCREEN_W - 20.0f;
                float card_w = (dm_x1 - dm_rx - 8.0f) / 2.0f;
                float col2_x = dm_rx + card_w + 8.0f;
                float ram_frac = 0.0f;
                { int ru = 0, rt = 0; if (sscanf(dev_ram, "%d/%d", &ru, &rt) == 2 && rt > 0) ram_frac = (float)ru / (float)rt; }
                float batt_frac = status_battery >= 0 ? status_battery / 100.0f : 0.0f;
                for (int i = 0; i < 4; i++) {
                    float ry = ry0 + i * row_h;
                    for (int c = 0; c < 2; c++) {
                        float cx = c ? col2_x : dm_rx;
                        const char *lb = c ? right_col[i].label : left_col[i].label;
                        const char *vl = c ? right_col[i].val : left_col[i].val;
                        draw_rounded_rect_filled(ren, cx, ry, card_w, 42.0f, 12.0f, g_theme.row_bg);
                        draw_text(ren, f_ftr, lb, c_menu_beige, cx + 10.0f, ry + 7.0f);
                        draw_text(ren, f_ftr, vl, c_menu_selbg, cx + 10.0f, ry + 24.0f);
                        if (c == 0 && (i == 2 || i == 3))
                            draw_bar_rounded(ren, cx + card_w - 62.0f, ry + 26.0f, 52.0f, 6.0f, i == 2 ? ram_frac : batt_frac, g_theme.bg, c_menu_selbg);
                    }
                }
                float tc_y = ry0 + 4 * row_h;
                float tc_h = 400.0f - tc_y;
                float g_x0 = dm_rx + 110.0f;
                float g_y0 = tc_y + 34.0f;
                float g_w  = dm_x1 - 10.0f - g_x0;
                float g_h  = 396.0f - g_y0;
                SDL_Color c_red = g_theme.alert;
                int perf_now = g_cfg.perf_profile;
                bool throttle_applicable = (perf_now == 0) && dev_cpu_max_freq > 0 && dev_cpu_cur_freq > 0;
                bool throttling = throttle_applicable &&
                    dev_cpu_cur_freq < (int)(dev_cpu_max_freq * 0.95f);
                const char *throttle_label = !throttle_applicable
                    ? tr("N/D", "N/A")
                    : throttling
                    ? tr("THROTTLING ACTIVO", "THROTTLING ACTIVE")
                    : tr("Normal", "Normal");
                SDL_Color throttle_c = !throttle_applicable ? c_menu_beige : (throttling ? c_red : c_menu_selbg);
                draw_rounded_rect_filled(ren, dm_rx, tc_y, dm_x1 - dm_rx, tc_h, 12.0f, g_theme.row_bg);
                draw_text(ren, f_ftr, tr("TEMPERATURA CPU", "CPU TEMPERATURE"), c_menu_beige, dm_rx + 10.0f, tc_y + 6.0f);
                {
                    int tw = 0, th = 0;
                    TTF_GetStringSize(f_ftr, throttle_label, 0, &tw, &th);
                    float cw = (float)tw + 20.0f;
                    draw_rounded_rect_filled(ren, dm_x1 - 10.0f - cw, tc_y + 6.0f, cw, 20.0f, 10.0f, g_theme.bg);
                    draw_text(ren, f_ftr, throttle_label, throttle_c, dm_x1 - 10.0f - cw + 10.0f, tc_y + 6.0f + (20.0f - (float)th) / 2.0f);
                }
                draw_rounded_rect_filled(ren, g_x0, g_y0, g_w, g_h, 6.0f, g_theme.bg);
                {
                    int tmin = 30, tmax = 90;
                    SDL_SetRenderDrawColor(ren, c_menu_selbg.r, c_menu_selbg.g, c_menu_selbg.b, 255);
                    for (int i = 0; i < g_devmode_temp_history_count - 1; i++) {
                        int va = g_devmode_temp_history[i];
                        int vb = g_devmode_temp_history[i + 1];
                        float fa = (float)(va - tmin) / (float)(tmax - tmin);
                        float fb = (float)(vb - tmin) / (float)(tmax - tmin);
                        if (fa < 0.0f) fa = 0.0f; if (fa > 1.0f) fa = 1.0f;
                        if (fb < 0.0f) fb = 0.0f; if (fb > 1.0f) fb = 1.0f;
                        float xa = g_x0 + g_w * ((float)i / (float)(DEVMODE_TEMP_HISTORY_LEN - 1));
                        float xb = g_x0 + g_w * ((float)(i + 1) / (float)(DEVMODE_TEMP_HISTORY_LEN - 1));
                        float ya = g_y0 + g_h - fa * g_h;
                        float yb = g_y0 + g_h - fb * g_h;
                        SDL_RenderLine(ren, xa, ya, xb, yb);
                    }
                    if (g_devmode_temp_history_count > 0) {
                        char tbuf[16];
                        snprintf(tbuf, sizeof(tbuf), "%d C", g_devmode_temp_history[g_devmode_temp_history_count - 1]);
                        draw_text(ren, f_title, tbuf, c_menu_selbg, dm_rx + 10.0f, tc_y + 34.0f);
                    }
                }
            }

            /* Barra inferior */
            draw_footer(ren, f_ftr, tr("[B] Seleccionar  [A] Volver", "[B] Select  [A] Back"), s_version);

            /* Overlay de confirmacion (reboot/shutdown dev) sobre el
             * contenido de STATE_DEVMODE ya dibujado, mismo patron que el
             * popup de Apagar/Reiniciar del menu principal. */
            if (state == STATE_CONFIRM && confirm_return_state == STATE_DEVMODE) {
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 150);
                SDL_FRect dim_rect = {0, 0, (float)SCREEN_W, (float)SCREEN_H};
                SDL_RenderFillRect(ren, &dim_rect);
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);

                const char *dm_label = (confirm_target == DEV_ACTION_REBOOT)
                    ? tr("¿Reiniciar el dispositivo?", "Reboot the device?")
                    : tr("¿Apagar el dispositivo?", "Shut down the device?");

                float box_w = 320.0f, box_h = 100.0f;
                float box_x = (SCREEN_W - box_w) / 2.0f;
                float box_y = (SCREEN_H - box_h) / 2.0f;
                draw_rounded_rect_filled(ren, box_x, box_y, box_w, box_h, 16.0f, g_theme.row_bg);
                draw_text_centered(ren, f_ftr, dm_label, g_theme.text_light,
                                   SCREEN_W / 2.0f, box_y + 30.0f);
                draw_text_centered(ren, f_ftr, tr("[B] Si        [A] No", "[B] Yes       [A] No"),
                                   g_theme.accent, SCREEN_W / 2.0f, box_y + 66.0f);
            }

        } else if (state == STATE_SYSINFO) {
            /* Una sola pagina: 3 secciones, filas de 19 px. */
            SDL_Color c_row_bg = g_theme.row_bg;
            SDL_Color c_si_title = c_selbg;
            int si_row_idx = 0;
            const float SI_W = 418.0f;
            const float SI_X = (SCREEN_W - SI_W) / 2.0f;
            const float SI_R = SI_X + SI_W;
            const float SI_ROW_H = 19.0f;

            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, 20.0f, 25.0f, 2, tr("Diagnóstico del sistema", "System Diagnostics"));

#define SI_SECTION(ytitle, title) do { \
    draw_text(ren, f_ftr, (title), c_si_title, SI_X, (ytitle)); \
    draw_line(ren, SI_X, (ytitle) + 17.0f, SI_R, (ytitle) + 17.0f, c_row_bg); \
    si_row_idx = 0; \
} while(0)

/* Fila: zebra, etiqueta, valor a la derecha, barra opcional (pct >= 0) y
 * sufijo opcional en color de acento. */
#define SI_ROW(ypos, lbl, val, pct, hi) do { \
    float _top = (ypos); \
    int _shade = (si_row_idx++ % 2 == 0); \
    int _tw = 0, _th = 0, _hw = 0, _hh = 0; \
    if (_shade) \
        draw_rounded_rect_filled(ren, SI_X - 10.0f, _top, SI_W + 20.0f, SI_ROW_H, SI_ROW_H / 2.0f, c_row_bg); \
    TTF_GetStringSize(f_ftr, (val), 0, &_tw, &_th); \
    float _ty = _top + (SI_ROW_H - (float)_th) / 2.0f + 1.0f; \
    if ((hi)[0]) { \
        TTF_GetStringSize(f_ftr, (hi), 0, &_hw, &_hh); \
        draw_text_right(ren, f_ftr, (hi), c_selbg, SI_R, _ty); \
    } \
    draw_text(ren, f_ftr, (lbl), c_gray, SI_X, _ty); \
    draw_text_right(ren, f_ftr, (val), c_white, SI_R - (float)_hw, _ty); \
    if ((pct) >= 0) \
        draw_bar_rounded(ren, SI_R - (float)_hw - (float)_tw - 70.0f, _ty + ((float)_th - 6.0f) / 2.0f, 60.0f, 6.0f, (pct) / 100.0f, _shade ? g_theme.bg : g_theme.row_bg, c_selbg); \
} while(0)

            char v[128], hi[24], bat[24] = "--";
            float y;

            SI_SECTION(80.0f, tr("SISTEMA Y MÉTRICAS", "SYSTEM & METRICS"));
            y = 106.0f;
            snprintf(v, sizeof(v), "%s · #%s", s_version, s_build_number);
            SI_ROW(y, tr("SO / Compilación", "OS / Build"), v, -1, ""); y += SI_ROW_H;
            SI_ROW(y, "Kernel", s_kernel, -1, ""); y += SI_ROW_H;
            {
                int khz = 0;
                read_sysfs_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", &khz);
                snprintf(v, sizeof(v), "Cortex-A53 @ %.2fGHz (%s)", khz > 0 ? khz / 1000000.0f : 1.42f, g_cfg.perf_profile == 0 ? tr("Máximo", "Maximum") :
                         g_cfg.perf_profile == 2 ? tr("Ahorro", "Battery saver") : tr("Equilibrado", "Balanced"));
            }
            SI_ROW(y, "CPU", v, -1, ""); y += SI_ROW_H;
            {
                float l1 = 0, l5 = 0, l15 = 0;
                if (sscanf(sysinfo_loadavg, "%f %f %f", &l1, &l5, &l15) == 3)
                    snprintf(v, sizeof(v), "%s (%.2f · %.2f · %.2f) · ", sysinfo_cpu_usage, l1, l5, l15);
                else
                    snprintf(v, sizeof(v), "%s · ", sysinfo_cpu_usage);
                if (strcmp(sysinfo_temp, "--") != 0)
                    snprintf(hi, sizeof(hi), "%.1f °C", atof(sysinfo_temp));
                else
                    snprintf(hi, sizeof(hi), "--");
            }
            SI_ROW(y, tr("Carga / Temp", "Load / Temp"), v, -1, hi); y += SI_ROW_H;
            {
                long used = 0, total = 0;
                if (sscanf(dev_ram, "%ld/%ld", &used, &total) == 2)
                    snprintf(v, sizeof(v), "%ld / %ld MB (%d%%)", used, total, (int)sysinfo_ram_pct);
                else
                    snprintf(v, sizeof(v), "--");
            }
            SI_ROW(y, "RAM", v, (int)sysinfo_ram_pct, ""); y += SI_ROW_H;
            {
                read_sysfs_str("/sys/class/power_supply/battery/status", bat, sizeof(bat));
                const char *st = bat;
                if (!strcmp(bat, "Charging"))         st = tr("Cargando", "Charging");
                else if (!strcmp(bat, "Discharging")) st = tr("Descargando", "Discharging");
                else if (!strcmp(bat, "Full"))        st = tr("Completa", "Full");
                snprintf(v, sizeof(v), "%s · %s", dev_uptime, st);
            }
            SI_ROW(y, tr("Encendido / Energía", "Uptime / Power"), v, -1, "");

            SI_SECTION(231.0f, tr("PANTALLA Y EMULACIÓN", "DISPLAY & EMULATION"));
            y = 257.0f;
            snprintf(v, sizeof(v), "640x480 @ %dHz (%s)", refresh_hz,
                     (refresh_hz == 50 || refresh_hz == 100) ? "PAL" : "NTSC");
            SI_ROW(y, tr("Salida", "Output"), v, -1, ""); y += SI_ROW_H;
            snprintf(v, sizeof(v), "Mali-G31 · Mesa %s (Panfrost)", s_mesa);
            SI_ROW(y, tr("Gráficos", "Graphics"), v, -1, ""); y += SI_ROW_H;
            snprintf(v, sizeof(v), "RetroArch %s", s_retroarch);
            SI_ROW(y, tr("Interfaz", "Frontend"), v, -1, "");

            SI_SECTION(324.0f, tr("ALMACENAMIENTO Y RED", "STORAGE & NETWORK"));
            y = 350.0f;
            SI_ROW(y, tr("DH0: Sistema", "DH0: System"), "SquashFS (RO)", -1, ""); y += SI_ROW_H;
            {
                unsigned long long used = 0, total = 0;
                int data_pct = -1;
                if (sscanf(sysinfo_disk_data, "%llu/%llu", &used, &total) == 2 && total > 0) {
                    snprintf(v, sizeof(v), tr("%.1f / %.1f GB libres (microSD)", "%.1f / %.1f GB free (microSD)"),
                             (total - used) / 1024.0, total / 1024.0);
                    data_pct = (int)(100 * used / total);
                } else {
                    snprintf(v, sizeof(v), "--");
                }
                SI_ROW(y, tr("DH1: Datos", "DH1: Data"), v, data_pct, ""); y += SI_ROW_H;
            }
            {
                int dbm = 0, sig = -1;
                if (!status_wifi_up)
                    snprintf(v, sizeof(v), "%s", tr("Desconectado", "Disconnected"));
                else if (sscanf(sysinfo_wifi_sig, "%d", &dbm) == 1) {
                    snprintf(v, sizeof(v), "%s · %s (%d dBm)", tr("Conectado", "Connected"), dev_ip, dbm);
                    sig = (int)sysinfo_wifi_pct;
                } else
                    snprintf(v, sizeof(v), "%s · %s", tr("Conectado", "Connected"), dev_ip);
                SI_ROW(y, "Wi-Fi / SSH", v, sig, "");
            }

#undef SI_SECTION
#undef SI_ROW

            /* Barra inferior */
            draw_line(ren, mx, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr, tr("[B] Informe  [A] Volver", "[B] Export Report  [A] Back"), s_version);
        } else if (state == STATE_UPDATE) {
            const float UX = 20.0f;
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, UX, 25.0f, 2, tr("Actualización de sistema", "System Update"));

            /* Versión actual: ficha como las del menú principal */
            {
                const float v_y = 52.0f, v_h = 44.0f, v_padx = 14.0f;
                const char *v_lbl = tr("Versión instalada", "Installed version");
                SDL_Color v_lblc = cat_mix(g_theme.row_bg, g_theme.text_light, 0.60f);
                int v_lw = 0, v_lh = 0, v_nw = 0, v_nh = 0;
                TTF_GetStringSize(f_gsm, v_lbl, 0, &v_lw, &v_lh);
                TTF_GetStringSize(f_title, s_version, 0, &v_nw, &v_nh);
                float v_w = (float)(v_lw > v_nw ? v_lw : v_nw) + 2.0f * v_padx;
                draw_rounded_rect_filled(ren, UX, v_y, v_w, v_h, 12.0f, g_theme.row_bg);
                draw_text(ren, f_gsm, v_lbl, v_lblc, UX + (v_w - (float)v_lw) / 2.0f, v_y + 6.0f);
                draw_text(ren, f_title, s_version, g_theme.accent, UX + (v_w - (float)v_nw) / 2.0f, v_y + 21.0f);
            }

            if (update_phase == UPD_CHECKING) {
                draw_text_animdots(ren, f_ftr, tr("Comprobando actualizaciones", "Checking for updates"), c_white, UX, 110.0f, now_ticks);

            } else if (update_phase == UPD_NO_UPDATE) {
                draw_text(ren, f_ftr, tr("El sistema está actualizado.", "System is up to date."), c_green, UX, 110.0f);

            } else if (update_phase == UPD_CONFIRM) {
                char buf[64];
                snprintf(buf, sizeof(buf), tr("Nueva versión disponible:   v%s", "New version available:   v%s"), upd_new_ver);
                draw_text(ren, f_ftr, buf, c_green, UX, 110.0f);
                {
                    static const char *const mes_es[12] = { "ene","feb","mar","abr","may","jun","jul","ago","sep","oct","nov","dic" };
                    static const char *const mes_en[12] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
                    char info[96] = "";
                    int iy = 0, im = 0, id = 0;
                    if (sscanf(s_upd_published, "%d-%d-%d", &iy, &im, &id) == 3 && im >= 1 && im <= 12)
                        snprintf(info, sizeof(info), tr("Publicada: %d %s %d", "Published: %d %s %d"), id,
                                 (current_lang == LANG_EN) ? mes_en[im - 1] : mes_es[im - 1], iy);
                    if (s_upd_size > 0) {
                        size_t il = strlen(info);
                        snprintf(info + il, sizeof(info) - il, "%s%s: %.0f MB", il ? "   ·   " : "",
                                 tr("Tamaño", "Size"), (double)s_upd_size / 1048576.0);
                    }
                    if (info[0]) draw_text(ren, f_ftr, info, c_gray, UX, 128.0f);
                }
                draw_text(ren, f_ftr, tr("La descarga se realizará en segundo plano.", "The download will run in the background."), c_gray, UX, 146.0f);
                draw_text(ren, f_ftr, tr("El dispositivo se reiniciará al completar.", "The device will restart when finished."), c_gray, UX, 164.0f);
                {
                    const float n_x = 25.0f, n_y = 188.0f, n_w = SCREEN_W - 50.0f, n_h = 240.0f;
                    const float n_tx = n_x + 10.0f, n_tw = n_w - 20.0f, n_lh = 16.0f;
                    const int n_vis = (int)((n_h - 16.0f) / n_lh);
                    draw_rounded_rect_filled(ren, n_x, n_y, n_w, n_h, 12.0f, g_theme.row_bg);
                    notes_poll();
                    if (s_notes_state == 2) notes_build(f_ftr, n_tw);
                    if (s_notes_state == 3) {
                        int n_max = (s_note_n > n_vis) ? (s_note_n - n_vis) : 0;
                        if (joy) {
                            Uint8 nh = SDL_GetJoystickHat(joy, 0);
                            Sint16 nay = SDL_GetJoystickAxis(joy, 1);
                            int nd = 0;
                            if ((nh & SDL_HAT_UP) || nay < -16000) nd = -1;
                            else if ((nh & SDL_HAT_DOWN) || nay > 16000) nd = 1;
                            if (nd != 0) {
                                if (now_ticks >= s_notes_next_tick) {
                                    s_notes_scroll += nd;
                                    s_notes_next_tick = now_ticks + ARXR_SCROLL_REPEAT_MS;
                                }
                            } else {
                                s_notes_next_tick = 0;
                            }
                        }
                        if (s_notes_scroll < 0) s_notes_scroll = 0;
                        if (s_notes_scroll > n_max) s_notes_scroll = n_max;
                        for (int li = 0; li < n_vis && s_notes_scroll + li < s_note_n; li++) {
                            const NoteLine *nl = &s_note_lines[s_notes_scroll + li];
                            float ly = n_y + 8.0f + (float)li * n_lh;
                            if (nl->kind == 1) {
                                draw_text(ren, f_ftr, nl->text, g_theme.accent, n_tx, ly);
                            } else if (nl->kind == 2) {
                                draw_rounded_rect_filled(ren, n_tx + 2.0f, ly + 6.0f, 4.0f, 4.0f, 2.0f, g_theme.accent);
                                draw_text(ren, f_ftr, nl->text, c_gray, n_tx + 14.0f, ly);
                            } else if (nl->kind == 3) {
                                draw_text(ren, f_ftr, nl->text, c_gray, n_tx + 14.0f, ly);
                            } else if (nl->text[0]) {
                                draw_text(ren, f_ftr, nl->text, c_gray, n_tx, ly);
                            }
                        }
                        if (s_note_n > n_vis) {
                            char n_cnt[32];
                            snprintf(n_cnt, sizeof(n_cnt), "%d-%d/%d", s_notes_scroll + 1,
                                     (s_notes_scroll + n_vis < s_note_n) ? s_notes_scroll + n_vis : s_note_n, s_note_n);
                            draw_text_right(ren, f_gxs, n_cnt, c_gray, SCREEN_W - 25.0f, n_y - 14.0f);
                        }
                    } else if (s_notes_state == 4) {
                        draw_text(ren, f_ftr, tr("No hay notas de esta versión.", "No release notes for this version."), c_gray, n_tx, n_y + 8.0f);
                    } else {
                        draw_text_animdots(ren, f_ftr, tr("Cargando novedades", "Loading release notes"), c_gray, n_tx, n_y + 8.0f, now_ticks);
                    }
                }

            } else if (update_phase == UPD_DOWNLOADING) {
                draw_text_animdots(ren, f_ftr, tr("Descargando actualización", "Downloading update"), c_white, UX, 110.0f, now_ticks);
                /* Barra de progreso */
                draw_upd_bar(ren, f_ftr, UX, 132.0f, SCREEN_W - 2.0f * UX, 22.0f, upd_progress);
                {
                    char l_buf[48], r_buf[64] = "";
                    double mb_done = (double)s_upd_bytes / 1048576.0;
                    if (s_upd_size > 0) snprintf(l_buf, sizeof(l_buf), "%.0f / %.0f MB", mb_done, (double)s_upd_size / 1048576.0);
                    else snprintf(l_buf, sizeof(l_buf), "%.0f MB", mb_done);
                    if (s_upd_speed > 1024.0f) {
                        double mbs = (double)s_upd_speed / 1048576.0;
                        if (s_upd_eta >= 0)
                            snprintf(r_buf, sizeof(r_buf), tr("%.1f MB/s  ·  %d:%02d restantes", "%.1f MB/s  ·  %d:%02d left"),
                                     mbs, s_upd_eta / 60, s_upd_eta % 60);
                        else
                            snprintf(r_buf, sizeof(r_buf), "%.1f MB/s", mbs);
                    }
                    draw_text(ren, f_ftr, l_buf, c_white, UX, 162.0f);
                    if (r_buf[0]) {
                        int rw = 0, rh = 0;
                        TTF_GetStringSize(f_ftr, r_buf, 0, &rw, &rh);
                        draw_text(ren, f_ftr, r_buf, c_white, SCREEN_W - UX - (float)rw, 162.0f);
                    }
                }
                draw_text(ren, f_ftr, tr("No apagues el dispositivo durante la descarga.", "Do not turn off the device during download."), c_gray, UX, 192.0f);

            } else if (update_phase == UPD_VERIFYING) {
                draw_text_animdots(ren, f_ftr, tr("Verificando integridad", "Verifying integrity"), c_white, UX, 110.0f, now_ticks);
                if (s_vfy_phase == 2) {
                    long long v_total = (s_upd_size > 0) ? s_upd_size : s_upd_bytes;
                    float vf = (v_total > 0) ? (float)((double)s_vfy_done / (double)v_total) : 0.0f;
                    draw_upd_bar(ren, f_ftr, UX, 132.0f, SCREEN_W - 2.0f * UX, 22.0f, vf);
                    char vl_buf[48], vr_buf[48] = "";
                    if (v_total > 0) snprintf(vl_buf, sizeof(vl_buf), "%.0f / %.0f MB", (double)s_vfy_done / 1048576.0, (double)v_total / 1048576.0);
                    else snprintf(vl_buf, sizeof(vl_buf), "%.0f MB", (double)s_vfy_done / 1048576.0);
                    Uint64 v_el = now_ticks - s_vfy_t0;
                    if (v_total > 0 && s_vfy_done > 0 && v_el > 1500) {
                        int v_eta = (int)((double)(v_total - s_vfy_done) * (double)v_el / (double)s_vfy_done / 1000.0);
                        snprintf(vr_buf, sizeof(vr_buf), tr("%d:%02d restantes", "%d:%02d left"), v_eta / 60, v_eta % 60);
                    }
                    draw_text(ren, f_ftr, vl_buf, c_white, UX, 162.0f);
                    if (vr_buf[0]) {
                        int vw = 0, vh = 0;
                        TTF_GetStringSize(f_ftr, vr_buf, 0, &vw, &vh);
                        draw_text(ren, f_ftr, vr_buf, c_white, SCREEN_W - UX - (float)vw, 162.0f);
                    }
                    draw_text(ren, f_ftr, tr("No apagues el dispositivo.", "Do not turn off the device."), c_gray, UX, 192.0f);
                }

            } else if (update_phase == UPD_READY) {
                draw_text(ren, f_ftr, tr("Actualización lista. Reiniciando...", "Update ready. Restarting..."), c_green, UX, 110.0f);
                /* Reiniciar automáticamente */
                SDL_Delay(2000);
                exec_req = EXEC_REBOOT;
                running  = false;

            } else if (update_phase == UPD_ERROR) {
                { SDL_Color _c_red = g_theme.alert; draw_text(ren, f_ftr, "Error:", _c_red, UX, 110.0f); }
                draw_text(ren, f_ftr, upd_msg,  c_gray, UX, 128.0f);
            }

            draw_line(ren, UX, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            if (update_phase == UPD_CONFIRM)
                draw_footer(ren, f_ftr, tr("[B] Descargar e instalar  [A] Cancelar", "[B] Download and install  [A] Cancel"), s_version);
            else if (update_phase == UPD_ERROR)
                draw_footer(ren, f_ftr, tr("[B] Reintentar  [A] Volver", "[B] Retry  [A] Back"), s_version);
            else if (update_phase != UPD_DOWNLOADING)
                draw_footer(ren, f_ftr, tr("[A] Volver", "[A] Back"), s_version);
            else
                draw_footer(ren, f_ftr, "", s_version);

        } /* end STATE_UPDATE */
        else if (state == STATE_SHOTS) {
            const float SX = 20.0f;
            const bool sh_has = (s_shots_n > 0);
            SDL_Texture *sh_cur = sh_has ? shots_tex(ren, s_shots_cur) : NULL;
            if (s_shots_anim) {
                /* Muelle con amortiguamiento critico (solucion exacta) */
                Uint64 t = SDL_GetTicksNS();
                float dt = s_shots_anim_ns ? (float)(t - s_shots_anim_ns) * 1e-9f : 1.0f / 60.0f;
                if (dt > 0.05f) dt = 0.05f;
                s_shots_anim_ns = t;
                float k = s_shots_vel + SHOTS_SPRING_W * s_shots_off;
                float e = SDL_expf(-SHOTS_SPRING_W * dt);
                s_shots_off = (s_shots_off + k * dt) * e;
                s_shots_vel = (s_shots_vel - SHOTS_SPRING_W * k * dt) * e;
                if (SDL_fabsf(s_shots_off) < 0.002f && SDL_fabsf(s_shots_vel) < 0.05f) {
                    s_shots_anim = false;
                    s_shots_off = 0.0f;
                    s_shots_vel = 0.0f;
                }
            }
            /* Precarga de las vecinas con la pantalla quieta (una por fotograma) */
            if (sh_has && SDL_fabsf(s_shots_off) < 0.02f && !s_shots_confirm) {
                int nx = (s_shots_cur + 1) % s_shots_n;
                int pv = (s_shots_cur + s_shots_n - 1) % s_shots_n;
                if (!shots_cached(nx)) (void)shots_tex(ren, nx);
                else if (!shots_cached(pv)) (void)shots_tex(ren, pv);
            }

            if (!s_shots_full) {
                const float IX = 120.0f, IY = 63.0f, IW = 400.0f, IH = 300.0f;
                const float TY = 377.0f, TH = 50.0f, TW = 600.0f;
                draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
                draw_active_dash_breadcrumbs(ren, f_gcr, SX, 25.0f, 2, tr("Capturas", "Screenshots"));
                draw_rounded_rect_filled(ren, IX - 4.0f, IY - 4.0f, IW + 8.0f, IH + 8.0f, 8.0f, g_theme.row_bg);
                if (sh_has) {
                    shots_draw(ren, IX, IY, IW, IH);
                    if (!sh_cur)
                        draw_text(ren, f_ftr, tr("No se pudo abrir la imagen.", "Could not open the image."), c_gray, IX + 12.0f, IY + 12.0f);
                    if (s_shots_n > 1) {
                        draw_text(ren, f_title, "<", g_theme.accent, 84.0f, IY + IH / 2.0f - 14.0f);
                        draw_text(ren, f_title, ">", g_theme.accent, 544.0f, IY + IH / 2.0f - 14.0f);
                    }
                } else {
                    /* Estado vacio: icono, texto y ayuda, centrados */
                    static SDL_Texture *ic = NULL;
                    if (!ic) ic = IMG_LoadTexture(ren, "/usr/share/armiga/icons/photo.png");
                    if (ic) {
                        SDL_SetTextureColorMod(ic, g_theme.accent.r, g_theme.accent.g, g_theme.accent.b);
                        SDL_FRect d = { IX + (IW - 64.0f) / 2.0f, IY + 86.0f, 64.0f, 64.0f };
                        SDL_RenderTexture(ren, ic, NULL, &d);
                    }
                    const char *l1 = tr("No hay capturas de RetroArch.", "No RetroArch screenshots.");
                    const char *l2 = tr("Pulsa MODE+L1 en un juego para capturar.", "Press MODE+L1 in a game to take one.");
                    int w1 = 0, w2 = 0, th = 0;
                    TTF_GetStringSize(f_ftr, l1, 0, &w1, &th);
                    TTF_GetStringSize(f_ftr, l2, 0, &w2, &th);
                    draw_text(ren, f_ftr, l1, g_theme.text_light, IX + (IW - (float)w1) / 2.0f, IY + 170.0f);
                    draw_text(ren, f_ftr, l2, c_gray, IX + (IW - (float)w2) / 2.0f, IY + 194.0f);
                }

                draw_rounded_rect_filled(ren, SX, TY, TW, TH, 12.0f, g_theme.row_bg);
                if (sh_has && s_shots_confirm) {
                    const char *q = tr("¿Borrar esta captura?", "Delete this screenshot?");
                    int qw = 0, qh = 0;
                    TTF_GetStringSize(f_ftr, q, 0, &qw, &qh);
                    draw_text(ren, f_ftr, q, g_theme.accent, SX + (TW - (float)qw) / 2.0f, TY + 11.0f);
                    draw_text_truncated(ren, f_ftr, s_shots[s_shots_cur].name, c_gray, SX + 14.0f, TY + 29.0f, TW - 28.0f);
                } else if (sh_has) {
                    static const char *const mes_es[12] = { "ene","feb","mar","abr","may","jun","jul","ago","sep","oct","nov","dic" };
                    static const char *const mes_en[12] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
                    const ShotEntry *e = &s_shots[s_shots_cur];
                    char pos[24], info[200], dim[40] = "", sz[24], date[48] = "";
                    snprintf(pos, sizeof(pos), "%d / %d", s_shots_cur + 1, s_shots_n);
                    if (e->size >= 1048576)
                        snprintf(sz, sizeof(sz), "%.1f MB", (double)e->size / 1048576.0);
                    else
                        snprintf(sz, sizeof(sz), "%lld KB", (e->size + 512) / 1024);
                    if (sh_cur) {
                        float tw = 0.0f, th = 0.0f;
                        SDL_GetTextureSize(sh_cur, &tw, &th);
                        snprintf(dim, sizeof(dim), "%d x %d  ·  ", (int)tw, (int)th);
                    }
                    time_t mt = e->mtime;
                    struct tm *lt = localtime(&mt);
                    if (lt)
                        snprintf(date, sizeof(date), "%d %s %d  ·  %02d:%02d  ·  ", lt->tm_mday,
                                 (current_lang == LANG_EN) ? mes_en[lt->tm_mon % 12] : mes_es[lt->tm_mon % 12],
                                 lt->tm_year + 1900, lt->tm_hour, lt->tm_min);
                    snprintf(info, sizeof(info), "%s%s%s", date, dim, sz);
                    draw_text_truncated(ren, f_ftr, e->name, g_theme.accent, SX + 14.0f, TY + 11.0f, TW - 120.0f);
                    draw_text_right(ren, f_ftr, pos, g_theme.accent, SX + TW - 14.0f, TY + 11.0f);
                    draw_text(ren, f_ftr, info, c_gray, SX + 14.0f, TY + 29.0f);
                }

                draw_line(ren, SX, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
                if (sh_has && s_shots_confirm)
                    draw_footer(ren, f_ftr, tr("[B] Borrar  [A] Cancelar", "[B] Delete  [A] Cancel"), s_version);
                else if (sh_has)
                    draw_footer(ren, f_ftr, tr("[DPAD] Mover  [B] Pantalla completa  [X] Borrar  [A] Volver", "[DPAD] Browse  [B] Fullscreen  [X] Delete  [A] Back"), s_version);
                else
                    draw_footer(ren, f_ftr, tr("[A] Volver", "[A] Back"), s_version);
            } else {
                SDL_FRect sh_full = { 0.0f, 0.0f, (float)SCREEN_W, 480.0f };
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                SDL_RenderFillRect(ren, &sh_full);
                if (sh_has) shots_draw(ren, 0.0f, 0.0f, (float)SCREEN_W, 480.0f);
                if (sh_has && now_ticks < s_shots_hud_until) {
                    char pos[24];
                    snprintf(pos, sizeof(pos), "%d / %d", s_shots_cur + 1, s_shots_n);
                    int pw = 0, ph = 0;
                    TTF_GetStringSize(f_gcr, pos, 0, &pw, &ph);
                    const float pill_h = 34.0f, pill_w = (float)pw + 28.0f;
                    const float pill_x = (float)SCREEN_W - 10.0f - pill_w;
                    draw_rounded_rect_filled(ren, pill_x, 10.0f, pill_w, pill_h, pill_h / 2.0f, g_theme.row_bg);
                    draw_text(ren, f_gcr, pos, g_theme.accent, pill_x + 14.0f, 10.0f + (pill_h - (float)TTF_GetFontHeight(f_gcr)) / 2.0f);
                }
                if (sh_has && s_shots_confirm) {
                    const char *q = tr("¿Borrar esta captura?", "Delete this screenshot?");
                    const char *k = tr("[B] Borrar  [A] Cancelar", "[B] Delete  [A] Cancel");
                    int qw = 0, qh = 0, kw = 0, kh = 0;
                    TTF_GetStringSize(f_ftr, q, 0, &qw, &qh);
                    TTF_GetStringSize(f_ftr, k, 0, &kw, &kh);
                    draw_rounded_rect_filled(ren, 120.0f, 200.0f, 400.0f, 80.0f, 12.0f, g_theme.row_bg);
                    draw_text(ren, f_ftr, q, g_theme.accent, 120.0f + (400.0f - (float)qw) / 2.0f, 218.0f);
                    draw_text(ren, f_ftr, k, c_gray, 120.0f + (400.0f - (float)kw) / 2.0f, 244.0f);
                }
            }
        }
        else if (state == STATE_CONTROLLER_TEST) {
            const float CX = 20.0f;
            draw_statusbar(ren, f_status_bold, status_time, status_wifi_up, status_battery, status_bt_up, bg_update_available, wifi_icon_tex, battery_icon_tex, bt_icon_tex, update_badge_tex);
            draw_active_dash_breadcrumbs(ren, f_gcr, CX, 25.0f, 3, tr("Test de mando", "Controller Test"));

            if (!joy) {
                draw_text(ren, f_ftr, tr("No se detecta ningún mando.", "No controller detected."), c_gray, CX, 100.0f);
            } else {
                /* ── D-PAD (hat) ────────────────────────────────────────── */
                float dpad_cx = 140.0f, dpad_cy = 160.0f, dpad_sz = 26.0f, dpad_gap = 4.0f;
                Uint8 hat = SDL_GetJoystickHat(joy, 0);
                draw_text_centered(ren, f_ftr, "D-Pad", c_gray, dpad_cx, dpad_cy - 70.0f);
                bool dpad_up_p    = hat & SDL_HAT_UP;
                bool dpad_down_p  = hat & SDL_HAT_DOWN;
                bool dpad_left_p  = hat & SDL_HAT_LEFT;
                bool dpad_right_p = hat & SDL_HAT_RIGHT;
                float dp_up_x = dpad_cx - dpad_sz/2, dp_up_y = dpad_cy - dpad_sz - dpad_gap;
                float dp_down_x = dpad_cx - dpad_sz/2, dp_down_y = dpad_cy + dpad_gap;
                float dp_left_x = dpad_cx - dpad_sz - dpad_gap - dpad_sz/2, dp_left_y = dpad_cy - dpad_sz/2;
                float dp_right_x = dpad_cx + dpad_gap + dpad_sz/2, dp_right_y = dpad_cy - dpad_sz/2;
                { SDL_Color border_c = g_theme.accent, bg_c = COL_KEY_BG;
                  if (dpad_up_p)    draw_rounded_rect_filled(ren, dp_up_x, dp_up_y, dpad_sz, dpad_sz, 4.0f, border_c);
                  else              draw_rounded_rect_outline(ren, dp_up_x, dp_up_y, dpad_sz, dpad_sz, 4.0f, 2.0f, border_c, bg_c);
                  if (dpad_down_p)  draw_rounded_rect_filled(ren, dp_down_x, dp_down_y, dpad_sz, dpad_sz, 4.0f, border_c);
                  else              draw_rounded_rect_outline(ren, dp_down_x, dp_down_y, dpad_sz, dpad_sz, 4.0f, 2.0f, border_c, bg_c);
                  if (dpad_left_p)  draw_rounded_rect_filled(ren, dp_left_x, dp_left_y, dpad_sz, dpad_sz, 4.0f, border_c);
                  else              draw_rounded_rect_outline(ren, dp_left_x, dp_left_y, dpad_sz, dpad_sz, 4.0f, 2.0f, border_c, bg_c);
                  if (dpad_right_p) draw_rounded_rect_filled(ren, dp_right_x, dp_right_y, dpad_sz, dpad_sz, 4.0f, border_c);
                  else              draw_rounded_rect_outline(ren, dp_right_x, dp_right_y, dpad_sz, dpad_sz, 4.0f, 2.0f, border_c, bg_c);
                }

                /* ── STICK IZQUIERDO (ejes 0,1) ─────────────────────────── */
                float stickL_cx = 320.0f, stickL_cy = 160.0f, stick_r = 45.0f, dot_r = 8.0f;
                draw_text_centered(ren, f_ftr, tr("Stick Izq.", "Left Stick"), c_gray, stickL_cx, stickL_cy - 70.0f);
                { SDL_Color ring_c = g_theme.accent; SDL_Color bg_c = g_theme.bg;
                  draw_rounded_rect_outline(ren, stickL_cx - stick_r, stickL_cy - stick_r, stick_r*2, stick_r*2, stick_r, 2.0f, ring_c, bg_c); }
                { SDL_Color deadzone_c = COL_DEADZONE;
                  draw_circle_filled(ren, stickL_cx, stickL_cy, stick_r * 0.10f, deadzone_c); }
                Sint16 axL_x = SDL_GetJoystickAxis(joy, 0);
                Sint16 axL_y = SDL_GetJoystickAxis(joy, 1);
                float normL_x = (float)axL_x / 32767.0f;
                float normL_y = (float)axL_y / 32767.0f;
                float magL = SDL_sqrtf(normL_x * normL_x + normL_y * normL_y);
                if (magL > 1.0f) { normL_x /= magL; normL_y /= magL; }
                float dotL_x = stickL_cx + normL_x * (stick_r - dot_r);
                float dotL_y = stickL_cy + normL_y * (stick_r - dot_r);
                { bool l3_pressed = (SDL_GetNumJoystickButtons(joy) > 11) && SDL_GetJoystickButton(joy, 11);
                  SDL_Color dot_c = l3_pressed ? g_theme.alert : g_theme.accent;
                  draw_circle_filled(ren, dotL_x, dotL_y, dot_r, dot_c); }
                { char buf[24]; snprintf(buf, sizeof(buf), "X:%d Y:%d", axL_x, axL_y);
                  draw_text_centered(ren, f_gxsm, buf, c_gray, stickL_cx, stickL_cy + stick_r + 10.0f); }

                /* ── STICK DERECHO (ejes 2,3) ───────────────────────────── */
                float stickR_cx = 500.0f, stickR_cy = 160.0f;
                draw_text_centered(ren, f_ftr, tr("Stick Dcho.", "Right Stick"), c_gray, stickR_cx, stickR_cy - 70.0f);
                { SDL_Color ring_c = g_theme.accent; SDL_Color bg_c = g_theme.bg;
                  draw_rounded_rect_outline(ren, stickR_cx - stick_r, stickR_cy - stick_r, stick_r*2, stick_r*2, stick_r, 2.0f, ring_c, bg_c); }
                { SDL_Color deadzone_c = COL_DEADZONE;
                  draw_circle_filled(ren, stickR_cx, stickR_cy, stick_r * 0.10f, deadzone_c); }
                Sint16 axR_x = SDL_GetJoystickAxis(joy, 2);
                Sint16 axR_y = SDL_GetJoystickAxis(joy, 3);
                float normR_x = (float)axR_x / 32767.0f;
                float normR_y = (float)axR_y / 32767.0f;
                float magR = SDL_sqrtf(normR_x * normR_x + normR_y * normR_y);
                if (magR > 1.0f) { normR_x /= magR; normR_y /= magR; }
                float dotR_x = stickR_cx + normR_x * (stick_r - dot_r);
                float dotR_y = stickR_cy + normR_y * (stick_r - dot_r);
                { bool r3_pressed = (SDL_GetNumJoystickButtons(joy) > 12) && SDL_GetJoystickButton(joy, 12);
                  SDL_Color dot_c = r3_pressed ? g_theme.alert : g_theme.accent;
                  draw_circle_filled(ren, dotR_x, dotR_y, dot_r, dot_c); }
                { char buf[24]; snprintf(buf, sizeof(buf), "X:%d Y:%d", axR_x, axR_y);
                  draw_text_centered(ren, f_gxsm, buf, c_gray, stickR_cx, stickR_cy + stick_r + 10.0f); }

                /* ── BOTONES (indice SDL crudo, sin asumir nombres no verificados) ── */
                /* El D-pad se expone via HID tambien como BTN_DPAD_*
                 * (indices 13-16), pero SDL los redirige solo al HAT y
                 * nunca los reporta como pulsados via
                 * SDL_GetJoystickButton — verificado empiricamente en esta
                 * pantalla. Se excluyen del grid (maximo 12: los digitales
                 * reales) para no mostrar recuadros que nunca se iluminan. */
                int n_btn_raw = SDL_GetNumJoystickButtons(joy);
                int n_btn = (n_btn_raw > 13) ? 13 : n_btn_raw;
                draw_text_centered(ren, f_ftr, tr("Botones", "Buttons"), c_gray, SCREEN_W / 2.0f, 260.0f);
                float btn_y0 = 285.0f, btn_w = 36.0f, btn_h = 36.0f, btn_gap = 8.0f;
                static const int btn_row_sizes[2] = {7, 6}; /* 13 botones reales: 7 arriba, 6 abajo */
                for (int b = 0; b < n_btn; b++) {
                    int row = (b < btn_row_sizes[0]) ? 0 : 1;
                    int col = (row == 0) ? b : (b - btn_row_sizes[0]);
                    int items_this_row = btn_row_sizes[row];
                    float row_w = items_this_row * btn_w + (items_this_row - 1) * btn_gap;
                    float btn_x0 = (SCREEN_W - row_w) / 2.0f;
                    float bx = btn_x0 + col * (btn_w + btn_gap);
                    float by = btn_y0 + row * (btn_h + btn_gap);
                    bool pressed = SDL_GetJoystickButton(joy, b);
                    if (pressed) {
                        SDL_Color bc = g_theme.accent;
                        draw_rounded_rect_filled(ren, bx, by, btn_w, btn_h, 6.0f, bc);
                    } else {
                        SDL_Color border_c = g_theme.accent, bg_c = COL_KEY_BG;
                        draw_rounded_rect_outline(ren, bx, by, btn_w, btn_h, 6.0f, 2.0f, border_c, bg_c);
                    }
                    char bl[4]; snprintf(bl, sizeof(bl), "%d", b);
                    int tw = 0, th = 0;
                    TTF_GetStringSize(f_ftr, bl, 0, &tw, &th);
                    SDL_Color txt_c = pressed ? (SDL_Color){0,0,0,255} : g_theme.accent;
                    draw_text(ren, f_ftr, bl, txt_c, bx + btn_w/2.0f - (float)tw/2.0f, by + btn_h/2.0f - (float)th/2.0f);
                }

                /* Nombre del boton pulsado, segun orden estandar evdev/SDL
                 * (indices 0,1,2,4,5,8,9 confirmados via constantes
                 * BTN_SDL_* ya existentes; el resto inferido por orden de
                 * aparicion en evtest, autoverificable en esta pantalla). */
                {
                    static const char *CTRL_BTN_NAMES[] = {
                        "B (SOUTH)", "A (EAST)", "X (NORTH)", "Y (WEST)",
                        "L1", "R1", "L2", "R2",
                        "SELECT", "START", "MODE",
                        "L3", "R3",
                        "DPAD UP", "DPAD DOWN", "DPAD LEFT", "DPAD RIGHT"
                    };
                    int n_names = (int)(sizeof(CTRL_BTN_NAMES) / sizeof(CTRL_BTN_NAMES[0]));
                    char active_btns_str[160] = "";
                    bool any_pressed = false;
                    for (int b = 0; b < n_btn && b < n_names; b++) {
                        if (SDL_GetJoystickButton(joy, b)) {
                            if (any_pressed && strlen(active_btns_str) < sizeof(active_btns_str) - 24)
                                strcat(active_btns_str, " + ");
                            if (strlen(active_btns_str) < sizeof(active_btns_str) - strlen(CTRL_BTN_NAMES[b]) - 1)
                                strcat(active_btns_str, CTRL_BTN_NAMES[b]);
                            any_pressed = true;
                        }
                    }
                    /* El D-pad es un HAT, no un boton digital: no lo cubre
                     * el bucle de arriba. Se anaden sus 4 nombres (indices
                     * 13-16 de CTRL_BTN_NAMES) segun el estado del hat. */
                    {
                        Uint8 hat = SDL_GetJoystickHat(joy, 0);
                        static const struct { Uint8 mask; int name_idx; } hat_map[4] = {
                            {SDL_HAT_UP, 13}, {SDL_HAT_DOWN, 14},
                            {SDL_HAT_LEFT, 15}, {SDL_HAT_RIGHT, 16}
                        };
                        for (int hi = 0; hi < 4; hi++) {
                            if ((hat & hat_map[hi].mask) && hat_map[hi].name_idx < n_names) {
                                const char *nm = CTRL_BTN_NAMES[hat_map[hi].name_idx];
                                if (any_pressed && strlen(active_btns_str) < sizeof(active_btns_str) - 24)
                                    strcat(active_btns_str, " + ");
                                if (strlen(active_btns_str) < sizeof(active_btns_str) - strlen(nm) - 1)
                                    strcat(active_btns_str, nm);
                                any_pressed = true;
                            }
                        }
                    }
                    if (any_pressed) {
                        SDL_Color name_c = g_theme.accent;
                        draw_text_centered(ren, f_ftr, active_btns_str, name_c, SCREEN_W / 2.0f, 385.0f);
                    }
                }
            }

            { SDL_Color joytest_c = g_theme.accent;
              draw_text_right(ren, f_ftr, "armiga-joytest v1.1", joytest_c, SCREEN_W - 20.0f, 414.0f); }
            /* Test de vibracion: mantener L2 (indice 6, confirmado en
             * hardware) dispara un pulso corto de rumble, repetido
             * mientras se mantenga pulsado (50ms por pulso, sin overlap
             * agresivo gracias al propio SDL que reemplaza el efecto
             * activo en cada llamada). */
            if (joy && SDL_GetNumJoystickButtons(joy) > 6 && SDL_GetJoystickButton(joy, 6)) {
                SDL_RumbleJoystick(joy, 0x4000, 0x8000, 50);
            }
            draw_line(ren, CX, 438.0f, SCREEN_W - 20.0f, 438.0f, c_selbg);
            draw_footer(ren, f_ftr, tr("[SELECT+START] Volver  [L2] Test vibración", "[SELECT+START] Back  [L2] Vibration Test"), s_version);
        } /* end STATE_CONTROLLER_TEST */

        if (screenshot_capture_pending) {
            SDL_Surface *clean_frame_for_screenshot = SDL_RenderReadPixels(ren, NULL);
            take_screenshot(ren, SCREEN_W, SCREEN_H, clean_frame_for_screenshot);
            if (clean_frame_for_screenshot) SDL_DestroySurface(clean_frame_for_screenshot);
            screenshot_capture_pending = false;
        }
        /* Flash blanco al hacer screenshot */
        if (volume_popup_until > 0 && SDL_GetTicks() < volume_popup_until) {
            /* Pildora gruesa: icono de volumen a la izquierda dentro de
             * la propia pildora, slider ocupando el resto. Sin texto ni
             * porcentaje numerico, solo icono + barra (patron OSD tipico
             * de volumen en handhelds). */
            float pw = 220.0f, ph = 56.0f;
            float px = (SCREEN_W - pw) / 2.0f;
            float py = SCREEN_H - ph - 85.0f;
            draw_rounded_rect_filled(ren, px, py, pw, ph, ph / 2.0f, g_theme.row_bg);

            float icon_size = 28.0f;
            float icon_x = px + 14.0f;
            float icon_y = py + (ph - icon_size) / 2.0f;
            if (volume_icon_tex) {
                SDL_SetTextureColorMod(volume_icon_tex, g_theme.text_light.r, g_theme.text_light.g, g_theme.text_light.b);
                SDL_FRect icon_dst = {icon_x, icon_y, icon_size, icon_size};
                SDL_RenderTexture(ren, volume_icon_tex, NULL, &icon_dst);
            }

            float bar_x = icon_x + icon_size + 14.0f;
            float bar_w = px + pw - 16.0f - bar_x;
            float bar_h = 10.0f;
            float bar_y = py + (ph - bar_h) / 2.0f;
            float vfrac = bar_smooth(&s_vol_shown, &s_vol_t, volume_pct / 100.0f, true);
            draw_bar_rounded(ren, bar_x, bar_y, bar_w, bar_h, vfrac, g_theme.bg, g_theme.accent);
        } else {
            volume_popup_until = 0;
            bar_smooth(&s_vol_shown, &s_vol_t, volume_pct / 100.0f, false);
        }

        if (brightness_popup_until > 0 && SDL_GetTicks() < brightness_popup_until) {
            /* Misma pildora que el popup de volumen: icono a la izquierda,
             * slider ocupando el resto, sin texto. */
            float pw2 = 220.0f, ph2 = 56.0f;
            float px2 = (SCREEN_W - pw2) / 2.0f;
            float py2 = SCREEN_H - ph2 - 85.0f;
            draw_rounded_rect_filled(ren, px2, py2, pw2, ph2, ph2 / 2.0f, g_theme.row_bg);

            float icon_size2 = 28.0f;
            float icon_x2 = px2 + 14.0f;
            float icon_y2 = py2 + (ph2 - icon_size2) / 2.0f;
            if (brightness_icon_tex) {
                SDL_SetTextureColorMod(brightness_icon_tex, g_theme.text_light.r, g_theme.text_light.g, g_theme.text_light.b);
                SDL_FRect icon_dst2 = {icon_x2, icon_y2, icon_size2, icon_size2};
                SDL_RenderTexture(ren, brightness_icon_tex, NULL, &icon_dst2);
            }

            float bar_x2 = icon_x2 + icon_size2 + 14.0f;
            float bar_w2 = px2 + pw2 - 16.0f - bar_x2;
            float bar_h2 = 10.0f;
            float bar_y2 = py2 + (ph2 - bar_h2) / 2.0f;
            float bfrac = bar_smooth(&s_bri_shown, &s_bri_t, brightness_pct / 100.0f, true);
            draw_bar_rounded(ren, bar_x2, bar_y2, bar_w2, bar_h2, bfrac, g_theme.bg, g_theme.accent);
        } else {
            brightness_popup_until = 0;
            bar_smooth(&s_bri_shown, &s_bri_t, brightness_pct / 100.0f, false);
        }

        if (s_toast_msg && SDL_GetTicks() < s_toast_until) {
            int tw = 0, th = 0;
            TTF_GetStringSize(f_ftr, s_toast_msg, 0, &tw, &th);
            float pw = (float)tw + 40.0f, ph = 40.0f;
            float px = (SCREEN_W - pw) / 2.0f, py = 385.0f;
            draw_rounded_rect_filled(ren, px, py, pw, ph, ph / 2.0f, g_theme.row_bg);
            draw_text(ren, f_ftr, s_toast_msg, g_theme.accent, px + 20.0f, py + (ph - (float)th) / 2.0f);
        }

        if (diag_pid > 0 || (diag_msg_until > 0 && SDL_GetTicks() < diag_msg_until)) {
            float pw = 420.0f, ph = 64.0f;
            float px = (SCREEN_W - pw) / 2.0f;
            float py = SCREEN_H - ph - 70.0f;
            draw_rounded_rect_filled(ren, px, py, pw, ph, 16.0f, g_theme.row_bg);
            if (diag_pid > 0) {
                draw_text_animdots(ren, f_ftr, tr("Generando informe", "Generating report"),
                                   g_theme.text_light, px + 24.0f, py + 22.0f, SDL_GetTicks());
            } else if (diag_msg_ok) {
                draw_text_centered(ren, f_ftr, tr("Informe guardado en diagnostics/", "Report saved in diagnostics/"),
                                   g_theme.text_light, SCREEN_W / 2.0f, py + 10.0f);
                draw_text_centered(ren, f_ftr, diag_msg, g_theme.accent, SCREEN_W / 2.0f, py + 34.0f);
            } else {
                draw_text_centered(ren, f_ftr, tr("No se pudo generar el informe", "Could not generate the report"),
                                   g_theme.text_light, SCREEN_W / 2.0f, py + 22.0f);
            }
        } else if (diag_msg_until > 0) {
            diag_msg_until = 0;
        }

        if (screenshot_flash_until > 0 && SDL_GetTicks() < screenshot_flash_until) {
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(ren, 255, 255, 255, 180);
            SDL_FRect flash_rect = {0, 0, (float)SCREEN_W, (float)SCREEN_H};
            SDL_RenderFillRect(ren, &flash_rect);
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
        } else {
            screenshot_flash_until = 0;
        }
        draw_screen_corners(ren, SCREEN_W, SCREEN_H, 22.0f);
        if (show_fps_counter) {
            fps_frame_count++;
            Uint64 fps_now_ns = SDL_GetTicksNS();
            float fps_elapsed = (float)(fps_now_ns - fps_last_update) / 1000000000.0f;
            if (fps_elapsed >= 0.5f) {
                fps_display = (float)fps_frame_count / fps_elapsed;
                fps_frame_count = 0;
                fps_last_update = fps_now_ns;
            }
            char fps_buf[16];
            snprintf(fps_buf, sizeof(fps_buf), "%.0f FPS", fps_display);
            SDL_Color c_fps_white = COL_WHITE;
            draw_text_right(ren, f_sm, fps_buf, c_fps_white, SCREEN_W - 20.0f, 70.0f);
        }
        SDL_RenderPresent(ren);
        {
            /* El splash de arranque sigue en fb0: borrarlo una vez, ya tapado por el primer
             * fotograma, para que no reaparezca al soltar el DRM master (apagar/reiniciar). */
            static bool s_fb0_cleared = false;
            if (!s_fb0_cleared) { s_fb0_cleared = true; clear_fb0(); }
        }
        /* VSync activo (SDL_SetRenderVSync) sustituye al SDL_Delay(16):
         * RenderPresent bloquea hasta el siguiente VBlank, 0% CPU en espera. */
        /* Con la pantalla atenuada por inactividad (dim_active), el
         * contenido apenas cambia: forzar ~15 FPS en vez de 60/120 reduce
         * el consumo de GPU/SoC en reposo sin perder responsividad real,
         * ya que cualquier input restaura el brillo y sale de este modo
         * de inmediato (ver el bloque de arriba que hace continue en
         * cuanto detecta un evento). */
        if (dim_active) {
            SDL_Delay(66);
        }
        /* Confirmar arranque exitoso ante el mecanismo de rollback A/B,
         * una sola vez, tras el primer frame realmente dibujado en
         * pantalla (prueba de que SDL/DRM y el launcher arrancaron bien,
         * no solo que los scripts init.d terminaron sin error). */
        static bool boot_confirmed = false;
        if (!boot_confirmed) {
            system("/etc/init.d/S02bootcheck confirm >/dev/null 2>&1 &");
            boot_confirmed = true;
        }
    }

    if (volume_save_pending) {
        save_volume_config(volume_pct);
        volume_save_pending = false;
    }
    if (logo_tex) SDL_DestroyTexture(logo_tex);
    cover_release();
    for (int mi = 0; mi < MENU_ICON_COUNT; mi++)
        if (menu_icon_tex[mi]) SDL_DestroyTexture(menu_icon_tex[mi]);
    if (wifi_icon_tex) SDL_DestroyTexture(wifi_icon_tex);
    if (bt_icon_tex) SDL_DestroyTexture(bt_icon_tex);
    for (int bi = 0; bi < 5; bi++) {
        if (battery_icon_levels[bi]) SDL_DestroyTexture(battery_icon_levels[bi]);
    }
    if (s_battery_charging_icon_tex) SDL_DestroyTexture(s_battery_charging_icon_tex);
    if (perf_bolt_tex) SDL_DestroyTexture(perf_bolt_tex);
    if (update_badge_tex) SDL_DestroyTexture(update_badge_tex);
    if (perf_scale_tex) SDL_DestroyTexture(perf_scale_tex);
    if (perf_battery_tex) SDL_DestroyTexture(perf_battery_tex);
    if (arexx_icon_tex) SDL_DestroyTexture(arexx_icon_tex);
    free(arexx_output);
    if (update_icon_tex) SDL_DestroyTexture(update_icon_tex);
    if (joy) SDL_CloseJoystick(joy);
    TTF_CloseFont(f_sm);
    TTF_CloseFont(f_med);
    TTF_CloseFont(f_lg);
    TTF_CloseFont(f_xs);
    TTF_CloseFont(f_xsm);
    TTF_CloseFont(f_status_bold);
    TTF_CloseFont(f_title);
    TTF_CloseFont(f_gmed);
    TTF_CloseFont(f_gsm);
    TTF_CloseFont(f_mnu);
    TTF_CloseFont(f_ftr);
    TTF_CloseFont(f_gset);
    TTF_CloseFont(f_garx);
    TTF_CloseFont(f_gcr);
    TTF_CloseFont(f_gpw);
    TTF_CloseFont(f_gxs);
    TTF_CloseFont(f_gxsm);
    TTF_CloseFont(f_glg);
    TTF_CloseFont(f_badge);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    TTF_Quit();
    if (s_audio_stream) {
        SDL_PauseAudioStreamDevice(s_audio_stream);
        SDL_DestroyAudioStream(s_audio_stream);
        s_audio_stream = NULL;
    }
    SDL_Quit();
    clear_fb0();

    switch (exec_req) {
        case EXEC_SHELL: {
            if (!redirect_stdio_to_local_console()) return 1;
            const char *shell = getenv("SHELL");
            if (!shell || shell[0] == '\0') shell = "/bin/sh";
            execl(shell, shell, "-i", (char *)NULL);
            fprintf(stderr, "armiga-launcher: no se pudo ejecutar %s: %s\n",
                    shell, strerror(errno));
            return 1;
        }
        case EXEC_DEV_TERMINAL: {
            if (!redirect_stdio_to_local_console()) return 1;
            const char *shell = getenv("SHELL");
            if (!shell || shell[0] == '\0') shell = "/bin/sh";
            execl(shell, shell, "-i", (char *)NULL);
            fprintf(stderr, "armiga-launcher: no se pudo ejecutar %s: %s\n",
                    shell, strerror(errno));
            return 1;
        }
        case EXEC_DEV_BTOP:
            if (!redirect_stdio_to_local_console()) return 1;
            execl("/usr/bin/btop", "btop", "--force-utf", (char *)NULL);
            fprintf(stderr, "armiga-launcher: no se pudo ejecutar btop: %s\n",
                    strerror(errno));
            return 1;
        case EXEC_REBOOT:
            redirect_stdio_to_local_console();
            write(STDOUT_FILENO, "\033[?25l", 6); /* sin cursor parpadeando al apagar/reiniciar */
            execl("/sbin/reboot", "reboot", (char *)NULL);
            fprintf(stderr, "armiga-launcher: no se pudo ejecutar reboot: %s\n",
                    strerror(errno));
            return 1;
        case EXEC_SHUTDOWN:
            redirect_stdio_to_local_console();
            write(STDOUT_FILENO, "\033[?25l", 6); /* sin cursor parpadeando al apagar/reiniciar */
            system("amixer sset 'Speaker' off >/dev/null 2>&1");
            execl("/sbin/poweroff", "poweroff", (char *)NULL);
            fprintf(stderr, "armiga-launcher: no se pudo ejecutar poweroff: %s\n",
                    strerror(errno));
            return 1;
        case EXEC_NONE:
        default:
            if (relaunch_after_retroarch) {
                struct timespec pt0;
                clock_gettime(CLOCK_BOOTTIME, &pt0);
                time_t pt_wall0 = time(NULL);
                set_retroarch_refresh_rate(read_refresh_hz());
                pid_t pid = fork();
                if (pid == 0) {
                    /* hijo: RetroArch toma la pantalla/DRM.
                     * Forzamos HOME porque el launcher arranca desde
                     * inittab con un entorno minimo (sin HOME), y
                     * RetroArch falla en silencio sin esa variable. */
                    setenv("HOME", "/root", 1);
                    /* Fuerza audio_volume=0.0 en el override de core justo
                     * antes de lanzar, para que el volumen real (ALSA DAC,
                     * fijado por el usuario en el launcher) sea siempre la
                     * unica fuente de verdad, sin importar si una partida
                     * anterior guardo un audio_volume distinto en el
                     * override de PUAE2021 (comportamiento habitual al usar
                     * "Guardar configuracion de core" en RetroArch). */
                    set_retroarch_volume_neutral();
                    if (direct_launch_rom && direct_launch_rom_path[0]) {
                        execl("/usr/bin/retroarch", "retroarch",
                              "-L", direct_launch_core_path[0] ? direct_launch_core_path : "/usr/lib/libretro/puae2021_libretro.so",
                              direct_launch_rom_path, (char *)NULL);
                    } else {
                        execl("/usr/bin/retroarch", "retroarch", (char *)NULL);
                    }
                    fprintf(stderr, "armiga-launcher: no se pudo ejecutar retroarch: %s\n",
                            strerror(errno));
                    _exit(1);
                } else if (pid > 0) {
                    int status;
                    waitpid(pid, &status, 0);
                    {
                        /* Solo se acredita tiempo si RetroArch reescribio el
                         * historial durante esta sesion (se cargo contenido) */
                        struct timespec pt1;
                        clock_gettime(CLOCK_BOOTTIME, &pt1);
                        struct stat pst;
                        if (stat(RETROARCH_HISTORY_PATH, &pst) == 0 &&
                            pst.st_mtime >= pt_wall0 - 1) {
                            char pn[256], pr[400], pc[256];
                            if (get_last_played_game(pn, sizeof(pn), pr, sizeof(pr),
                                                     pc, sizeof(pc)))
                                playtime_add(pr, 0, (unsigned long)(pt1.tv_sec - pt0.tv_sec));
                        }
                    }
                    direct_launch_rom = false;
                    /* al terminar RetroArch, volvemos al inicio del for(;;)
                     * para reinicializar SDL/DRM desde cero */
                    continue;
                } else {
                    fprintf(stderr, "armiga-launcher: fork() fallo: %s\n",
                            strerror(errno));
                }
            }
            return 0;
    }
    } /* for(;;) */
}
