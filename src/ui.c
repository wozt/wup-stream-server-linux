/* WUP_V8_UI_POLISH */
#define _GNU_SOURCE
#include "ui.h"
#include "x11util.h"
#include "kms_permissions.h"
#include "select.h"
#include "window_pick.h"
#include "input.h"
#include "server.h"
#include "viz.h"
#include "i18n.h" /* WUP_V6_JSON_LANGUAGES */
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>

struct ui_t {
    settings_t *s;
    server_t *srv;
    GtkWidget *window;
    GtkStatusIcon *tray;
    GtkWidget *status_lbl, *stats_lbl;
    GtkWidget *stream_btn;
    /* source */
    GtkWidget *src_combo, *scr_row, *screen_combo, *win_row, *win_combo;
    GtkListStore *win_store;
    GtkWidget *region_box, *region_lbl;
    GtkWidget *region_button, *window_pick_button;
    gboolean region_picking, window_picking;
    /* quality */
    GtkWidget *preset_combo, *crf_spin, *kbps_spin, *lowlat_chk; /* WUP_V913_GOP_HIDDEN */
    GtkWidget *src_frame, *qual_frame;
    /* input */
    GtkWidget *mode_combo, *dz_spin, *sens_spin, *invert_chk;
    GtkWidget *brightness_scale;
    gint64 brightness_feedback_after;
    GtkWidget *gyro_combo, *gyro_sens_spin, *touch_chk, *rstick_chk;
    GtkWidget *key_entries[18];
    GtkWidget *cmd_combo;
    GtkWidget *stick_entries[8];
    GtkWidget *viz_area, *black_chk;
    GtkWidget *camera_announce_chk, *camera_preview_chk;
    GtkWidget *row1, *row2, *input_cols; /* adaptive layout */
    int stream_icon_mode; /* update button icon only on state changes */
    GtkCssProvider *theme_css;
    GtkWidget *theme_combo;
    GPtrArray *themes; /* WUP_V5_JSON_THEMES */
    wup_i18n_t *i18n; /* WUP_V6_JSON_LANGUAGES */
    GtkWidget *language_combo;
    GtkWidget *brand_title, *theme_title, *language_title;
    /* audio */
    GtkWidget *aout_chk, *ain_chk, *monitor_combo;
    /* pad */
    GtkWidget *ip_entry, *autostart_chk;
    guint save_id;
};

/* ---------- helpers ---------- */

static gboolean save_cb(gpointer p) {
    ui_t *u = p;
    settings_save(u->s);
    u->save_id = 0;
    return G_SOURCE_REMOVE;
}

static void schedule_save(ui_t *u) {
    if (u->save_id) g_source_remove(u->save_id);
    u->save_id = g_timeout_add(800, save_cb, u);
}

/* Synchronize immutable streaming settings only when a control changes. */
static void commit_capture(ui_t *u) { schedule_save(u); server_restart_capture(u->srv); }
static void commit_reconnect(ui_t *u) { schedule_save(u); server_request_reconnect(u->srv); }
static void commit_live(ui_t *u) { schedule_save(u); server_sync_settings(u->srv); }

/* WUP_V5_JSON_THEMES: data-driven palettes; user-defined themes can override shipped IDs.
 * No CSS is read from JSON: only validated hexadecimal colors enter the provider.
 * The selected ID, not a numeric index, is persisted in settings.json. */
typedef struct {
    char *id, *name;
    char *ui[11];
    char *pad[8];
} wup_theme_t;

static const char *const wup_ui_keys[] = {
    "background", "panel", "entry", "border", "text", "muted",
    "accent", "button", "hover", "active", "negative"
};
static const char *const wup_pad_keys[] = {
    "background", "shell", "screen", "border",
    "text", "muted", "accent", "negative"
};

static void wup_theme_free(gpointer obj) {
    wup_theme_t *t = obj;
    if (!t) return;
    g_free(t->id); g_free(t->name);
    for (guint i=0; i<G_N_ELEMENTS(t->ui); i++) g_free(t->ui[i]);
    for (guint i=0; i<G_N_ELEMENTS(t->pad); i++) g_free(t->pad[i]);
    g_free(t);
}

static gboolean wup_hex_color(const char *s) {
    if (!s || strlen(s) != 7 || s[0] != '#') return FALSE;
    for (guint i=1; i<7; i++)
        if (!g_ascii_isxdigit(s[i])) return FALSE;
    return TRUE;
}

static gboolean wup_id_valid(const char *s) {
    if (!s || !*s || strlen(s) > 63) return FALSE;
    for (; *s; s++)
        if (!(g_ascii_islower(*s) || g_ascii_isdigit(*s) ||
              *s == '-' || *s == '_')) return FALSE;
    return TRUE;
}

static gboolean wup_read_colors(JsonObject *object, const char *const *keys,
                                 guint count, char **output) {
    if (!object) return FALSE;
    for (guint i=0; i<count; i++) {
        if (!json_object_has_member(object, keys[i])) return FALSE;
        JsonNode *n = json_object_get_member(object, keys[i]);
        if (!n || !JSON_NODE_HOLDS_VALUE(n) ||
            json_node_get_value_type(n) != G_TYPE_STRING) return FALSE;
        const char *s = json_node_get_string(n);
        if (!wup_hex_color(s)) return FALSE;
        output[i] = g_strdup(s);
    }
    return TRUE;
}

static wup_theme_t *wup_theme_read(const char *path) {
    JsonParser *parser = json_parser_new();
    GError *err = NULL;
    if (!json_parser_load_from_file(parser, path, &err)) {
        g_warning("Theme %s: %s", path, err ? err->message : "parse error");
        g_clear_error(&err); g_object_unref(parser);
        return NULL;
    }
    JsonNode *node = json_parser_get_root(parser);
    JsonObject *obj = node && JSON_NODE_HOLDS_OBJECT(node)
                    ? json_node_get_object(node) : NULL;
    const char *id = obj ? json_object_get_string_member_with_default(obj,"id",NULL) : NULL;
    const char *name = obj ? json_object_get_string_member_with_default(obj,"name",NULL) : NULL;
    if (!wup_id_valid(id) || !name || !*name || strlen(name) > 100) {
        g_warning("Theme %s: invalid id/name",path);
        g_object_unref(parser); return NULL;
    }
    JsonObject *colors = json_object_has_member(obj,"colors") ?
                         json_object_get_object_member(obj,"colors") : NULL;
    JsonObject *gamepad = json_object_has_member(obj,"gamepad") ?
                          json_object_get_object_member(obj,"gamepad") : NULL;
    wup_theme_t *t = g_new0(wup_theme_t,1);
    t->id=g_strdup(id); t->name=g_strdup(name);
    gboolean ok = wup_read_colors(colors, wup_ui_keys,
                         G_N_ELEMENTS(wup_ui_keys),t->ui) &&
                  wup_read_colors(gamepad,wup_pad_keys,
                         G_N_ELEMENTS(wup_pad_keys),t->pad);
    if (!ok) {
        g_warning("Theme %s: missing or invalid #RRGGBB color",path);
        wup_theme_free(t); t=NULL;
    }
    g_object_unref(parser);
    return t;
}

static gint wup_filename_order(gconstpointer a, gconstpointer b) {
    return g_strcmp0(a,b);
}

static void wup_scan_theme_dir(GPtrArray *themes, const char *folder) {
    if (!folder) return;
    GDir *dir = g_dir_open(folder, 0, NULL);
    if (!dir) return;
    GList *names = NULL;
    const char *name;
    while ((name=g_dir_read_name(dir))) {
        if (g_str_has_suffix(name,".json"))
            names = g_list_prepend(names, g_strdup(name));
    }
    g_dir_close(dir);
    names = g_list_sort(names,wup_filename_order);
    for (GList *it=names; it; it=it->next) {
        char *path = g_build_filename(folder,(const char*)it->data,NULL);
        wup_theme_t *t = wup_theme_read(path);
        if (t) {
            gboolean replaced=FALSE;
            for (guint i=0; i<themes->len; i++) {
                wup_theme_t *old = g_ptr_array_index(themes,i);
                if (g_strcmp0(old->id,t->id)==0) {
                    g_ptr_array_index(themes,i)=t;
                    wup_theme_free(old);
                    replaced=TRUE;
                    break;
                }
            }
            if (!replaced) g_ptr_array_add(themes,t);
        }
        g_free(path);
    }
    g_list_free_full(names,g_free);
}

static GPtrArray *wup_load_themes(void) {
    GPtrArray *themes = g_ptr_array_new_with_free_func(wup_theme_free);
    char *exe=g_file_read_link("/proc/self/exe",NULL);
    char *dir=exe ? g_path_get_dirname(exe) : NULL;
    /* WUP_V911_APPIMAGE_ASSETS: the AppImage binary lives at AppDir/usr/bin,
     * while JSON assets are installed under AppDir/usr/share/wupstreamd.
     * This works without XDG_DATA_DIRS or the original source tree. */
    char *bundled=dir ? g_build_filename(dir,"..","share","wupstreamd","themes",NULL) : NULL;
    const char *app_root=g_getenv("APPDIR");
    char *app_data=app_root ? g_build_filename(app_root,"usr","share","wupstreamd","themes",NULL) : NULL;
    char *dev=dir ? g_build_filename(dir,"..","data","themes",NULL) : NULL;
    char *local=g_build_filename("data","themes",NULL);
    /* Precedence, low -> high: system install, source tree, user folder. */
    const gchar *const *datadirs = g_get_system_data_dirs();
    for (guint i=0; datadirs && datadirs[i]; i++) {
        char *installed=g_build_filename(datadirs[i],"wupstreamd","themes",NULL);
        wup_scan_theme_dir(themes,installed);
        g_free(installed);
    }
    wup_scan_theme_dir(themes,bundled);
    wup_scan_theme_dir(themes,app_data);
    wup_scan_theme_dir(themes,dev);
    if (!dev || !g_file_test(dev,G_FILE_TEST_IS_DIR))
        wup_scan_theme_dir(themes,local);
    char *usr=g_build_filename(g_get_user_config_dir(),"wup-stream-serveur","themes",NULL);
    wup_scan_theme_dir(themes,usr);  /* user JSON takes precedence */
    g_free(usr);g_free(local);g_free(dev);g_free(app_data);g_free(bundled);g_free(dir);g_free(exe);
    return themes;
}

static wup_theme_t *wup_selected_theme(ui_t *u) {
    if (!u || !u->themes) return NULL;
    for (guint i=0; i<u->themes->len; i++) {
        wup_theme_t *t=g_ptr_array_index(u->themes,i);
        if (!g_strcmp0(t->id,u->s->theme_id)) return t;
    }
    return NULL;
}

static void wup_apply_theme(ui_t *u) {
    if (!u || !u->theme_css) return;
    wup_theme_t *t=wup_selected_theme(u);
    if (!t) return;
    const char *bg=t->ui[0],*panel=t->ui[1],*entry=t->ui[2],*border=t->ui[3];
    const char *fg=t->ui[4],*muted=t->ui[5],*accent=t->ui[6],*button=t->ui[7];
    const char *hover=t->ui[8],*active=t->ui[9];
    GString *css=g_string_new(NULL);
    g_string_append_printf(css,
        "window.wup-settings, .wup-settings { background-color:%s; color:%s; }"
        ".wup-settings * { font-size: 11px; }"
        ".wup-settings frame { background-color:%s; border:1px solid %s; border-radius:8px; "
        "margin:1px; padding:2px; }"
        ".wup-settings .wup-section-title { color:%s; font-weight:bold; padding:0 3px 0 0; }"
        ".wup-settings label { color:%s; padding:0; }"
        ".wup-settings label:disabled { color:%s; }"
        ".wup-settings headerbar, .wup-settings .titlebar, "
        "window.wup-settings headerbar, window.wup-settings .titlebar { "
        "background-image:none; background-color:%s; color:%s; "
        "border-color:%s; box-shadow:none; }"
        ".wup-settings headerbar title, .wup-settings headerbar label, "
        ".wup-settings .titlebar label { color:%s; }"
        ".wup-settings headerbar button, .wup-settings .titlebar button, "
        "window.wup-settings headerbar button, window.wup-settings .titlebar button { "
        "background-image:none; background-color:%s; color:%s; border:1px solid %s; }"
        ".wup-settings headerbar button:hover, .wup-settings .titlebar button:hover { "
        "background-color:%s; border-color:%s; }",
        bg,fg,panel,border,accent,fg,muted,
        panel,fg,border,fg,button,fg,border,hover,accent);
    g_string_append_printf(css,
        ".wup-settings button { min-height:17px; padding:1px 6px; border:1px solid %s; "
        "border-radius:5px; background-image:none; background-color:%s; color:%s; }"
        ".wup-settings button:hover { background-color:%s; border-color:%s; }"
        ".wup-settings button:active, .wup-settings button:checked { background-color:%s; }"
        ".wup-settings button:disabled { color:%s; }"
        ".wup-settings .wup-icon-button { min-width:20px; padding:1px 3px; }",
        border,button,fg,hover,accent,active,muted);
    g_string_append_printf(css,
        ".wup-settings entry { min-height:17px; padding:1px 4px; background-color:%s; "
        "color:%s; border-radius:4px; border:1px solid %s; }"
        ".wup-settings entry:focus { border-color:%s; }"
        ".wup-settings entry selection { background-color:%s; color:%s; }"
        ".wup-settings spinbutton { min-height:17px; padding:0; }"
        ".wup-settings spinbutton entry { min-height:17px; padding:1px 3px; }"
        ".wup-settings spinbutton button { min-width:14px; min-height:17px; padding:0 1px; }"
        ".wup-settings combobox { min-height:17px; padding:0; }"
        ".wup-settings combobox button { min-height:17px; padding:0 4px; }"
        ".wup-settings checkbutton { min-height:17px; padding:0; }"
        ".wup-settings checkbutton check { min-width:14px; min-height:14px; "
        "border-radius:3px; background-color:%s; border:1px solid %s; color:%s; }"
        ".wup-settings checkbutton check:checked { background-color:%s; color:%s; }"
        ".wup-settings scrolledwindow { background-color:transparent; }"
        ".wup-settings image { color:%s; }",
        entry,fg,border,accent,active,fg,entry,border,fg,active,fg,fg);
    /* WUP_V910_CHECK_HOVER: highlight only the checkbox outline on pointer
     * hover. Insensitive options remain grey and never get a hover ring.
     * This CSS has no effect on widget size or video-streaming performance. */
    g_string_append_printf(css,
        ".wup-settings checkbutton:hover check { "
        "border-color:%s; box-shadow:0 0 0 1px %s; }"
        ".wup-settings checkbutton:disabled check { "
        "border-color:%s; box-shadow:none; }",
        accent, accent, border);
    g_string_append_printf(css,
        ".wup-settings .wup-brand-title { font-size:12px; font-weight:bold; color:%s; }"
        ".wup-settings .wup-window-action { min-width:24px; min-height:22px; "
        "background-color:transparent; border-color:transparent; padding:1px; }"
        ".wup-settings .wup-window-action:hover { background-color:%s; }"
        ".wup-settings .wup-window-close:hover { background-color:%s; color:white; }",
        fg,hover,t->ui[10]);
    /* V8: Help popup body shares the live JSON theme, including light themes. */
    g_string_append_printf(css,
        ".wup-settings .wup-help textview, "
        ".wup-settings .wup-help textview text { background-color:%s; color:%s; }"
        ".wup-settings .wup-help scrolledwindow { border:1px solid %s; border-radius:6px; }",
        entry,fg,border);
    /* WUP_V9_STICK_HELP: themed, structured multilingual help. */
    g_string_append_printf(css,
        ".wup-settings .wup-help-heading { color:%s; font-weight:bold; font-size:12px; }"
        ".wup-settings .wup-help-key { color:%s; font-weight:bold; font-family:monospace; }",
        accent,fg);
    /* The question mark remains legible with every JSON theme. */
    g_string_append(css,
        ".wup-settings .wup-help-question { font-weight: 800; min-width: 22px; }");
    /* WUP_V92_POPUP_THEMES */
    /* GTK3 menus/tooltips render in their own popup windows, outside
     * the .wup-settings tree. Reuse the current JSON theme palette. */
    g_string_append_printf(css,
        "window.popup, window.popup.background, "
        "menu, menu.background, "
        "popover, popover.background, popover > contents { "
        "background-image:none; background-color:%s; color:%s; "
        "border-color:%s; }",
        panel,fg,border);
    g_string_append_printf(css,
        "menu menuitem, popover modelbutton { "
        "background-image:none; background-color:%s; color:%s; "
        "border-radius:3px; padding:3px 7px; }"
        "menu menuitem label, popover modelbutton label { color:%s; }"
        "menu separator { background-color:%s; min-height:1px; }",
        entry,fg,fg,border);
    g_string_append_printf(css,
        "menu menuitem:hover, menu menuitem:selected, "
        "menu menuitem:active, popover modelbutton:hover, "
        "popover modelbutton:checked { "
        "background-image:none; background-color:%s; color:%s; }"
        "menu menuitem:hover label, menu menuitem:selected label, "
        "popover modelbutton:hover label, popover modelbutton:checked label "
        "{ color:%s; }"
        "menu menuitem:disabled, popover modelbutton:disabled { color:%s; }",
        active,fg,fg,muted);
    /* Combo boxes backed by treeviews rather than GtkMenu. */
    g_string_append_printf(css,
        "window.popup treeview.view, window.popup treeview, "
        "combobox window.popup treeview.view { "
        "background-color:%s; color:%s; }"
        "window.popup treeview.view:selected, "
        "window.popup treeview.view:focus:selected { "
        "background-color:%s; color:%s; }"
        ".wup-settings combobox arrow { color:%s; }",
        entry,fg,active,fg,fg);
    g_string_append_printf(css,
        "tooltip, tooltip.background, window.tooltip, window.tooltip.background { "
        "background-image:none; background-color:%s; color:%s; "
        "border:1px solid %s; border-radius:6px; }"
        "tooltip label, tooltip.background label, window.tooltip label { "
        "color:%s; padding:4px 7px; font-size:11px; }",
        panel,fg,border,fg);
    /* Apply the same palette to application-owned GTK dialogs. */
    g_string_append_printf(css,
        "window.wup-settings.dialog, window.wup-settings.dialog.background, "
        "window.wup-settings.dialog box, window.wup-settings.dialog .dialog-action-area { "
        "background-color:%s; color:%s; }"
        "window.wup-settings.dialog label { color:%s; }", bg,fg,fg);
    g_string_append_printf(css,
        "window.wup-kms-dialog { background-image:none; background-color:%s; "
        "color:%s; border:1px solid %s; border-radius:6px; }", bg,fg,border);
    /* WUP_BRIGHTNESS_THEME: use the selected JSON palette, not GTK's accent. */
    g_string_append_printf(css,
        ".wup-settings scale.wup-brightness trough { min-height:5px; background-image:none; background-color:%s; border:1px solid %s; border-radius:4px; box-shadow:none; }"
        ".wup-settings scale.wup-brightness highlight { background-image:none; background-color:%s; border-color:%s; box-shadow:none; }"
        ".wup-settings scale.wup-brightness slider { min-width:12px; min-height:12px; margin:-4px; background-image:none; background-color:%s; border:1px solid %s; border-radius:50%%; box-shadow:none; }"
        ".wup-settings scale.wup-brightness slider:hover { background-color:%s; border-color:%s; }"
        ".wup-settings scale.wup-brightness value { color:%s; }",
        entry,border,accent,accent,fg,border,hover,accent,fg);
    GError *err=NULL;
    gtk_css_provider_load_from_data(u->theme_css,css->str,-1,&err);
    if (err) {g_warning("Theme CSS: %s",err->message);g_clear_error(&err);}
    g_string_free(css,TRUE);
    if (u->viz_area) {
        pad_viz_set_palette(u->viz_area,
            t->pad[0],t->pad[1],t->pad[2],t->pad[3],
            t->pad[4],t->pad[5],t->pad[6],t->pad[7]);
    }
}

static void wup_theme_combo_changed(GtkComboBox *combo, ui_t *u) {
    const char *id=gtk_combo_box_get_active_id(combo);
    if (!id || !g_strcmp0(id,u->s->theme_id)) return;
    g_strlcpy(u->s->theme_id,id,sizeof(u->s->theme_id));
    wup_apply_theme(u);
    schedule_save(u);
}

static void wup_theme_refresh(ui_t *u) {
    if (!u || !u->theme_combo) return;
    g_signal_handlers_block_by_func(u->theme_combo,G_CALLBACK(wup_theme_combo_changed),u);
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(u->theme_combo));
    if (u->themes) g_ptr_array_unref(u->themes);
    u->themes = wup_load_themes();
    for (guint i=0; i<u->themes->len; i++) {
        wup_theme_t *t=g_ptr_array_index(u->themes,i);
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(u->theme_combo),t->id,wup_i18n_lookup(u->i18n,t->name));
    }
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(u->theme_combo),u->s->theme_id)) {
        if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(u->theme_combo),"ocean"))
            gtk_combo_box_set_active(GTK_COMBO_BOX(u->theme_combo),0);
        const char *id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(u->theme_combo));
        if (id) g_strlcpy(u->s->theme_id,id,sizeof(u->s->theme_id));
    }
    g_signal_handlers_unblock_by_func(u->theme_combo,G_CALLBACK(wup_theme_combo_changed),u);
    wup_apply_theme(u);
}

static void wup_theme_reload_clicked(GtkButton *button,ui_t *u) {
    (void)button;
    wup_theme_refresh(u);
    schedule_save(u);
}

static GtkWidget *wup_theme_dropdown(ui_t *u) {
    GtkWidget *bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,3);
    GtkWidget *l=gtk_label_new("Theme:");
    u->theme_title=l;
    gtk_box_pack_start(GTK_BOX(bar),l,FALSE,FALSE,0);
    u->theme_combo=gtk_combo_box_text_new();
    gtk_widget_set_size_request(u->theme_combo,125,-1);
    gtk_widget_set_tooltip_text(u->theme_combo,"Live theme selection (JSON files)");
    gtk_box_pack_start(GTK_BOX(bar),u->theme_combo,FALSE,FALSE,0);
    GtkWidget *reload=gtk_button_new();
    GtkWidget *icon=gtk_image_new_from_icon_name("view-refresh-symbolic",GTK_ICON_SIZE_MENU);
    gtk_container_add(GTK_CONTAINER(reload),icon);
    gtk_widget_set_tooltip_text(reload,"Reload JSON themes from disk");
    gtk_style_context_add_class(gtk_widget_get_style_context(reload),"wup-icon-button");
    gtk_box_pack_start(GTK_BOX(bar),reload,FALSE,FALSE,0);
    wup_theme_refresh(u);
    g_signal_connect(u->theme_combo,"changed",G_CALLBACK(wup_theme_combo_changed),u);
    g_signal_connect(reload,"clicked",G_CALLBACK(wup_theme_reload_clicked),u);
    return bar;
}

/* WUP_V6_JSON_LANGUAGES: data-driven locale picker beside the theme picker. */
static void wup_apply_language(ui_t *u) {
    if (!u || !u->i18n || !u->window) return;
    wup_i18n_translate_tree(u->window,u->i18n,u->status_lbl);
    if (u->viz_area) {
        const char *pad_words[] = {
            "WAITING FOR GAMEPAD", "GYRO (deg/s)", "TOUCH",
            "Start stream to read sensors", "WUP / LIVE INPUT", "ACCEL (g)"
        };
        const char *translated[6];
        for (int i=0; i<6; i++)
            translated[i]=wup_i18n_lookup(u->i18n,pad_words[i]);
        pad_viz_set_labels(u->viz_area,translated);
    }
    /* The theme dropdown is generated from theme JSON, not English widgets. */
    if (u->theme_combo) wup_theme_refresh(u);
    /* Dynamic status and stream button labels are regenerated by ui_refresh_status. */
    u->stream_icon_mode=-1;
    ui_refresh_status(u);
    gtk_window_set_title(GTK_WINDOW(u->window),
                         wup_i18n_lookup(u->i18n,"WUP Stream — Settings"));
}

static void wup_language_changed(GtkComboBox *combo,ui_t *u) {
    const char *id=gtk_combo_box_get_active_id(combo);
    if (!id || !g_strcmp0(id,u->s->language_id)) return;
    wup_i18n_select(u->i18n,id);
    g_strlcpy(u->s->language_id,wup_i18n_selected(u->i18n),
              sizeof(u->s->language_id));
    wup_apply_language(u);
    server_sync_settings(u->srv); /* WUP_V914_GAMEPAD_LOCALE */
    schedule_save(u);
}

static void wup_language_reload(GtkButton *button,ui_t *u) {
    (void)button;
    g_signal_handlers_block_by_func(u->language_combo,
                                    G_CALLBACK(wup_language_changed),u);
    wup_i18n_reload(u->i18n);
    wup_i18n_fill_combo(u->i18n,GTK_COMBO_BOX_TEXT(u->language_combo));
    g_signal_handlers_unblock_by_func(u->language_combo,
                                      G_CALLBACK(wup_language_changed),u);
    g_strlcpy(u->s->language_id,wup_i18n_selected(u->i18n),
              sizeof(u->s->language_id));
    wup_apply_language(u);
    server_sync_settings(u->srv); /* WUP_V914_GAMEPAD_LOCALE */
    schedule_save(u);
}

static GtkWidget *wup_language_dropdown(ui_t *u) {
    GtkWidget *bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,3);
    GtkWidget *label=gtk_label_new("Language:");
    u->language_title=label;
    gtk_box_pack_start(GTK_BOX(bar),label,FALSE,FALSE,0);
    u->language_combo=gtk_combo_box_text_new();
    gtk_widget_set_size_request(u->language_combo,112,-1);
    gtk_widget_set_tooltip_text(u->language_combo,
                                "Live language selection (JSON files)");
    gtk_box_pack_start(GTK_BOX(bar),u->language_combo,FALSE,FALSE,0);
    GtkWidget *reload=gtk_button_new();
    gtk_container_add(GTK_CONTAINER(reload),
        gtk_image_new_from_icon_name("view-refresh-symbolic",GTK_ICON_SIZE_MENU));
    gtk_widget_set_tooltip_text(reload,"Reload JSON languages from disk");
    gtk_style_context_add_class(gtk_widget_get_style_context(reload),
                                "wup-icon-button");
    gtk_box_pack_start(GTK_BOX(bar),reload,FALSE,FALSE,0);
    wup_i18n_fill_combo(u->i18n,GTK_COMBO_BOX_TEXT(u->language_combo));
    g_signal_connect(u->language_combo,"changed",
                     G_CALLBACK(wup_language_changed),u);
    g_signal_connect(reload,"clicked",G_CALLBACK(wup_language_reload),u);
    return bar;
}

static GtkWidget *mk_label(const char *t) {
    GtkWidget *l = gtk_label_new(t);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    return l;
}

/* WUP_V99_COMPACT_CHECK_HITBOX: a GtkCheckButton can receive all the empty
 * horizontal space in a box. Its WHOLE allocation then toggles on a click,
 * even far beyond the visible check glyph and label. Restrict every checkbox
 * to its natural width, without changing its label, styling or callbacks. */
static GtkWidget *wup_compact_check(const char *label) {
    GtkWidget *check = gtk_check_button_new_with_label(label);
    gtk_widget_set_halign(check, GTK_ALIGN_START);
    gtk_widget_set_hexpand(check, FALSE);
    gtk_widget_set_vexpand(check, FALSE);
    return check;
}

/* WUP_V3_MODERN_DENSE_UI: symbolic icons use the system GTK theme (no PNG dependencies).
 * A small text fallback keeps controls usable with minimal icon themes. */
static gboolean has_symbol(const char *name) {
    return gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), name);
}

static GtkWidget *symbol_image(const char *name) {
    return gtk_image_new_from_icon_name(name, GTK_ICON_SIZE_MENU);
}

static void button_symbol(GtkWidget *button, const char *name) {
    if (!has_symbol(name)) return;
    gtk_button_set_image(GTK_BUTTON(button), symbol_image(name));
    gtk_button_set_always_show_image(GTK_BUTTON(button), TRUE);
    gtk_button_set_image_position(GTK_BUTTON(button), GTK_POS_LEFT);
}

static GtkWidget *symbol_button(const char *name, const char *fallback,
                                const char *tip) {
    GtkWidget *button = gtk_button_new_with_label(fallback);
    if (has_symbol(name)) {
        gtk_button_set_label(GTK_BUTTON(button), NULL);
        button_symbol(button, name);
    }
    gtk_widget_set_tooltip_text(button, tip);
    gtk_style_context_add_class(gtk_widget_get_style_context(button), "wup-icon-button");
    return button;
}

static const char *section_symbol(const char *title) {
    if (!strcmp(title, "GamePad Connection")) return "network-wireless-symbolic";
    if (!strcmp(title, "Video Source")) return "video-display-symbolic";
    if (!strcmp(title, "Quality")) return "preferences-system-symbolic";
    if (!strcmp(title, "Audio")) return "audio-volume-high-symbolic";
    if (!strcmp(title, "Inputs")) return "input-gaming-symbolic";
    if (!strcmp(title, "Gamepad (evdev)")) return "input-gaming-symbolic";
    if (!strcmp(title, "Keyboard + mouse")) return "input-keyboard-symbolic";
    if (!strcmp(title, "Touch + motion")) return "input-touchpad-symbolic";
    return "applications-system-symbolic";
}

static GtkWidget *mk_spin(int min, int max, int val) {
    GtkAdjustment *a = gtk_adjustment_new(val, min, max, 1, 10, 0);
    return gtk_spin_button_new(a, 1, 0);
}

/* section frame with title */
/* Section headings have theme-native symbolic icons and clean frame chrome. */
static GtkWidget *mk_section(const char *title) {
    GtkWidget *f = gtk_frame_new(NULL);
    GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_set_border_width(GTK_CONTAINER(vb), 4);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    const char *icon = section_symbol(title);
    if (has_symbol(icon)) {
        GtkWidget *img = symbol_image(icon);
        gtk_box_pack_start(GTK_BOX(head), img, FALSE, FALSE, 0);
    }
    GtkWidget *name = mk_label(title);
    gtk_style_context_add_class(gtk_widget_get_style_context(name),
                                "wup-section-title");
    gtk_box_pack_start(GTK_BOX(head), name, FALSE, FALSE, 0);
    gtk_frame_set_label_widget(GTK_FRAME(f), head);
    gtk_container_add(GTK_CONTAINER(f), vb);
    return vb;
}

static GtkWidget *frame_of(GtkWidget *vb) { return gtk_widget_get_parent(vb); }

/* ---------- source ---------- */

static void refresh_screens(ui_t *u) {
    screen_t buf[16];
    int n = list_screens(buf, 16);
    GtkComboBoxText *cb = GTK_COMBO_BOX_TEXT(u->screen_combo);
    gtk_combo_box_text_remove_all(cb);
    for (int i = 0; i < n; i++) {
        char label[160];
        snprintf(label, sizeof label, "%.63s — %dx%d @%d,%d%s", buf[i].name,
                 buf[i].w, buf[i].h, buf[i].x, buf[i].y,
                 buf[i].primary ? " (primary)" : "");
        gtk_combo_box_text_append(cb, buf[i].name, label);
    }
    /* restore saved selection */
    int found = -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(buf[i].name, u->s->source.output)) found = i;
    gtk_combo_box_set_active(GTK_COMBO_BOX(cb), found >= 0 ? found : 0);
}

static void refresh_windows(ui_t *u) {
    winfo_t buf[256];
    int n = list_windows(buf, 256);
    gtk_list_store_clear(u->win_store);
    for (int i = 0; i < n; i++) {
        char label[512];
        const char *t = buf[i].title[0] ? buf[i].title : "(untitled)";
        snprintf(label, sizeof label, "%.45s — %s (%dx%d)", t,
                 buf[i].wm_class[0] ? buf[i].wm_class : "?", buf[i].w, buf[i].h);
        GtkTreeIter it;
        gtk_list_store_append(u->win_store, &it);
        gtk_list_store_set(u->win_store, &it, 0, (guint64)buf[i].id, 1, label, -1);
    }
    /* restore saved window */
    GtkTreeModel *m = gtk_combo_box_get_model(GTK_COMBO_BOX(u->win_combo));
    GtkTreeIter it;
    gboolean valid = gtk_tree_model_get_iter_first(m, &it);
    while (valid) {
        guint64 id;
        gtk_tree_model_get(m, &it, 0, &id, -1);
        if ((unsigned long)id == u->s->source.window_id) {
            gtk_combo_box_set_active_iter(GTK_COMBO_BOX(u->win_combo), &it);
            return;
        }
        valid = gtk_tree_model_iter_next(m, &it);
    }
    if (gtk_tree_model_get_iter_first(m, &it))
        gtk_combo_box_set_active_iter(GTK_COMBO_BOX(u->win_combo), &it);
}

static void on_screen_changed(GtkComboBox *cb, ui_t *u) {
    const char *id = gtk_combo_box_get_active_id(cb);
    if (id) snprintf(u->s->source.output, sizeof u->s->source.output, "%s", id);
    commit_capture(u);
}

static void on_win_changed(GtkComboBox *cb, ui_t *u) {
    GtkTreeIter it;
    if (gtk_combo_box_get_active_iter(cb, &it)) {
        guint64 id;
        gtk_tree_model_get(GTK_TREE_MODEL(u->win_store), &it, 0, &id, -1);
        u->s->source.window_id = (unsigned long)id;
        commit_capture(u);
    }
}

static void on_refresh_windows(GtkButton *b, ui_t *u) {
    (void)b;
    refresh_windows(u);
}

/* WUP_V98_ALL_IN_ONE: click-to-pick a visible EWMH window. Xlib always runs
 * on an independent display connection owned by the background worker. */
typedef struct {
    ui_t *u;
    unsigned long window_id;
} window_pick_result_t;

static gboolean window_pick_done(gpointer userdata) {
    window_pick_result_t *res = userdata;
    ui_t *u = res->u;
    u->window_picking = FALSE;
    gtk_widget_set_sensitive(u->window_pick_button, TRUE);
    if (res->window_id) {
        /* Setting the saved ID *before* refreshing makes the combo select it.
         * EWMH client-list entries are the same ones offered to the picker. */
        u->s->source.window_id = res->window_id;
        g_signal_handlers_block_by_func(u->win_combo, G_CALLBACK(on_win_changed), u);
        refresh_windows(u);
        g_signal_handlers_unblock_by_func(u->win_combo, G_CALLBACK(on_win_changed), u);
        if (u->s->source_type != SRC_WINDOW)
            gtk_combo_box_set_active(GTK_COMBO_BOX(u->src_combo), SRC_WINDOW);
        else
            commit_capture(u);
    }
    gtk_widget_show(u->window);
    gtk_window_present(GTK_WINDOW(u->window));
    g_free(res);
    return G_SOURCE_REMOVE;
}

static gpointer window_pick_thread(gpointer userdata) {
    window_pick_result_t *res = userdata;
    res->window_id = wup_pick_window_x11();
    g_idle_add(window_pick_done, res);
    return NULL;
}

static gboolean window_pick_launch(gpointer userdata) {
    window_pick_result_t *res = userdata;
    GThread *thread = g_thread_new("wup-window-pick", window_pick_thread, res);
    g_thread_unref(thread);
    return G_SOURCE_REMOVE;
}

static void on_window_pick_clicked(GtkButton *button, ui_t *u) {
    (void)button;
    if (u->window_picking || u->region_picking) return;
    u->window_picking = TRUE;
    gtk_widget_set_sensitive(u->window_pick_button, FALSE);
    gtk_widget_hide(u->window);
    window_pick_result_t *res = g_new0(window_pick_result_t, 1);
    res->u = u;
    g_timeout_add(180, window_pick_launch, res);
}

/* WUP_V94_REGION_PICKER: wait for the click release, hide our own UI for a
 * clean desktop snapshot, then run a real X11 drag selector on a worker. */
typedef struct {
    ui_t *u;
    int x, y, w, h;
    gboolean ok;
} region_res_t;

static gboolean region_done_cb(gpointer p) {
    region_res_t *r = p;
    ui_t *u = r->u;
    u->region_picking = FALSE;
    if (r->ok) {
        u->s->source.x = r->x;
        u->s->source.y = r->y;
        u->s->source.w = r->w;
        u->s->source.h = r->h;
        char label[96];
        snprintf(label, sizeof label, "%d,%d  %dx%d", r->x, r->y, r->w, r->h);
        gtk_label_set_text(GTK_LABEL(u->region_lbl), label);
        /* Select automatically switches to Screen region on success. */
        if (u->s->source_type != SRC_REGION)
            gtk_combo_box_set_active(GTK_COMBO_BOX(u->src_combo), SRC_REGION);
        else
            commit_capture(u);
    }
    /* On Escape/right-click/errors, leave the old capture region untouched. */
    gtk_widget_set_sensitive(u->region_button, TRUE);
    gtk_widget_show(u->window);
    gtk_window_present(GTK_WINDOW(u->window));
    g_free(r);
    return G_SOURCE_REMOVE;
}

static void *region_thread(void *p) {
    region_res_t *r = p;
    r->ok = select_region(&r->x, &r->y, &r->w, &r->h) != 0;
    g_idle_add(region_done_cb, r);
    return NULL;
}

static gboolean region_start_cb(gpointer p) {
    region_res_t *r = p;
    GThread *thread = g_thread_new("wup-select-region", region_thread, r);
    g_thread_unref(thread);
    return G_SOURCE_REMOVE;
}

static void on_region_clicked(GtkButton *b, ui_t *u) {
    (void)b;
    if (u->region_picking) return;
    u->region_picking = TRUE;
    gtk_widget_set_sensitive(u->region_button, FALSE);
    gtk_widget_hide(u->window);
    /* Give the WM/compositor a frame to remove our window and GTK's grab. */
    region_res_t *r = g_new0(region_res_t, 1);
    r->u = u;
    g_timeout_add(180, region_start_cb, r);
}

/* WUP_V95_CLEAR_REGION: unset the saved rectangle and display a black
 * frame while keeping the GamePad stream/session active. The source combo
 * change already requests the capture restart and saves the settings. */
static void on_region_clear_clicked(GtkButton *b, ui_t *u) {
    (void)b;
    if (u->region_picking) return;
    u->s->source.x = 0;
    u->s->source.y = 0;
    u->s->source.w = 0;
    u->s->source.h = 0;
    gtk_label_set_text(GTK_LABEL(u->region_lbl), "");
    if (u->s->source_type != SRC_REGION)
        gtk_combo_box_set_active(GTK_COMBO_BOX(u->src_combo), SRC_REGION);
    else
        commit_capture(u);
}

static void on_src_type_changed(GtkComboBox *cb, ui_t *u) {
    u->s->source_type = gtk_combo_box_get_active(cb);
    gtk_widget_set_sensitive(u->scr_row, u->s->source_type == SRC_SCREEN);
    gtk_widget_set_sensitive(u->win_row, u->s->source_type == SRC_WINDOW);
    gtk_widget_set_sensitive(u->region_box, TRUE);
    commit_capture(u);
}

/* WUP_V98_ALL_IN_ONE: UI ordering is Letterbox,Crop,Stretch,
 * whereas the persisted enum is Stretch,Letterbox,Crop. */
static int aspect_ui_to_enum(int idx) {
    switch (idx) {
    case 0: return ASPECT_LETTERBOX;
    case 1: return ASPECT_CROP;
    case 2: return ASPECT_STRETCH;
    default: return ASPECT_LETTERBOX;
    }
}

static int aspect_enum_to_ui(int mode) {
    switch (mode) {
    case ASPECT_LETTERBOX: return 0;
    case ASPECT_CROP: return 1;
    case ASPECT_STRETCH: return 2;
    default: return 0;
    }
}

static void on_aspect_changed(GtkComboBox *cb, ui_t *u) {
    u->s->aspect = aspect_ui_to_enum(gtk_combo_box_get_active(cb));
    commit_capture(u);
}

static char *wup_wiiu_svg_path(const char *file);

/* WUP_V94_SOURCE_ALIGN: shared label-size group guarantees identical
 * control start X across all five rows (and adapts to translated text). */
static GtkWidget *wup_source_row(GtkWidget *section, GtkSizeGroup *labels,
                                 const char *label_text) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *label = mk_label(label_text);
    gtk_size_group_add_widget(labels, label);
    gtk_box_pack_start(GTK_BOX(row), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(section), row, FALSE, FALSE, 0);
    return row;
}

static GtkWidget *build_source_section(ui_t *u) {
    GtkWidget *sec = mk_section("Video Source");
    GtkSizeGroup *labels = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);

    GtkWidget *stream_row = wup_source_row(sec, labels, "Stream:");
    u->src_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->src_combo), "Full screen");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->src_combo), "Window (application)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->src_combo), "Screen region");
    gtk_combo_box_set_active(GTK_COMBO_BOX(u->src_combo), u->s->source_type);
    gtk_widget_set_size_request(u->src_combo, 190, -1);
    gtk_box_pack_start(GTK_BOX(stream_row), u->src_combo, FALSE, FALSE, 0);
    g_signal_connect(u->src_combo, "changed", G_CALLBACK(on_src_type_changed), u);

    /* Keep the already-shipped Wii U TV SVG + its translated help text. */
    char *tv_path = wup_wiiu_svg_path("btn_tv.svg");
    GdkPixbuf *tv_pixbuf = tv_path ?
        gdk_pixbuf_new_from_file_at_scale(tv_path, 22, 22, TRUE, NULL) : NULL;
    g_free(tv_path);
    GtkWidget *tv_image = tv_pixbuf ?
        gtk_image_new_from_pixbuf(tv_pixbuf) : mk_label("TV");
    if (tv_pixbuf) g_object_unref(tv_pixbuf);
    GtkWidget *press_label = mk_label("Press");
    gtk_box_pack_start(GTK_BOX(stream_row), press_label, FALSE, FALSE, 0);
    gtk_widget_set_size_request(tv_image, 22, 22);
    gtk_box_pack_start(GTK_BOX(stream_row), tv_image, FALSE, FALSE, 0);
    GtkWidget *tv_hint = mk_label("to cycle between screens");
    gtk_label_set_ellipsize(GTK_LABEL(tv_hint), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(tv_hint), 35);
    gtk_widget_set_tooltip_text(tv_hint, "to cycle between screens");
    gtk_box_pack_start(GTK_BOX(stream_row), tv_hint, TRUE, TRUE, 0);

    u->scr_row = wup_source_row(sec, labels, "Monitor:");
    u->screen_combo = gtk_combo_box_text_new();
    gtk_widget_set_size_request(u->screen_combo, 288, -1);
    refresh_screens(u);
    g_signal_connect(u->screen_combo, "changed", G_CALLBACK(on_screen_changed), u);
    gtk_box_pack_start(GTK_BOX(u->scr_row), u->screen_combo, FALSE, FALSE, 0);

    u->win_row = wup_source_row(sec, labels, "Window:");
    u->win_store = gtk_list_store_new(2, G_TYPE_UINT64, G_TYPE_STRING);
    u->win_combo = gtk_combo_box_new_with_model(GTK_TREE_MODEL(u->win_store));
    GtkCellRenderer *cr = gtk_cell_renderer_text_new();
    gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(u->win_combo), cr, TRUE);
    gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(u->win_combo), cr, "text", 1);
    gtk_widget_set_size_request(u->win_combo, 288, -1);
    refresh_windows(u);
    g_signal_connect(u->win_combo, "changed", G_CALLBACK(on_win_changed), u);
    gtk_box_pack_start(GTK_BOX(u->win_row), u->win_combo, FALSE, FALSE, 0);
    GtkWidget *refresh = symbol_button("view-refresh-symbolic", "R", "Refresh window list");
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_refresh_windows), u);
    gtk_box_pack_start(GTK_BOX(u->win_row), refresh, FALSE, FALSE, 0);
    GtkWidget *wpick = symbol_button("input-mouse-symbolic", "Pick", "Pick a desktop window with one click (Esc cancels)");
    u->window_pick_button = wpick;
    g_signal_connect(wpick, "clicked", G_CALLBACK(on_window_pick_clicked), u);
    gtk_box_pack_start(GTK_BOX(u->win_row), wpick, FALSE, FALSE, 0);

    u->region_box = wup_source_row(sec, labels, "Region:");
    GtkWidget *select = gtk_button_new_with_label("Select...");
    u->region_button = select;
    button_symbol(select, "edit-select-all-symbolic");
    gtk_widget_set_tooltip_text(select, "Draw a capture rectangle on the desktop (Esc cancels)");
    g_signal_connect(select, "clicked", G_CALLBACK(on_region_clicked), u);
    gtk_box_pack_start(GTK_BOX(u->region_box), select, FALSE, FALSE, 0);
    GtkWidget *clear = gtk_button_new_with_label("Clear selection");
    button_symbol(clear, "edit-clear-symbolic");
    gtk_widget_set_tooltip_text(clear,
        "Clear the selected region and show black while streaming");
    g_signal_connect(clear, "clicked", G_CALLBACK(on_region_clear_clicked), u);
    gtk_box_pack_start(GTK_BOX(u->region_box), clear, FALSE, FALSE, 0);
    u->region_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(u->region_lbl), 0);
    if (u->s->source.w > 0 && u->s->source.h > 0) {
        char dimensions[96];
        snprintf(dimensions, sizeof dimensions, "%d,%d  %dx%d",
                 u->s->source.x, u->s->source.y,
                 u->s->source.w, u->s->source.h);
        gtk_label_set_text(GTK_LABEL(u->region_lbl), dimensions);
    }
    gtk_box_pack_start(GTK_BOX(u->region_box), u->region_lbl, FALSE, FALSE, 0);

    GtkWidget *fit_row = wup_source_row(sec, labels, "854x480 fit:");
    GtkWidget *aspect = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(aspect), "Letterbox (black bars)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(aspect), "Crop (fill)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(aspect), "Stretch (distort)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(aspect), aspect_enum_to_ui(u->s->aspect));
    gtk_widget_set_size_request(aspect, 288, -1);
    g_signal_connect(aspect, "changed", G_CALLBACK(on_aspect_changed), u);
    gtk_box_pack_start(GTK_BOX(fit_row), aspect, FALSE, FALSE, 0);

    /* Widgets keep a reference through their GtkSizeGroup membership. */
    g_object_unref(labels);
    gtk_widget_set_sensitive(u->scr_row, u->s->source_type == SRC_SCREEN);
    gtk_widget_set_sensitive(u->win_row, u->s->source_type == SRC_WINDOW);
    gtk_widget_set_sensitive(u->region_box, TRUE);
    return frame_of(sec);
}

/* ---------- quality ---------- */

static void refresh_presets(ui_t *u) {
    GtkComboBoxText *cb = GTK_COMBO_BOX_TEXT(u->preset_combo);
    gtk_combo_box_text_remove_all(cb);
    for (int i = 0; i < u->s->npresets; i++)
        gtk_combo_box_text_append_text(cb, u->s->presets[i].name);
    for (int i = 0; i < u->s->npresets; i++)
        if (!strcmp(u->s->presets[i].name, u->s->preset_name))
            gtk_combo_box_set_active(GTK_COMBO_BOX(cb), i);
}

static void on_preset_changed(GtkComboBox *cb, ui_t *u) {
    char *name = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(cb));
    if (!name) return;
    snprintf(u->s->preset_name, sizeof u->s->preset_name, "%s", name);
    for (int i = 0; i < u->s->npresets; i++)
        if (!strcmp(u->s->presets[i].name, name)) {
            u->s->crf = u->s->presets[i].crf;
            u->s->kbps = u->s->presets[i].kbps;
            u->s->gop = 0; /* GamePad decoder: no periodic GOP */
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(u->crf_spin), u->s->crf);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(u->kbps_spin), u->s->kbps);
            break;
        }
    g_free(name);
    commit_reconnect(u);
}

static void on_quality_spin(GtkSpinButton *sp, ui_t *u) {
    (void)sp;
    u->s->crf = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->crf_spin));
    u->s->kbps = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->kbps_spin));
    u->s->gop = 0;
    u->s->custom_quality = 1;
    commit_reconnect(u);
}

static void on_capture_backend_changed(GtkComboBox *cb, ui_t *u) {
    int mode = gtk_combo_box_get_active(cb);
    if (mode < 0 || mode > 3 || mode == u->s->capture_backend) return;
    if (mode >= 2 && !kms_permissions_ensure(GTK_WINDOW(u->window),u->i18n)) {
        g_signal_handlers_block_by_func(cb,G_CALLBACK(on_capture_backend_changed),u);
        gtk_combo_box_set_active(cb,u->s->capture_backend);
        g_signal_handlers_unblock_by_func(cb,G_CALLBACK(on_capture_backend_changed),u);
        return;
    }
    u->s->capture_backend = mode;
    commit_capture(u);
}

static void on_lowlat_toggled(GtkToggleButton *tb, ui_t *u) {
    u->s->low_latency = gtk_toggle_button_get_active(tb);
    commit_reconnect(u);
}

static void on_save_preset(GtkButton *b, ui_t *u) {
    (void)b;
    if (u->s->npresets >= 8) return;
    quality_preset_t *p = &u->s->presets[u->s->npresets++];
    snprintf(p->name, sizeof p->name, "Custom %d", u->s->npresets);
    p->crf = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->crf_spin));
    p->kbps = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->kbps_spin));
    p->gop = 0;
    refresh_presets(u);
    commit_live(u);
}

static void on_kms_maintenance(GtkButton *b, ui_t *u) {
    (void)b;
    if (u->s->capture_backend >= 2) {
        GtkWidget *d=gtk_message_dialog_new(GTK_WINDOW(u->window),GTK_DIALOG_MODAL,GTK_MESSAGE_INFO,GTK_BUTTONS_CLOSE,"%s",wup_i18n_lookup(u->i18n,"Select an XCB backend and stop streaming before KMS maintenance."));
        gtk_style_context_add_class(gtk_widget_get_style_context(d), "wup-settings");
        gtk_widget_set_name(d, "wup-settings");
        gtk_window_set_decorated(GTK_WINDOW(d), FALSE);
        gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER_ON_PARENT);
        gtk_window_set_resizable(GTK_WINDOW(d), FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(d), "wup-kms-dialog");
        gtk_style_context_add_class(gtk_widget_get_style_context(d), "wup-settings");
        gtk_dialog_run(GTK_DIALOG(d)); gtk_widget_destroy(d); return;
    }
    kms_permissions_manage(GTK_WINDOW(u->window),u->i18n);
}
static GtkWidget *build_quality_section(ui_t *u) {
    GtkWidget *sec = mk_section("Quality");
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_box_pack_start(GTK_BOX(sec), grid, FALSE, FALSE, 0);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 6);

    /* Two rows instead of four. Preserve original callbacks and controls. */
    u->preset_combo = gtk_combo_box_text_new();
    refresh_presets(u);
    g_signal_connect(u->preset_combo, "changed", G_CALLBACK(on_preset_changed), u);
    gtk_grid_attach(GTK_GRID(grid), mk_label("Preset:"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), u->preset_combo, 1, 0, 1, 1);

    u->crf_spin = mk_spin(0, 51, u->s->crf);
    gtk_widget_set_tooltip_text(u->crf_spin, "Lower CRF improves image quality");
    g_signal_connect(u->crf_spin, "value-changed", G_CALLBACK(on_quality_spin), u);
    gtk_grid_attach(GTK_GRID(grid), mk_label("CRF:"), 2, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), u->crf_spin, 3, 0, 1, 1);

    u->kbps_spin = mk_spin(0, 50000, u->s->kbps);
    gtk_widget_set_tooltip_text(u->kbps_spin, "Maximum bitrate in kbps; 0 = automatic");
    g_signal_connect(u->kbps_spin, "value-changed", G_CALLBACK(on_quality_spin), u);
    gtk_grid_attach(GTK_GRID(grid), mk_label("Bitrate:"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), u->kbps_spin, 1, 1, 1, 1);

    GtkWidget *backend = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(backend), "XCB MIT-SHM");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(backend), "XCB GetImage");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(backend), "DRM/KMS CPU");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(backend), "DRM/KMS EGL");
    gtk_combo_box_set_active(GTK_COMBO_BOX(backend), u->s->capture_backend);
    gtk_widget_set_tooltip_text(backend, "Select the capture backend. DRM/KMS requires additional permissions; EGL scales on the GPU. No automatic fallback.");
    g_signal_connect(backend, "changed", G_CALLBACK(on_capture_backend_changed), u);
    gtk_grid_attach(GTK_GRID(grid), mk_label("Capture:"), 2, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), backend, 3, 1, 1, 1);

    /* GOP intentionally hidden: GamePad requires automatic IDRs (0). */

    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(sec), line, FALSE, FALSE, 0);
    u->lowlat_chk = wup_compact_check("Low latency");
    gtk_widget_set_tooltip_text(u->lowlat_chk,
        "x264 zerolatency: no lookahead, no B-frames");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->lowlat_chk), u->s->low_latency);
    g_signal_connect(u->lowlat_chk, "toggled", G_CALLBACK(on_lowlat_toggled), u);
    gtk_grid_attach(GTK_GRID(grid), u->lowlat_chk, 0, 2, 2, 1);

    GtkWidget *sbtn = gtk_button_new_with_label("Save preset");
    gtk_widget_set_tooltip_text(sbtn, "Save quality settings as a named preset");
    button_symbol(sbtn, "document-save-symbolic");
    g_signal_connect(sbtn, "clicked", G_CALLBACK(on_save_preset), u);
    gtk_grid_attach(GTK_GRID(grid), sbtn, 3, 2, 1, 1);
    GtkWidget *kmsbtn=gtk_button_new_with_label("KMS helper");
    gtk_widget_set_tooltip_text(kmsbtn,"Install, update or remove the privileged KMS helper");
    g_signal_connect(kmsbtn,"clicked",G_CALLBACK(on_kms_maintenance),u);
    gtk_grid_attach(GTK_GRID(grid), kmsbtn, 2, 2, 1, 1);
    return frame_of(sec);
}

/* ---------- inputs ---------- */

static void on_input_spin(GtkSpinButton *sp, ui_t *u) {
    (void)sp;
    u->s->input.deadzone = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->dz_spin));
    u->s->input.sensitivity = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->sens_spin));
    u->s->input.gyro_sens = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(u->gyro_sens_spin));
    commit_live(u);
}

static void on_input_toggled(GtkToggleButton *tb, ui_t *u) {
    (void)tb;
    u->s->input.invert_y = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->invert_chk));
    u->s->input.touch_as_mouse = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->touch_chk));
    u->s->input.right_stick_mouse = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->rstick_chk));
    commit_live(u);
}

static void on_camera_toggled(GtkToggleButton *tb, ui_t *u) {
    (void)tb;
    u->s->camera_announce = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->camera_announce_chk));
    u->s->camera_preview = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->camera_preview_chk));
    if (!u->s->camera_preview) pad_viz_camera(u->viz_area, NULL);
    commit_live(u);
}

static void on_pad_brightness_changed(GtkRange *range, ui_t *u) {
    u->s->pad_brightness = (int)gtk_range_get_value(range);
    ++u->s->pad_brightness_revision;
    u->brightness_feedback_after = g_get_monotonic_time() + G_USEC_PER_SEC;
    commit_live(u);
}

static void on_mode_changed(GtkComboBox *cb, ui_t *u) {
    u->s->input.mode = gtk_combo_box_get_active(cb);
    gtk_widget_set_sensitive(u->rstick_chk, u->s->input.mode == INMODE_KBMOUSE);
    commit_reconnect(u);
}

static void on_gyro_changed(GtkComboBox *cb, ui_t *u) {
    u->s->input.gyro_mode = gtk_combo_box_get_active(cb);
    commit_live(u);
}


static void on_key_edited(GtkEntry *e, ui_t *u);
static void on_stick_key_edited(GtkEntry *e, ui_t *u);

/* push settings.input.keys/stick_keys back into the entry widgets
   (used when a command preset is applied) */
static void refresh_key_entries(ui_t *u) {
    for (int i = 0; i < 17; i++) {
        if (!u->key_entries[i]) continue;
        g_signal_handlers_block_by_func(u->key_entries[i], G_CALLBACK(on_key_edited), u);
        gtk_entry_set_text(GTK_ENTRY(u->key_entries[i]), u->s->input.keys[i]);
        g_signal_handlers_unblock_by_func(u->key_entries[i], G_CALLBACK(on_key_edited), u);
    }
    for (int i = 0; i < 8; i++) {
        if (!u->stick_entries[i]) continue;
        g_signal_handlers_block_by_func(u->stick_entries[i], G_CALLBACK(on_stick_key_edited), u);
        gtk_entry_set_text(GTK_ENTRY(u->stick_entries[i]), u->s->input.stick_keys[i]);
        g_signal_handlers_unblock_by_func(u->stick_entries[i], G_CALLBACK(on_stick_key_edited), u);
    }
}

static void refresh_cmd_presets(ui_t *u) {
    GtkComboBoxText *cb = GTK_COMBO_BOX_TEXT(u->cmd_combo);
    gtk_combo_box_text_remove_all(cb);
    gtk_combo_box_text_append_text(cb, "(custom)");
    for (int i = 0; i < u->s->input.ncmd; i++)
        gtk_combo_box_text_append_text(cb, u->s->input.cmd_presets[i].name);
    int act = 0;
    for (int i = 0; i < u->s->input.ncmd; i++)
        if (!strcmp(u->s->input.cmd_presets[i].name, u->s->input.cmd_preset))
            act = i + 1;
    gtk_combo_box_set_active(GTK_COMBO_BOX(cb), act);
}

static void on_cmd_preset_changed(GtkComboBox *cb, ui_t *u) {
    int idx = gtk_combo_box_get_active(cb);
    if (idx <= 0 || idx - 1 >= u->s->input.ncmd) {
        u->s->input.cmd_preset[0] = 0;
        schedule_save(u);
        return;
    }
    cmd_preset_t *cp = &u->s->input.cmd_presets[idx - 1];
    snprintf(u->s->input.cmd_preset, sizeof u->s->input.cmd_preset, "%s", cp->name);
    memcpy(u->s->input.keys, cp->keys, sizeof u->s->input.keys);
    memcpy(u->s->input.stick_keys, cp->stick_keys, sizeof u->s->input.stick_keys);
    refresh_key_entries(u);
    server_apply_input_keys(u->srv);
    schedule_save(u);
}

static void on_cmd_save(GtkButton *b, ui_t *u) {
    (void)b;
    GtkWidget *dlg = gtk_dialog_new_with_buttons(wup_i18n_lookup(u->i18n,"Save command preset"),
        GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(u->cmd_combo))),
        GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL,
        "_Save", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget *lbl = gtk_label_new("Preset name (per-app keymap):");
    GtkWidget *ent = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(ent),
        u->s->input.cmd_preset[0] ? u->s->input.cmd_preset : "Preset");
    gtk_box_pack_start(GTK_BOX(content), lbl, FALSE, FALSE, 6);
    gtk_box_pack_start(GTK_BOX(content), ent, FALSE, FALSE, 6);
    gtk_widget_show_all(dlg);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        const char *name = gtk_entry_get_text(GTK_ENTRY(ent));
        if (name && name[0]) {
            /* replace same-name or append */
            int slot = -1;
            for (int i = 0; i < u->s->input.ncmd; i++)
                if (!strcmp(u->s->input.cmd_presets[i].name, name)) slot = i;
            if (slot < 0) {
                if (u->s->input.ncmd < 8) slot = u->s->input.ncmd++;
            }
            if (slot >= 0) {
                cmd_preset_t *cp = &u->s->input.cmd_presets[slot];
                snprintf(cp->name, sizeof cp->name, "%s", name);
                memcpy(cp->keys, u->s->input.keys, sizeof cp->keys);
                memcpy(cp->stick_keys, u->s->input.stick_keys, sizeof cp->stick_keys);
                snprintf(u->s->input.cmd_preset, sizeof u->s->input.cmd_preset, "%s", name);
                refresh_cmd_presets(u);
                settings_save(u->s);
            }
        }
    }
    gtk_widget_destroy(dlg);
}

static void on_cmd_delete(GtkButton *b, ui_t *u) {
    (void)b;
    int idx = gtk_combo_box_get_active(GTK_COMBO_BOX(u->cmd_combo));
    if (idx <= 0 || idx - 1 >= u->s->input.ncmd) return;
    memmove(&u->s->input.cmd_presets[idx - 1], &u->s->input.cmd_presets[idx],
            (u->s->input.ncmd - idx) * sizeof(cmd_preset_t));
    u->s->input.ncmd--;
    u->s->input.cmd_preset[0] = 0;
    refresh_cmd_presets(u);
    settings_save(u->s);
}

/* WUP_V8_UI_POLISH: this dialog uses the same theme as the main window,
 * has no native GTK titlebar and is movable but deliberately not resizable. */
static gboolean wup_help_drag(GtkWidget *widget, GdkEventButton *event,
                              gpointer dialog) {
    (void)widget;
    if (event->button == GDK_BUTTON_PRIMARY && event->type == GDK_BUTTON_PRESS) {
        gtk_window_begin_move_drag(GTK_WINDOW(dialog), event->button,
                                   (gint)event->x_root, (gint)event->y_root,
                                   event->time);
        return TRUE;
    }
    return FALSE;
}

static void wup_help_close(GtkButton *button, gpointer dialog) {
    (void)button;
    gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CLOSE);
}

static gboolean wup_help_key(GtkWidget *widget, GdkEventKey *event,
                             gpointer unused) {
    (void)unused;
    if (event->keyval == GDK_KEY_Escape) {
        gtk_dialog_response(GTK_DIALOG(widget), GTK_RESPONSE_CLOSE);
        return TRUE;
    }
    return FALSE;
}

/* WUP_V9_STICK_HELP: structured, fully localized help.
 * The code/syntax column is deliberately not translated: these are the exact
 * X11 keysym tokens accepted by the mapper. Descriptions use JSON languages. */
static GtkWidget *wup_help_group(GtkWidget *parent, const char *heading) {
    GtkWidget *title = gtk_label_new(heading);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_widget_set_margin_top(title, 7);
    gtk_widget_set_margin_bottom(title, 3);
    gtk_style_context_add_class(gtk_widget_get_style_context(title),
                                "wup-help-heading");
    gtk_box_pack_start(GTK_BOX(parent), title, FALSE, FALSE, 0);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_box_pack_start(GTK_BOX(parent), grid, FALSE, FALSE, 0);
    return grid;
}

static void wup_help_item(GtkWidget *grid, int row, const char *keys,
                          const char *description) {
    GtkWidget *syntax = gtk_label_new(keys);
    gtk_label_set_xalign(GTK_LABEL(syntax), 0);
    gtk_label_set_line_wrap(GTK_LABEL(syntax), TRUE);
    gtk_label_set_selectable(GTK_LABEL(syntax), TRUE);
    gtk_widget_set_halign(syntax, GTK_ALIGN_START);
    gtk_widget_set_valign(syntax, GTK_ALIGN_START);
    gtk_widget_set_size_request(syntax, 206, -1);
    gtk_style_context_add_class(gtk_widget_get_style_context(syntax),
                                "wup-help-key");
    gtk_grid_attach(GTK_GRID(grid), syntax, 0, row, 1, 1);

    GtkWidget *detail = gtk_label_new(description);
    gtk_label_set_xalign(GTK_LABEL(detail), 0);
    gtk_label_set_line_wrap(GTK_LABEL(detail), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(detail), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(detail), TRUE);
    gtk_widget_set_hexpand(detail, TRUE);
    gtk_widget_set_valign(detail, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), detail, 1, row, 1, 1);
}

static void on_key_help(GtkButton *b, ui_t *u) {
    (void)b;
    /* No native action buttons: our custom title bar handles Close. */
    GtkWidget *dlg = gtk_dialog_new();
    gtk_window_set_title(GTK_WINDOW(dlg),
                         wup_i18n_lookup(u->i18n, "Key mapping help"));
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(u->window));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_decorated(GTK_WINDOW(dlg), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(dlg), FALSE);
    gtk_window_set_position(GTK_WINDOW(dlg), GTK_WIN_POS_CENTER_ON_PARENT);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 540, 475);
    gtk_style_context_add_class(gtk_widget_get_style_context(dlg), "wup-settings");
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_style_context_add_class(gtk_widget_get_style_context(content), "wup-help");
    gtk_container_set_border_width(GTK_CONTAINER(content), 9);
    gtk_box_set_spacing(GTK_BOX(content), 7);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(content), bar, FALSE, FALSE, 0);
    GtkWidget *drag = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(drag), FALSE);
    gtk_widget_add_events(drag, GDK_BUTTON_PRESS_MASK);
    gtk_widget_set_hexpand(drag, TRUE);
    GtkWidget *title = gtk_label_new(wup_i18n_lookup(u->i18n, "Key mapping help"));
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "wup-section-title");
    gtk_container_add(GTK_CONTAINER(drag), title);
    gtk_box_pack_start(GTK_BOX(bar), drag, TRUE, TRUE, 0);
    g_signal_connect(drag, "button-press-event", G_CALLBACK(wup_help_drag), dlg);

    GtkWidget *close = gtk_button_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(close), "wup-window-action");
    gtk_style_context_add_class(gtk_widget_get_style_context(close), "wup-window-close");
    gtk_widget_set_tooltip_text(close, wup_i18n_lookup(u->i18n, "_Close"));
    gtk_widget_set_size_request(close, 26, 23);
    if (gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), "window-close-symbolic"))
        gtk_container_add(GTK_CONTAINER(close), gtk_image_new_from_icon_name(
            "window-close-symbolic", GTK_ICON_SIZE_MENU));
    else gtk_container_add(GTK_CONTAINER(close), gtk_label_new("×"));
    gtk_box_pack_end(GTK_BOX(bar), close, FALSE, FALSE, 0);
    g_signal_connect(close, "clicked", G_CALLBACK(wup_help_close), dlg);
    g_signal_connect(dlg, "key-press-event", G_CALLBACK(wup_help_key), NULL);

    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(sw, 505, 398);
    gtk_widget_set_vexpand(sw, TRUE);
    GtkWidget *sections = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_set_border_width(GTK_CONTAINER(sections), 10);
    gtk_container_add(GTK_CONTAINER(sw), sections);
    gtk_box_pack_start(GTK_BOX(content), sw, TRUE, TRUE, 0);

    GtkWidget *keys = wup_help_group(sections, wup_i18n_lookup(u->i18n, "Supported keys"));
    wup_help_item(keys, 0, "a ... z", wup_i18n_lookup(u->i18n, "Letters (case-insensitive)"));
    wup_help_item(keys, 1, "F1 ... F12", wup_i18n_lookup(u->i18n, "Function keys"));
    wup_help_item(keys, 2, "Left / Right / Up / Down", wup_i18n_lookup(u->i18n, "Arrow keys"));
    wup_help_item(keys, 3, "Return / Escape / space / Tab", wup_i18n_lookup(u->i18n, "Common command keys"));
    wup_help_item(keys, 4, "BackSpace / Delete / Insert", wup_i18n_lookup(u->i18n, "Editing keys"));
    wup_help_item(keys, 5, "Home / End / Page_Up / Page_Down", wup_i18n_lookup(u->i18n, "Page navigation keys"));
    wup_help_item(keys, 6, "minus / plus / slash / comma ...", wup_i18n_lookup(u->i18n, "Punctuation and symbols"));

    GtkWidget *combos = wup_help_group(sections, wup_i18n_lookup(u->i18n, "Key combinations"));
    wup_help_item(combos, 0, "Ctrl+A", wup_i18n_lookup(u->i18n, "Hold Ctrl while pressing A."));
    wup_help_item(combos, 1, "Alt+Ctrl+G", wup_i18n_lookup(u->i18n, "Hold Alt and Ctrl while pressing G."));
    wup_help_item(combos, 2, "Shift+F5", wup_i18n_lookup(u->i18n, "Hold Shift while pressing F5."));
    wup_help_item(combos, 3, "Super+Return", wup_i18n_lookup(u->i18n, "Hold Super (Windows key) while pressing Return."));
    wup_help_item(combos, 4, "Ctrl · Alt · Shift · Super", wup_i18n_lookup(u->i18n, "Accepted: Ctrl/Control, Alt, Shift, Super/Win/Meta."));

    GtkWidget *presets = wup_help_group(sections, wup_i18n_lookup(u->i18n, "Mappings and presets"));
    wup_help_item(presets, 0, "—", wup_i18n_lookup(u->i18n, "Empty field means unassigned."));
    wup_help_item(presets, 1, "Preset", wup_i18n_lookup(u->i18n, "Save button and stick direction mappings per application."));
    wup_help_item(presets, 2, "settings.json", wup_i18n_lookup(u->i18n, "Stored in settings.json."));

    /* GTK3 GtkDialog exposes the action area as a buildable internal child.
     * Keep it hidden without calling deprecated gtk_dialog_get_action_area(). */
    GObject *action_area = gtk_buildable_get_internal_child(
        GTK_BUILDABLE(dlg), NULL, "action_area");
    if (GTK_IS_WIDGET(action_area)) {
        gtk_widget_set_no_show_all(GTK_WIDGET(action_area), TRUE);
        gtk_widget_hide(GTK_WIDGET(action_area));
    }
    gtk_widget_show_all(dlg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

/* WUP_V8_UI_POLISH: vector Wii U button glyphs, rather than Xbox PNG art.
 * Lookup order: build tree / working tree / XDG data installation paths.
 * A text fallback keeps the UI usable even without an SVG loader. */
static const char *btn_icon_files[18] = {
    "btn_a.svg", "btn_b.svg", "btn_x.svg", "btn_y.svg",
    "btn_left.svg", "btn_right.svg", "btn_up.svg", "btn_down.svg",
    "btn_zl.svg", "btn_zr.svg", "btn_l.svg", "btn_r.svg",
    "btn_plus.svg", "btn_minus.svg", "btn_home.svg",
    "btn_l3.svg", "btn_r3.svg", "btn_tv.svg"
};

static char *wup_wiiu_svg_path(const char *file) {
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    char *bindir = exe ? g_path_get_dirname(exe) : NULL;
    /* WUP_V911_APPIMAGE_ASSETS: bundled Wii U control icons. */
    char *bundled = bindir ? g_build_filename(bindir, "..", "share", "wupstreamd", "icons", "wiiu", file, NULL) : NULL;
    const char *app_root = g_getenv("APPDIR");
    char *app_icon = app_root ? g_build_filename(app_root, "usr", "share", "wupstreamd", "icons", "wiiu", file, NULL) : NULL;
    char *dev = bindir ? g_build_filename(bindir, "..", "data", "icons", "wiiu", file, NULL) : NULL;
    char *cwd = g_build_filename("data", "icons", "wiiu", file, NULL);
    char *user = g_build_filename(g_get_user_data_dir(), "wupstreamd", "icons", "wiiu", file, NULL);
    char *local = g_build_filename("/usr/local/share/wupstreamd/icons/wiiu", file, NULL);
    char *system = g_build_filename("/usr/share/wupstreamd/icons/wiiu", file, NULL);
    const char *paths[] = {dev, cwd, user, bundled, app_icon, local, system, NULL};
    char *found = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(paths) - 1; i++) {
        if (paths[i] && g_file_test(paths[i], G_FILE_TEST_IS_REGULAR)) {
            found = g_strdup(paths[i]);
            break;
        }
    }
    g_free(dev); g_free(cwd); g_free(user); g_free(bundled); g_free(app_icon); g_free(local); g_free(system);
    g_free(bindir); g_free(exe);
    return found;
}

static GtkWidget *btn_icon_widget(int idx) {
    if (idx < 0 || idx >= 18) return gtk_label_new("?");
    char *path = wup_wiiu_svg_path(btn_icon_files[idx]);
    GdkPixbuf *pixbuf = path ? gdk_pixbuf_new_from_file_at_scale(path, 23, 23, TRUE, NULL) : NULL;
    g_free(path);
    GtkWidget *icon = NULL;
    if (pixbuf) {
        icon = gtk_image_new_from_pixbuf(pixbuf);
        g_object_unref(pixbuf);
    } else {
        icon = gtk_label_new(wbtn_names[idx]);
    }
    GtkWidget *cell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(cell, 26, 23);
    gtk_widget_set_halign(cell, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(cell, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(cell), icon, TRUE, TRUE, 0);
    gtk_widget_set_tooltip_text(cell, wbtn_names[idx]);
    return cell;
}

static const char *stick_dir_names[8] = {
    "L\u2190", "L\u2192", "L\u2191", "L\u2193", "R\u2190", "R\u2192", "R\u2191", "R\u2193"
};

/* WUP_V9_STICK_HELP: eight Wii U stick direction SVGs, one per mapping.
 * Use the existing V8 vector-asset lookup and a readable text fallback. */
static GtkWidget *wup_stick_icon_widget(int index) {
    static const char *files[8] = {
        "stick_l_left.svg", "stick_l_right.svg",
        "stick_l_up.svg", "stick_l_down.svg",
        "stick_r_left.svg", "stick_r_right.svg",
        "stick_r_up.svg", "stick_r_down.svg"
    };
    if (index < 0 || index >= 8) return gtk_label_new("?");
    char *path = wup_wiiu_svg_path(files[index]);
    GdkPixbuf *pixbuf = path ?
        gdk_pixbuf_new_from_file_at_scale(path, 31, 22, TRUE, NULL) : NULL;
    g_free(path);
    GtkWidget *image = pixbuf ? gtk_image_new_from_pixbuf(pixbuf)
                              : gtk_label_new(stick_dir_names[index]);
    if (pixbuf) g_object_unref(pixbuf);
    GtkWidget *cell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(cell, 34, 23);
    gtk_widget_set_halign(cell, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(cell, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(cell), image, TRUE, TRUE, 0);
    gtk_widget_set_tooltip_text(cell, stick_dir_names[index]);
    return cell;
}



static void on_stick_key_edited(GtkEntry *e, ui_t *u) {
    for (int i = 0; i < 8; i++)
        if (u->stick_entries[i] == GTK_WIDGET(e)) {
            snprintf(u->s->input.stick_keys[i], 32, "%s", gtk_entry_get_text(e));
            server_apply_input_keys(u->srv);
            schedule_save(u);
            return;
        }
}

static void on_calib_clicked(GtkButton *b, ui_t *u) {
    (void)b;
    server_calib_gyro(u->srv);
}

static void on_key_edited(GtkEntry *e, ui_t *u) {
    for (int i = 0; i < 17; i++)   /* TV (17) is not user-mappable */
        if (u->key_entries[i] == GTK_WIDGET(e)) {
            snprintf(u->s->input.keys[i], 32, "%s", gtk_entry_get_text(e));
            server_apply_input_keys(u->srv);
            schedule_save(u);
            return;
        }
}

static GtkWidget *build_input_section(ui_t *u) {
    GtkWidget *sec = mk_section("Inputs");

    GtkWidget *mrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(mrow), mk_label("Mode:"), FALSE, FALSE, 0);
    u->mode_combo = gtk_combo_box_text_new();
    gtk_widget_set_hexpand(u->mode_combo, FALSE);
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->mode_combo), "Virtual gamepad (evdev)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->mode_combo), "Keyboard + mouse (X11)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(u->mode_combo), u->s->input.mode);
    g_signal_connect(u->mode_combo, "changed", G_CALLBACK(on_mode_changed), u);
    gtk_box_pack_start(GTK_BOX(mrow), u->mode_combo, FALSE, FALSE, 0);
    /* Compact brightness control at the start of the right half. */
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    GtkWidget *mode_line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    gtk_box_set_homogeneous(GTK_BOX(mode_line), TRUE);
    gtk_box_pack_start(GTK_BOX(left), mrow, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(right), mk_label("Brightness:"), FALSE, FALSE, 0);
    GtkWidget *brightness = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 6, 1);
    u->brightness_scale = brightness;
    gtk_style_context_add_class(gtk_widget_get_style_context(brightness), "wup-brightness");
    gtk_scale_set_digits(GTK_SCALE(brightness), 0);
    gtk_scale_set_value_pos(GTK_SCALE(brightness), GTK_POS_RIGHT);
    gtk_widget_set_size_request(brightness, 115, -1);
    gtk_range_set_value(GTK_RANGE(brightness), u->s->pad_brightness >= 1 ? u->s->pad_brightness : 3);
    gtk_widget_set_tooltip_text(brightness, "GamePad screen brightness (1-6)");
    g_signal_connect(brightness, "value-changed", G_CALLBACK(on_pad_brightness_changed), u);
    gtk_box_pack_start(GTK_BOX(right), brightness, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(mode_line), left, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(mode_line), right, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(sec), mode_line, FALSE, FALSE, 0);

    /* Two columns: pad + sensors, keyboard mappings */
    GtkWidget *cols = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    u->input_cols = cols;
    gtk_box_pack_start(GTK_BOX(sec), cols, FALSE, FALSE, 0);

    /* gamepad column */
    GtkWidget *gp = mk_section("Gamepad (evdev)");
    gtk_box_pack_start(GTK_BOX(cols), frame_of(gp), TRUE, TRUE, 0);
    {
        GtkWidget *padopts = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_pack_start(GTK_BOX(gp), padopts, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(padopts), mk_label("Deadzone:"), FALSE, FALSE, 0);
        u->dz_spin = mk_spin(0, 500, u->s->input.deadzone);
        g_signal_connect(u->dz_spin, "value-changed", G_CALLBACK(on_input_spin), u);
        gtk_box_pack_start(GTK_BOX(padopts), u->dz_spin, FALSE, FALSE, 0);
        u->invert_chk = wup_compact_check("Invert Y");
        gtk_widget_set_tooltip_text(u->invert_chk, "Invert GamePad stick Y axis");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->invert_chk), u->s->input.invert_y);
        g_signal_connect(u->invert_chk, "toggled", G_CALLBACK(on_input_toggled), u);
        gtk_box_pack_start(GTK_BOX(padopts), u->invert_chk, FALSE, FALSE, 0);
        u->camera_announce_chk = wup_compact_check("Announce camera");
        u->camera_preview_chk = wup_compact_check("Preview camera");
        gtk_widget_set_tooltip_text(u->camera_announce_chk, "Send camera to Wii U GamePad Camera (/dev/video42; v4l2loopback required)");
        gtk_widget_set_tooltip_text(u->camera_preview_chk, "Temporarily show GamePad camera behind live sensors");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->camera_announce_chk), u->s->camera_announce);
        gtk_box_pack_start(GTK_BOX(padopts), u->camera_announce_chk, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(padopts), u->camera_preview_chk, FALSE, FALSE, 0);
        g_signal_connect(u->camera_announce_chk, "toggled", G_CALLBACK(on_camera_toggled), u);
        g_signal_connect(u->camera_preview_chk, "toggled", G_CALLBACK(on_camera_toggled), u);
        u->viz_area = pad_viz_new();
        gtk_widget_set_tooltip_text(u->viz_area, "Live GamePad buttons, sticks, touch and gyro axes");
        gtk_widget_set_hexpand(u->viz_area, TRUE);
        gtk_box_pack_start(GTK_BOX(gp), u->viz_area, FALSE, FALSE, 0);
    }

    /* kb/mouse column */
    GtkWidget *kb = mk_section("Keyboard + mouse");
    gtk_box_pack_start(GTK_BOX(cols), frame_of(kb), TRUE, TRUE, 0);
    {
        u->rstick_chk = wup_compact_check("Right stick = mouse");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->rstick_chk), u->s->input.right_stick_mouse);
        g_signal_connect(u->rstick_chk, "toggled", G_CALLBACK(on_input_toggled), u);
        gtk_box_pack_start(GTK_BOX(kb), u->rstick_chk, FALSE, FALSE, 0);
        /* command presets row: combo + save + delete + help */
        {
            GtkWidget *prow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            gtk_box_pack_start(GTK_BOX(kb), prow, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(prow), mk_label("Preset:"), FALSE, FALSE, 0);
            u->cmd_combo = gtk_combo_box_text_new();
            gtk_widget_set_hexpand(u->cmd_combo, TRUE);
            refresh_cmd_presets(u);
            g_signal_connect(u->cmd_combo, "changed", G_CALLBACK(on_cmd_preset_changed), u);
            gtk_box_pack_start(GTK_BOX(prow), u->cmd_combo, TRUE, TRUE, 0);
            /* Explicit question mark, not a theme-dependent help-browser glyph. */
            GtkWidget *hb = gtk_button_new_with_label("?");
            gtk_widget_set_size_request(hb, 24, 22);
            gtk_style_context_add_class(gtk_widget_get_style_context(hb),
                                        "wup-icon-button");
            gtk_style_context_add_class(gtk_widget_get_style_context(hb),
                                        "wup-help-question");
            gtk_widget_set_tooltip_text(hb, "Key syntax help");
            g_signal_connect(hb, "clicked", G_CALLBACK(on_key_help), u);
            gtk_box_pack_start(GTK_BOX(prow), hb, FALSE, FALSE, 0);
            GtkWidget *sv = gtk_button_new_with_label("Save");
            button_symbol(sv, "document-save-symbolic");
            gtk_widget_set_tooltip_text(sv, "Save current mapping as a named preset");
            g_signal_connect(sv, "clicked", G_CALLBACK(on_cmd_save), u);
            gtk_box_pack_start(GTK_BOX(prow), sv, FALSE, FALSE, 0);
            GtkWidget *dl = symbol_button("edit-delete-symbolic", "Del", "Delete current mapping preset");
            g_signal_connect(dl, "clicked", G_CALLBACK(on_cmd_delete), u);
            gtk_box_pack_start(GTK_BOX(prow), dl, FALSE, FALSE, 0);
        }
        gtk_box_pack_start(GTK_BOX(kb), mk_label("Buttons -> keys  (Ctrl+A supported):"), FALSE, FALSE, 0);
        /* WUP_V8_UI_POLISH: one aligned 6-column grid, fixed icon slots and
         * equal-width keyboard entries. Preserves all 17 + 8 mapping callbacks. */
        GtkWidget *kgrid = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(kgrid), 2);
        gtk_grid_set_column_spacing(GTK_GRID(kgrid), 5);
        gtk_widget_set_hexpand(kgrid, TRUE);
        gtk_box_pack_start(GTK_BOX(kb), kgrid, FALSE, FALSE, 0);
        const char *titles[6] = {"Wii U", "Key", "Wii U", "Key", "Stick", "Key"};
        for (int j = 0; j < 6; j++) {
            GtkWidget *head = mk_label(titles[j]);
            gtk_widget_set_halign(head, GTK_ALIGN_START);
            gtk_grid_attach(GTK_GRID(kgrid), head, j, 0, 1, 1);
        }
        GtkSizeGroup *key_width = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
        for (int i = 0; i < 17; i++) { /* TV remains reserved. */
            const int column = (i / 9) * 2;
            const int row = (i % 9) + 1;
            gtk_grid_attach(GTK_GRID(kgrid), btn_icon_widget(i), column, row, 1, 1);
            GtkWidget *entry = gtk_entry_new();
            u->key_entries[i] = entry;
            gtk_entry_set_width_chars(GTK_ENTRY(entry), 7);
            gtk_entry_set_max_width_chars(GTK_ENTRY(entry), 10);
            gtk_widget_set_valign(entry, GTK_ALIGN_CENTER);
            gtk_widget_set_size_request(entry, 77, 22);
            gtk_entry_set_text(GTK_ENTRY(entry), u->s->input.keys[i]);
            g_signal_connect(entry, "changed", G_CALLBACK(on_key_edited), u);
            gtk_size_group_add_widget(key_width, entry);
            gtk_grid_attach(GTK_GRID(kgrid), entry, column + 1, row, 1, 1);
        }
        for (int i = 0; i < 8; i++) {
            GtkWidget *direction = wup_stick_icon_widget(i);
            gtk_widget_set_halign(direction, GTK_ALIGN_CENTER);
            gtk_grid_attach(GTK_GRID(kgrid), direction, 4, i + 1, 1, 1);
            GtkWidget *entry = gtk_entry_new();
            u->stick_entries[i] = entry;
            gtk_entry_set_width_chars(GTK_ENTRY(entry), 7);
            gtk_entry_set_max_width_chars(GTK_ENTRY(entry), 10);
            gtk_widget_set_valign(entry, GTK_ALIGN_CENTER);
            gtk_widget_set_size_request(entry, 77, 22);
            gtk_entry_set_text(GTK_ENTRY(entry), u->s->input.stick_keys[i]);
            g_signal_connect(entry, "changed", G_CALLBACK(on_stick_key_edited), u);
            gtk_size_group_add_widget(key_width, entry);
            gtk_grid_attach(GTK_GRID(kgrid), entry, 5, i + 1, 1, 1);
        }
        g_object_unref(key_width);
    }

    /* Two compact rows under the visualizer, with full tooltip descriptions. */
    GtkWidget *sh = mk_section("Touch + motion");
    gtk_box_pack_start(GTK_BOX(gp), frame_of(sh), FALSE, FALSE, 0);
    {
        GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_pack_start(GTK_BOX(sh), line, FALSE, FALSE, 0);
        u->touch_chk = wup_compact_check("Touch -> mouse");
        gtk_widget_set_tooltip_text(u->touch_chk,
            "Use the GamePad touchscreen as a mouse, including in virtual gamepad mode");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->touch_chk),
                                     u->s->input.touch_as_mouse);
        g_signal_connect(u->touch_chk, "toggled", G_CALLBACK(on_input_toggled), u);
        gtk_box_pack_start(GTK_BOX(line), u->touch_chk, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(line), mk_label("Gyro:"), FALSE, FALSE, 0);
        u->gyro_combo = gtk_combo_box_text_new();
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->gyro_combo), "Off");
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->gyro_combo), "Mouse");
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(u->gyro_combo), "Right stick");
        gtk_combo_box_set_active(GTK_COMBO_BOX(u->gyro_combo), u->s->input.gyro_mode);
        g_signal_connect(u->gyro_combo, "changed", G_CALLBACK(on_gyro_changed), u);
        gtk_box_pack_start(GTK_BOX(line), u->gyro_combo, FALSE, FALSE, 0);

        GtkWidget *line2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        gtk_box_pack_start(GTK_BOX(sh), line2, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(line2), mk_label("Input %:"), FALSE, FALSE, 0);
        u->sens_spin = mk_spin(10, 400, u->s->input.sensitivity);
        g_signal_connect(u->sens_spin, "value-changed", G_CALLBACK(on_input_spin), u);
        gtk_box_pack_start(GTK_BOX(line2), u->sens_spin, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(line2), mk_label("Gyro %:"), FALSE, FALSE, 0);
        u->gyro_sens_spin = mk_spin(10, 500, u->s->input.gyro_sens);
        g_signal_connect(u->gyro_sens_spin, "value-changed",
                         G_CALLBACK(on_input_spin), u);
        gtk_box_pack_start(GTK_BOX(line2), u->gyro_sens_spin, FALSE, FALSE, 0);

        GtkWidget *cal = symbol_button("view-refresh-symbolic", "Cal",
                                      "Calibrate gyroscope: hold pad still for ~3 seconds while streaming");
        g_signal_connect(cal, "clicked", G_CALLBACK(on_calib_clicked), u);
        gtk_box_pack_end(GTK_BOX(line2), cal, FALSE, FALSE, 0);
    }

    return frame_of(sec);
}

/* ---------- audio ---------- */

static void refresh_monitors(ui_t *u) {
    GtkComboBoxText *cb = GTK_COMBO_BOX_TEXT(u->monitor_combo);
    gtk_combo_box_text_remove_all(cb);
    gtk_combo_box_text_append(cb, "", "Default (default sink monitor)");
    FILE *p = popen("pactl list short sources 2>/dev/null", "r");
    if (p) {
        char line[512];
        while (fgets(line, sizeof line, p)) {
            char *t1 = strchr(line, '\t');
            if (!t1) continue;
            char *t2 = strchr(t1 + 1, '\t');
            char name[256] = {0}, desc[256] = {0};
            *t1 = 0;
            if (t2) { *t2 = 0; snprintf(desc, sizeof desc, "%s", t2 + 1); }
            snprintf(name, sizeof name, "%s", t1 + 1);
            desc[strcspn(desc, "\n")] = 0;
            name[strcspn(name, "\n")] = 0;
            char label[256];
            const char *d = desc[0] ? desc : name;
            snprintf(label, sizeof label, "%.60s", d);
            gtk_combo_box_text_append(cb, name, label);
        }
        pclose(p);
    }
    GtkTreeModel *m = gtk_combo_box_get_model(GTK_COMBO_BOX(cb));
    GtkTreeIter it;
    gboolean valid = gtk_tree_model_get_iter_first(m, &it);
    int found = 0;
    while (valid) {
        char *id = NULL;
        gtk_tree_model_get(m, &it, 0, &id, -1);
        if (id && !strcmp(id, u->s->audio_monitor)) {
            gtk_combo_box_set_active_iter(GTK_COMBO_BOX(cb), &it);
            g_free(id);
            found = 1;
            break;
        }
        g_free(id);
        valid = gtk_tree_model_iter_next(m, &it);
    }
    if (!found) gtk_combo_box_set_active(GTK_COMBO_BOX(cb), 0);
}

static void on_monitor_changed(GtkComboBox *cb, ui_t *u) {
    const char *id = gtk_combo_box_get_active_id(cb);
    snprintf(u->s->audio_monitor, sizeof u->s->audio_monitor, "%s", id ? id : "");
    commit_reconnect(u);
}

static void on_audio_toggled(GtkToggleButton *tb, ui_t *u) {
    (void)tb;
    u->s->audio_pc_to_pad = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->aout_chk));
    u->s->audio_pad_to_pc = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(u->ain_chk));
    commit_reconnect(u);
}

/* WUP_V96_PAD_VOLUME: live preference; don't restart the stream/audio. */
static void on_pad_volume_pc_toggled(GtkToggleButton *tb, ui_t *u) {
    u->s->pad_volume_controls_pc = gtk_toggle_button_get_active(tb);
    commit_live(u);
}

static void on_refresh_monitors(GtkButton *b, ui_t *u) {
    (void)b;
    refresh_monitors(u);
}

static GtkWidget *build_audio_section(ui_t *u) {
    GtkWidget *sec = mk_section("Audio");

    /* Keep the new OS-volume checkbox in the free space on the RIGHT,
     * alongside the existing two audio checkboxes, not below the source. */
    GtkWidget *audio_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *audio_left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(sec), audio_top, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(audio_top), audio_left, TRUE, TRUE, 0);

    u->aout_chk = wup_compact_check("Send PC audio to GamePad");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->aout_chk), u->s->audio_pc_to_pad);
    g_signal_connect(u->aout_chk, "toggled", G_CALLBACK(on_audio_toggled), u);
    gtk_box_pack_start(GTK_BOX(audio_left), u->aout_chk, FALSE, FALSE, 0);

    u->ain_chk = wup_compact_check("Send GamePad microphone to PC");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->ain_chk), u->s->audio_pad_to_pc);
    g_signal_connect(u->ain_chk, "toggled", G_CALLBACK(on_audio_toggled), u);
    gtk_box_pack_start(GTK_BOX(audio_left), u->ain_chk, FALSE, FALSE, 0);

    GtkWidget *pad_vol = wup_compact_check("GamePad slider → PC volume");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(pad_vol),
                                 u->s->pad_volume_controls_pc);
    gtk_widget_set_tooltip_text(pad_vol,
        "Use the GamePad volume slider to control PC volume (0–150%); inactive on a black screen");
    g_signal_connect(pad_vol, "toggled", G_CALLBACK(on_pad_volume_pc_toggled), u);
    gtk_widget_set_valign(pad_vol, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(audio_top), pad_vol, FALSE, FALSE, 0);

    GtkWidget *mrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(mrow), mk_label("PC audio source:"), FALSE, FALSE, 0);
    u->monitor_combo = gtk_combo_box_text_new();
    gtk_widget_set_hexpand(u->monitor_combo, FALSE);
    refresh_monitors(u);
    g_signal_connect(u->monitor_combo, "changed", G_CALLBACK(on_monitor_changed), u);
    gtk_box_pack_start(GTK_BOX(mrow), u->monitor_combo, TRUE, TRUE, 0);
    GtkWidget *mbtn = symbol_button("view-refresh-symbolic", "R", "Refresh audio inputs");
    g_signal_connect(mbtn, "clicked", G_CALLBACK(on_refresh_monitors), u);
    gtk_box_pack_start(GTK_BOX(mrow), mbtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sec), mrow, FALSE, FALSE, 0);

    return frame_of(sec);
}

/* ---------- connection / pad ---------- */

static void on_ip_changed(GtkEntry *e, ui_t *u) {
    snprintf(u->s->pad_ip, sizeof u->s->pad_ip, "%s", gtk_entry_get_text(e));
    commit_reconnect(u);
}

static void on_auto_reconnect_toggled(GtkToggleButton *tb, ui_t *u) {
    u->s->auto_reconnect = gtk_toggle_button_get_active(tb);
    commit_live(u);
}

static void on_autostart_toggled(GtkToggleButton *tb, ui_t *u) {
    u->s->autostart_stream = gtk_toggle_button_get_active(tb);
    commit_live(u);
}

static void on_black_toggled(GtkToggleButton *tb, ui_t *u) {
    u->s->gamepad_only_black = gtk_toggle_button_get_active(tb);
    commit_live(u);
}

static void on_gamepad_only_toggled(GtkToggleButton *tb, ui_t *u) {
    u->s->gamepad_only = gtk_toggle_button_get_active(tb);
    gtk_widget_set_sensitive(u->src_frame, !u->s->gamepad_only);
    gtk_widget_set_sensitive(u->qual_frame, !u->s->gamepad_only);
    if (u->black_chk) gtk_widget_set_sensitive(u->black_chk, u->s->gamepad_only);
    commit_live(u);
}

static void on_stream_clicked(GtkButton *b, ui_t *u) {
    (void)b;
    int st = server_state(u->srv);
    if (st == SRV_STREAMING || st == SRV_WAITING_PAD)
        server_request_stop(u->srv);
    else
        server_request_stream(u->srv);
    ui_refresh_status(u);
}

static GtkWidget *build_conn_section(ui_t *u) {
    GtkWidget *sec = mk_section("GamePad Connection");
    GtkWidget *line1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    gtk_box_pack_start(GTK_BOX(sec), line1, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(line1), mk_label("Pad IP:"), FALSE, FALSE, 0);
    u->ip_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(u->ip_entry), u->s->pad_ip);
    gtk_entry_set_width_chars(GTK_ENTRY(u->ip_entry), 13);
    gtk_entry_set_max_width_chars(GTK_ENTRY(u->ip_entry), 15);
    gtk_entry_set_placeholder_text(GTK_ENTRY(u->ip_entry), "auto");
    gtk_widget_set_tooltip_text(u->ip_entry,
        "GamePad IPv4 address. Leave empty for automatic discovery.");
    g_signal_connect(u->ip_entry, "changed", G_CALLBACK(on_ip_changed), u);
    gtk_box_pack_start(GTK_BOX(line1), u->ip_entry, FALSE, FALSE, 0);

    u->autostart_chk = wup_compact_check("Auto-start");
    gtk_widget_set_tooltip_text(u->autostart_chk,
        "Start the stream automatically when the application opens");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->autostart_chk),
                                 u->s->autostart_stream);
    g_signal_connect(u->autostart_chk, "toggled", G_CALLBACK(on_autostart_toggled), u);
    gtk_box_pack_start(GTK_BOX(line1), u->autostart_chk, FALSE, FALSE, 0);
    GtkWidget *reconnect_chk = wup_compact_check("Auto-reconnect");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reconnect_chk), u->s->auto_reconnect);
    gtk_widget_set_tooltip_text(reconnect_chk, "Reconnect after an unexpected stream loss");
    g_signal_connect(reconnect_chk, "toggled", G_CALLBACK(on_auto_reconnect_toggled), u);
    gtk_box_pack_start(GTK_BOX(line1), reconnect_chk, FALSE, FALSE, 0);

    GtkWidget *line2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(sec), line2, FALSE, FALSE, 0);
    GtkWidget *gponly_chk = wup_compact_check("GamePad-only mode");
    gtk_widget_set_tooltip_text(gponly_chk,
        "Keep GamePad inputs live with no PC video capture. Useful for calibration.");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(gponly_chk), u->s->gamepad_only);
    g_signal_connect(gponly_chk, "toggled", G_CALLBACK(on_gamepad_only_toggled), u);
    gtk_box_pack_start(GTK_BOX(line2), gponly_chk, FALSE, FALSE, 0);

    u->black_chk = wup_compact_check("Black screen");
    gtk_widget_set_tooltip_text(u->black_chk,
        "Show black instead of the test image in GamePad-only mode");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->black_chk),
                                 u->s->gamepad_only_black);
    g_signal_connect(u->black_chk, "toggled", G_CALLBACK(on_black_toggled), u);
    gtk_box_pack_start(GTK_BOX(line2), u->black_chk, FALSE, FALSE, 0);
    gtk_widget_set_sensitive(u->black_chk, u->s->gamepad_only);

    /* Metrics have a fixed lightweight label; no draw calls, polls or locks
     * are performed by the frame pipeline for UI updates. */
    u->stats_lbl = gtk_label_new("FPS --  |  Cap -- ms  |  Frame -- ms");
    gtk_label_set_xalign(GTK_LABEL(u->stats_lbl), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(u->stats_lbl), 65);
    gtk_label_set_ellipsize(GTK_LABEL(u->stats_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_tooltip_text(u->stats_lbl,
        "WUP_V913: Capt is the produced capture rate, New is accepted unique frames, "
        "Repeat reuses an image, Drop supersedes an unconsumed one. "
        "Frame includes libwupstream pacing, not end-to-end latency.");
    gtk_box_pack_start(GTK_BOX(sec), u->stats_lbl, FALSE, FALSE, 0);
    return frame_of(sec);
}

/* GTK3 has no CSS media queries. Switch only the main pairs from
 * horizontal to vertical when a small settings window is requested.
 * Within either mode we never require a horizontal scrollbar. */
static gboolean on_settings_configure(GtkWidget *widget,
                                      GdkEventConfigure *ev, gpointer data) {
    (void)widget;
    ui_t *u = data;
    GtkOrientation upper = ev->width < 840 ? GTK_ORIENTATION_VERTICAL
                                            : GTK_ORIENTATION_HORIZONTAL;
    GtkOrientation lower = ev->width < 850 ? GTK_ORIENTATION_VERTICAL
                                            : GTK_ORIENTATION_HORIZONTAL;
    if (u->row1 && gtk_orientable_get_orientation(GTK_ORIENTABLE(u->row1)) != upper)
        gtk_orientable_set_orientation(GTK_ORIENTABLE(u->row1), upper);
    if (u->row2 && gtk_orientable_get_orientation(GTK_ORIENTABLE(u->row2)) != upper)
        gtk_orientable_set_orientation(GTK_ORIENTABLE(u->row2), upper);
    if (u->input_cols && gtk_orientable_get_orientation(GTK_ORIENTABLE(u->input_cols)) != lower)
        gtk_orientable_set_orientation(GTK_ORIENTABLE(u->input_cols), lower);
    if (u->brand_title) gtk_widget_set_visible(u->brand_title,ev->width>=830);
    if (u->theme_title) gtk_widget_set_visible(u->theme_title,ev->width>=770);
    if (u->language_title) gtk_widget_set_visible(u->language_title,ev->width>=770);
    return FALSE;
}

/* ---------- tray / window ---------- */

static void on_open_settings(GtkMenuItem *i, ui_t *u) {
    (void)i;
    gtk_widget_show_all(u->window);
    gtk_window_present(GTK_WINDOW(u->window));
}

static void on_quit(GtkMenuItem *i, gpointer data) {
    (void)i;
    ui_t *u = data;
    if (u && u->srv) server_request_stop(u->srv);
    gtk_main_quit();
}

/* GTK3 deprecated GtkStatusIcon but provides no replacement in GTK3 itself.
 * Keep the existing X11 system tray behavior; isolate this compatibility API,
 * rather than disabling deprecation warnings across the project. */
static void on_tray_popup(GtkStatusIcon *icon, guint button, guint time, gpointer data) {
    ui_t *u = data;
    (void)icon; (void)button; (void)time;
    GtkWidget *m = gtk_menu_new();
    GtkWidget *o = gtk_menu_item_new_with_label("Open settings");
    g_signal_connect(o, "activate", G_CALLBACK(on_open_settings), u);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), o);
    GtkWidget *s = gtk_menu_item_new_with_label("Start/stop stream");
    g_signal_connect(s, "activate", G_CALLBACK(on_stream_clicked), u);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), s);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
    GtkWidget *q = gtk_menu_item_new_with_label("Quit");
    g_signal_connect(q, "activate", G_CALLBACK(on_quit), u);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), q);
    wup_i18n_translate_tree(m, u->i18n, NULL);
    gtk_widget_show_all(m);
    GdkEvent *event = gtk_get_current_event();
    gtk_menu_popup_at_pointer(GTK_MENU(m), event);
    if (event) gdk_event_free(event);
}

/* WUP_V4_THEME_SWITCHER: resolve icon on developer builds AND installed builds.
 * Never stop at a NULL environment variable (the V3 loader's original bug). */
static GdkPixbuf *load_icon(void) {
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    char *bindir = exe ? g_path_get_dirname(exe) : NULL;
    char *local_png = bindir ? g_build_filename(bindir, "..", "data", "wupstreamd.png", NULL) : NULL;
    char *local_svg = bindir ? g_build_filename(bindir, "..", "data", "wupstreamd.svg", NULL) : NULL;
    /* WUP_V911_APPIMAGE_ASSETS: also find the packaged tray/window icon. */
    char *bundled_png = bindir ? g_build_filename(bindir, "..", "share", "icons", "hicolor", "256x256", "apps", "wupstreamd.png", NULL) : NULL;
    const char *app_root = g_getenv("APPDIR");
    char *app_png = app_root ? g_build_filename(app_root, "usr", "share", "icons", "hicolor", "256x256", "apps", "wupstreamd.png", NULL) : NULL;
    const char *paths[] = {
        getenv("WUPSTREAMD_ICON"),
        local_png, local_svg, bundled_png, app_png,
        "data/wupstreamd.png", "data/wupstreamd.svg",
        "/usr/share/icons/hicolor/256x256/apps/wupstreamd.png",
        "/usr/local/share/icons/hicolor/256x256/apps/wupstreamd.png",
        "/usr/share/icons/hicolor/scalable/apps/wupstreamd.svg",
        "/usr/local/share/icons/hicolor/scalable/apps/wupstreamd.svg",
        "/usr/share/pixmaps/wupstreamd.png",
        "/usr/share/pixmaps/wupstreamd.svg"
    };
    GdkPixbuf *pb = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(paths); i++) {
        if (!paths[i] || !paths[i][0]) continue;
        GError *error = NULL;
        pb = gdk_pixbuf_new_from_file(paths[i], &error);
        if (pb) break;
        if (error) g_error_free(error);
    }
    g_free(local_png);
    g_free(local_svg);
    g_free(bundled_png);
    g_free(app_png);
    g_free(bindir);
    g_free(exe);
    return pb;
}

/* WUP_V915_TASKBAR_ICON: icon of the main toplevel / taskbar entry.
 * This intentionally does NOT touch the GtkStatusIcon notification-area code.
 * GTK3 exports the icon list as _NET_WM_ICON on X11. */
static void wup_install_window_icons(GtkWindow *window) {
    GdkPixbuf *source = load_icon();
    if (!source) {
        g_warning("Taskbar icon: cannot find data/wupstreamd.png or bundled icon");
        return;
    }

    static const int sizes[] = {16, 24, 32, 48, 64, 128, 256};
    GList *icons = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(sizes); ++i) {
        const int size = sizes[i];
        GdkPixbuf *pixbuf =
            gdk_pixbuf_get_width(source) == size &&
            gdk_pixbuf_get_height(source) == size
                ? g_object_ref(source)
                : gdk_pixbuf_scale_simple(source, size, size, GDK_INTERP_BILINEAR);
        if (pixbuf) icons = g_list_prepend(icons, pixbuf);
    }
    if (icons) {
        icons = g_list_reverse(icons);
        gtk_window_set_icon_list(window, icons);
        gtk_window_set_default_icon_list(icons);
        g_list_free_full(icons, (GDestroyNotify)g_object_unref);
    } else {
        gtk_window_set_icon(window, source);
        gtk_window_set_default_icon(source);
    }
    g_object_unref(source);
}

/* WUP_V6_JSON_LANGUAGES: the native titlebar is replaced with three GTK controls.
 * The product badge is the draggable region; a double click toggles maximize.
 * Close keeps the existing tray/hidden-window behavior. */
static gboolean wup_header_press(GtkWidget *widget,GdkEventButton *event,gpointer data) {
    (void)widget;
    ui_t *u=data;
    if (event->button!=1) return FALSE;
    if (event->type==GDK_2BUTTON_PRESS) {
        if (gtk_window_is_maximized(GTK_WINDOW(u->window)))
            gtk_window_unmaximize(GTK_WINDOW(u->window));
        else gtk_window_maximize(GTK_WINDOW(u->window));
        return TRUE;
    }
    if (event->type==GDK_BUTTON_PRESS) {
        gtk_window_begin_move_drag(GTK_WINDOW(u->window),event->button,
                                   (int)event->x_root,(int)event->y_root,event->time);
        return TRUE;
    }
    return FALSE;
}
/* WUP_V7_WINDOW_EDGES */
/* Undecorated X11 windows have no WM-supplied resize border. Give all
 * eight directions small, invisible input strips and an appropriate
 * cursor. The corner strips are added last so they win hit-testing. */
static GdkWindowEdge wup_edge_for_zone(GtkWidget *zone) {
    return (GdkWindowEdge)(GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(zone), "wup-resize-edge")) - 1);
}

static GdkCursorType wup_cursor_for_edge(GdkWindowEdge edge) {
    switch (edge) {
    case GDK_WINDOW_EDGE_NORTH:      return GDK_TOP_SIDE;
    case GDK_WINDOW_EDGE_SOUTH:      return GDK_BOTTOM_SIDE;
    case GDK_WINDOW_EDGE_WEST:       return GDK_LEFT_SIDE;
    case GDK_WINDOW_EDGE_EAST:       return GDK_RIGHT_SIDE;
    case GDK_WINDOW_EDGE_NORTH_WEST: return GDK_TOP_LEFT_CORNER;
    case GDK_WINDOW_EDGE_NORTH_EAST: return GDK_TOP_RIGHT_CORNER;
    case GDK_WINDOW_EDGE_SOUTH_WEST: return GDK_BOTTOM_LEFT_CORNER;
    case GDK_WINDOW_EDGE_SOUTH_EAST: return GDK_BOTTOM_RIGHT_CORNER;
    default:                         return GDK_LEFT_PTR;
    }
}

static gboolean wup_resize_enter(GtkWidget *zone, GdkEventCrossing *event,
                                 gpointer data) {
    ui_t *u = data;
    if (!event->window) return FALSE;
    if (gtk_window_is_maximized(GTK_WINDOW(u->window))) {
        gdk_window_set_cursor(event->window, NULL);
        return FALSE;
    }
    GdkDisplay *display = gdk_window_get_display(event->window);
    GdkCursor *cursor = gdk_cursor_new_for_display(
        display, wup_cursor_for_edge(wup_edge_for_zone(zone)));
    gdk_window_set_cursor(event->window, cursor);
    if (cursor) g_object_unref(cursor);
    return FALSE;
}

static gboolean wup_resize_leave(GtkWidget *zone, GdkEventCrossing *event,
                                 gpointer data) {
    (void)zone;
    (void)data;
    if (event->window) gdk_window_set_cursor(event->window, NULL);
    return FALSE;
}

static gboolean wup_resize_press(GtkWidget *zone, GdkEventButton *event,
                                 gpointer data) {
    ui_t *u = data;
    if (event->button != GDK_BUTTON_PRIMARY ||
        event->type != GDK_BUTTON_PRESS ||
        gtk_window_is_maximized(GTK_WINDOW(u->window))) return FALSE;
    gtk_window_begin_resize_drag(GTK_WINDOW(u->window),
                                 wup_edge_for_zone(zone), event->button,
                                 (gint)event->x_root, (gint)event->y_root,
                                 event->time);
    return TRUE;
}

static void wup_add_resize_zone(GtkOverlay *overlay, ui_t *u,
                                GdkWindowEdge edge,
                                GtkAlign horizontal, GtkAlign vertical,
                                int width, int height) {
    GtkWidget *zone = gtk_event_box_new();
    /* Invisible event box receives pointer events, but paints no frame. */
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(zone), FALSE);
    gtk_widget_set_halign(zone, horizontal);
    gtk_widget_set_valign(zone, vertical);
    gtk_widget_set_size_request(zone, width, height);
    gtk_widget_add_events(zone, GDK_BUTTON_PRESS_MASK |
                                GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_object_set_data(G_OBJECT(zone), "wup-resize-edge",
                      GINT_TO_POINTER((int)edge + 1));
    g_signal_connect(zone, "button-press-event", G_CALLBACK(wup_resize_press), u);
    g_signal_connect(zone, "enter-notify-event", G_CALLBACK(wup_resize_enter), u);
    g_signal_connect(zone, "leave-notify-event", G_CALLBACK(wup_resize_leave), u);
    gtk_overlay_add_overlay(overlay, zone);
}

static void wup_install_resize_edges(GtkOverlay *overlay, ui_t *u) {
    /* 5px edges; 12px corners. Keeps the interactive surface compact. */
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_NORTH,
                        GTK_ALIGN_FILL, GTK_ALIGN_START, -1, 5);
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_SOUTH,
                        GTK_ALIGN_FILL, GTK_ALIGN_END, -1, 5);
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_WEST,
                        GTK_ALIGN_START, GTK_ALIGN_FILL, 5, -1);
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_EAST,
                        GTK_ALIGN_END, GTK_ALIGN_FILL, 5, -1);
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_NORTH_WEST,
                        GTK_ALIGN_START, GTK_ALIGN_START, 12, 12);
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_NORTH_EAST,
                        GTK_ALIGN_END, GTK_ALIGN_START, 12, 12);
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_SOUTH_WEST,
                        GTK_ALIGN_START, GTK_ALIGN_END, 12, 12);
    wup_add_resize_zone(overlay, u, GDK_WINDOW_EDGE_SOUTH_EAST,
                        GTK_ALIGN_END, GTK_ALIGN_END, 12, 12);
}

static void wup_win_minimize(GtkButton *button,ui_t *u) {
    (void)button; gtk_window_iconify(GTK_WINDOW(u->window));
}
static void wup_win_maximize(GtkButton *button,ui_t *u) {
    (void)button;
    if (gtk_window_is_maximized(GTK_WINDOW(u->window)))
        gtk_window_unmaximize(GTK_WINDOW(u->window));
    else gtk_window_maximize(GTK_WINDOW(u->window));
}
static void wup_win_close(GtkButton *button,ui_t *u) {
    (void)button; gtk_widget_hide(u->window);
}
static GtkWidget *wup_header_brand(ui_t *u) {
    GtkWidget *event=gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(event),FALSE);
    gtk_widget_add_events(event,GDK_BUTTON_PRESS_MASK);
    GtkWidget *inner=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,5);
    GdkPixbuf *original=load_icon();
    if (original) {
        GdkPixbuf *small=gdk_pixbuf_scale_simple(original,18,18,GDK_INTERP_BILINEAR);
        if (small) {
            gtk_box_pack_start(GTK_BOX(inner),gtk_image_new_from_pixbuf(small),
                               FALSE,FALSE,0);
            g_object_unref(small);
        }
        g_object_unref(original);
    } else {
        gtk_box_pack_start(GTK_BOX(inner),
            gtk_image_new_from_icon_name("input-gaming-symbolic",GTK_ICON_SIZE_MENU),
            FALSE,FALSE,0);
    }
    GtkWidget *label=gtk_label_new("WUP Stream");
    u->brand_title=label;
    gtk_style_context_add_class(gtk_widget_get_style_context(label),"wup-brand-title");
    gtk_box_pack_start(GTK_BOX(inner),label,FALSE,FALSE,0);
    gtk_container_add(GTK_CONTAINER(event),inner);
    g_signal_connect(event,"button-press-event",G_CALLBACK(wup_header_press),u);
    gtk_widget_set_tooltip_text(event,"Drag to move · double click to maximize");
    return event;
}
static GtkWidget *wup_title_action(const char *icon_name,
                                    const char *fallback,const char *tip) {
    GtkWidget *button=gtk_button_new();
    if (gtk_icon_theme_has_icon(gtk_icon_theme_get_default(),icon_name))
        gtk_container_add(GTK_CONTAINER(button),
            gtk_image_new_from_icon_name(icon_name,GTK_ICON_SIZE_MENU));
    else gtk_container_add(GTK_CONTAINER(button),gtk_label_new(fallback));
    gtk_widget_set_tooltip_text(button,tip);
    gtk_style_context_add_class(gtk_widget_get_style_context(button),
                                "wup-window-action");
    gtk_widget_set_size_request(button,24,22);
    return button;
}
static void wup_header_controls(ui_t *u,GtkWidget *top) {
    GtkWidget *min=wup_title_action("window-minimize-symbolic","−","Minimize");
    GtkWidget *max=wup_title_action("window-maximize-symbolic","□","Maximize");
    GtkWidget *close=wup_title_action("window-close-symbolic","×","Close to tray");
    gtk_style_context_add_class(gtk_widget_get_style_context(close),
                                "wup-window-close");
    gtk_box_pack_end(GTK_BOX(top),close,FALSE,FALSE,0);
    gtk_box_pack_end(GTK_BOX(top),max,FALSE,FALSE,0);
    gtk_box_pack_end(GTK_BOX(top),min,FALSE,FALSE,0);
    g_signal_connect(min,"clicked",G_CALLBACK(wup_win_minimize),u);
    g_signal_connect(max,"clicked",G_CALLBACK(wup_win_maximize),u);
    g_signal_connect(close,"clicked",G_CALLBACK(wup_win_close),u);
}

static gboolean status_tick(gpointer p) {
    ui_refresh_status(p);
    return G_SOURCE_CONTINUE;
}

static gboolean camera_preview_tick(gpointer p) {
    ui_t *u = p;
    static unsigned char pixels[640 * 480 * 4];
    if (u->s->camera_preview && u->viz_area && gtk_widget_get_mapped(u->viz_area))
        pad_viz_camera(u->viz_area, server_camera_snapshot(u->srv, pixels) ? pixels : NULL);
    return G_SOURCE_CONTINUE;
}

static gboolean viz_tick(gpointer p) {
    ui_t *u = p;
    wupstream_input_t in;
    int have = server_input_snapshot(u->srv, &in);
    if (u->viz_area) pad_viz_feed(u->viz_area, have ? &in : NULL);
    if (have && u->brightness_scale && in.backlight >= 1 && in.backlight <= 6) {
        int shown = (int)gtk_range_get_value(GTK_RANGE(u->brightness_scale));
        if (in.backlight == shown && u->s->pad_brightness == shown)
            u->brightness_feedback_after = 0;
        if (g_get_monotonic_time() >= u->brightness_feedback_after &&
            (in.backlight != shown || u->s->pad_brightness != in.backlight)) {
            g_signal_handlers_block_by_func(u->brightness_scale, G_CALLBACK(on_pad_brightness_changed), u);
            gtk_range_set_value(GTK_RANGE(u->brightness_scale), in.backlight);
            g_signal_handlers_unblock_by_func(u->brightness_scale, G_CALLBACK(on_pad_brightness_changed), u);
            /* Publish preference, but do not increment the command revision. */
            u->s->pad_brightness = in.backlight;
            commit_live(u);
        }
    }
    return G_SOURCE_CONTINUE;
}

void ui_refresh_status(ui_t *u) {
    if (!u->status_lbl) return;
    char buf[512];
    int st = server_state(u->srv);
    snprintf(buf, sizeof buf, "%s: %s",
             wup_i18n_lookup(u->i18n,"Status"),
             wup_i18n_lookup(u->i18n,server_status(u->srv)));
    gtk_label_set_text(GTK_LABEL(u->status_lbl), buf);
    if (u->stats_lbl) {
        server_metrics_t m = {0};
        server_metrics_snapshot(u->srv, &m);
        char metrics_text[180];
        if (m.valid && st == SRV_STREAMING)
            snprintf(metrics_text, sizeof metrics_text,
                "FPS %.1f | New %.1f | Capt %.1f\n"
                "Repeat %u | Drop %u | Err %u\n"
                "Cap %.1fms | Acquire %.1fms | Scale %.1fms | Frame %.1fms",
                m.fps, m.fresh_fps, m.captured_fps,
                m.repeated, m.dropped, m.capture_errors,
                m.capture_ms, m.x11_ms, m.scale_ms, m.frame_call_ms);
        else
            snprintf(metrics_text, sizeof metrics_text,
                     "FPS --  |  Cap -- ms  |  Frame -- ms");
        gtk_label_set_text(GTK_LABEL(u->stats_lbl), metrics_text);
    }
    if (u->stream_btn) {
        int active = st == SRV_STREAMING || st == SRV_WAITING_PAD;
        if (u->stream_icon_mode != active) {
            gtk_button_set_label(GTK_BUTTON(u->stream_btn),
                                 wup_i18n_lookup(u->i18n,active ? "Stop stream" : "Start stream"));
            button_symbol(u->stream_btn, active ? "media-playback-stop-symbolic"
                                                : "media-playback-start-symbolic");
            u->stream_icon_mode = active;
        }
    }
}

ui_t *ui_new(settings_t *s, server_t *srv) {
    ui_t *u = g_new0(ui_t, 1);
    u->s = s; u->srv = srv;
    u->i18n = wup_i18n_new(s->language_id);
    g_strlcpy(s->language_id,wup_i18n_selected(u->i18n),
              sizeof(s->language_id));

    u->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    /* Must be set before the window is realized: X11 WM_CLASS matches
     * StartupWMClass=wupstreamd in data/wupstreamd.desktop. */
    /* GTK3/X11: keep explicit WM_CLASS for correct taskbar icon matching. */
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gtk_window_set_wmclass(GTK_WINDOW(u->window), "wupstreamd", "wupstreamd");
    G_GNUC_END_IGNORE_DEPRECATIONS
    gtk_window_set_decorated(GTK_WINDOW(u->window), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(u->window),TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(u->window),
                                "wup-settings");
    u->stream_icon_mode = -1;
    gtk_window_set_title(GTK_WINDOW(u->window), "WUP Stream — Settings");
    wup_install_window_icons(GTK_WINDOW(u->window));
    gtk_window_set_default_size(GTK_WINDOW(u->window), 960, 703);
    g_signal_connect(u->window, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), NULL);
    gtk_widget_set_size_request(u->window, 680, 530);

    /* WUP_V7: borderless main window + transparent hit-test edges. */
    GtkWidget *window_overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(u->window), window_overlay);
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window_overlay), outer);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(outer), scroll, TRUE, TRUE, 0);
    wup_install_resize_edges(GTK_OVERLAY(window_overlay), u);
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(page), 5);
    gtk_container_add(GTK_CONTAINER(scroll), page);

    /* WUP_V7: the *whole blank titlebar* is a move handle, not only
     * the small logo. Buttons and dropdowns still handle their clicks. */
    GtkWidget *title_events = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(title_events), FALSE);
    gtk_widget_add_events(title_events, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(title_events, "button-press-event",
                     G_CALLBACK(wup_header_press), u);
    gtk_box_pack_start(GTK_BOX(outer), title_events, FALSE, FALSE, 0);
    gtk_box_reorder_child(GTK_BOX(outer), title_events, 0);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_top(top, 4);
    gtk_widget_set_margin_bottom(top, 2);
    gtk_container_add(GTK_CONTAINER(title_events), top);
    u->status_lbl = gtk_label_new("Status: ...");
    gtk_label_set_ellipsize(GTK_LABEL(u->status_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(u->status_lbl), 65);
    gtk_label_set_xalign(GTK_LABEL(u->status_lbl), 0);
    gtk_box_pack_start(GTK_BOX(top),wup_header_brand(u),FALSE,FALSE,5);
    gtk_box_pack_start(GTK_BOX(top), u->status_lbl, FALSE, FALSE, 0);
    gtk_widget_set_tooltip_text(u->status_lbl, "Current stream connection status");
    GtkWidget *themes = wup_theme_dropdown(u);  /* JSON themes, live dropdown */
    gtk_box_pack_start(GTK_BOX(top), themes, FALSE, FALSE, 3);
    GtkWidget *languages=wup_language_dropdown(u);
    gtk_box_pack_start(GTK_BOX(top),languages,FALSE,FALSE,3);
    GtkWidget *top_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(top), top_spacer, TRUE, TRUE, 0);
    u->stream_btn = gtk_button_new_with_label("Start stream");
    button_symbol(u->stream_btn, "media-playback-start-symbolic");
    g_signal_connect(u->stream_btn, "clicked", G_CALLBACK(on_stream_clicked), u);
    gtk_box_pack_start(GTK_BOX(top), u->stream_btn, FALSE, FALSE, 0);
    wup_header_controls(u,top);

    /* One scoped provider is updated in place when the theme changes. */
    u->theme_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(u->theme_css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    wup_apply_theme(u);

    /* paired sections so columns stay balanced */
    GtkWidget *row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *row2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    u->row1 = row1;
    u->row2 = row2;
    gtk_box_pack_start(GTK_BOX(page), row1, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), row2, FALSE, FALSE, 0);
    u->src_frame = build_source_section(u);
    u->qual_frame = build_quality_section(u);
    gtk_box_pack_start(GTK_BOX(row1), build_conn_section(u), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row1), u->src_frame, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row2), u->qual_frame, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row2), build_audio_section(u), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(page), build_input_section(u), FALSE, FALSE, 0);
    wup_apply_theme(u); /* visualizer exists now; theme it too */
    wup_apply_language(u); /* apply saved locale to constructed widgets */
    /* Configure-event is emitted when window size changes. */
    g_signal_connect(u->window, "configure-event",
                     G_CALLBACK(on_settings_configure), u);

    GdkPixbuf *pb = load_icon();
    /* Keep GtkStatusIcon compatibility confined to this short block. */
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    u->tray = gtk_status_icon_new();
    if (pb) {
        gtk_status_icon_set_from_pixbuf(u->tray, pb);
        g_object_unref(pb);
    } else {
        gtk_status_icon_set_from_icon_name(u->tray, "network-workgroup");
    }
    gtk_status_icon_set_tooltip_text(u->tray, "wupstreamd");
    G_GNUC_END_IGNORE_DEPRECATIONS
    g_signal_connect(u->tray, "popup-menu", G_CALLBACK(on_tray_popup), u);
    g_signal_connect(u->tray, "activate", G_CALLBACK(on_open_settings), u);

    gtk_widget_set_sensitive(u->src_frame, !u->s->gamepad_only);
    gtk_widget_set_sensitive(u->qual_frame, !u->s->gamepad_only);
    gtk_widget_set_sensitive(u->rstick_chk, u->s->input.mode == INMODE_KBMOUSE);

    g_timeout_add(500, status_tick, u);
    g_timeout_add(100, viz_tick, u);
    g_timeout_add(33, camera_preview_tick, u);

    /* WUP_START_VISIBLE: display the settings window on the FIRST launch.
     * The titlebar X and WM_DELETE_WINDOW still hide it to the system tray.
     * The tray icon can still present the window again afterwards.
     */
    gtk_widget_show_all(u->window);
    gtk_window_present(GTK_WINDOW(u->window));
    return u;
}

void ui_free(ui_t *u) {
    if (!u) return;
    if (u->save_id) g_source_remove(u->save_id);
    if (u->themes) g_ptr_array_unref(u->themes);
    if (u->i18n) wup_i18n_free(u->i18n);
    if (u->theme_css) {
        GdkScreen *screen = gdk_screen_get_default();
        if (screen)
            gtk_style_context_remove_provider_for_screen(
                screen, GTK_STYLE_PROVIDER(u->theme_css));
        g_object_unref(u->theme_css);
    }
    free(u);
}
