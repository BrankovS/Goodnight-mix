/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "plugin.h"

#define DATA_DIR PLUGIN_APPS_DATA_DIR "/goodnight-mix"
#define SETTINGS_FILE DATA_DIR "/settings"
#define CATALOG_FILE DATA_DIR "/catalog.tmp"
#define MAX_MINUTES 240
#define MAX_QUEUE 512
#define MAX_VALUE_ROWS 512
#define REFRESH_TICKS MAX(1, HZ / 10)

enum source_kind { ANY_MUSIC, SOURCE_GENRE, SOURCE_PLAYLIST, SOURCE_ARTIST,
                   SOURCE_ALBUM, SOURCE_YEARS, SOURCE_COUNT };
enum appearance { NIGHT, AMBER, MOONLIGHT, THEME_COUNT };
enum player_view { NOW_PLAYING, STANDARD_LIST, RADIO_STYLE, VIEW_COUNT };
static const char *const source_names[] = {"Any music", "Genre", "Playlist",
                                           "Artist", "Album", "Year range"};
static const char *const view_names[] = {"Rockbox Now Playing", "Standard Rockbox list",
                                         "Radio style"};
#ifdef HAVE_LCD_COLOR
static const char *const theme_names[] = {"Night", "Amber", "Moonlight"};
static const unsigned int player_colors[THEME_COUNT][3] = {
    {LCD_RGBPACK(10, 15, 25), LCD_RGBPACK(231, 236, 249), LCD_RGBPACK(157, 181, 244)},
    {LCD_RGBPACK(24, 13, 5), LCD_RGBPACK(255, 236, 205), LCD_RGBPACK(255, 192, 106)},
    {LCD_RGBPACK(7, 24, 27), LCD_RGBPACK(220, 247, 245), LCD_RGBPACK(114, 223, 215)},
};
#endif

struct preferences {
    int minutes;
    enum source_kind source;
    enum appearance theme;
    enum player_view view;
    bool shuffle;
    uint16_t from, to;
    char value[TAGCACHE_BUFSZ];
};
static struct preferences prefs = { .minutes = 20, .shuffle = true };

struct candidate {
    uint32_t offset;
    unsigned long duration;
};
struct planned_track {
    uint16_t entry;
    char name[80];
};

static struct candidate *pool;
static size_t pool_bytes;
static unsigned int capacity, pool_count, pool_cursor, eligible;
static int catalog = -1;
static uint32_t catalog_end;
static struct tagcache_search search;
static struct mp3entry probe;
static struct planned_track queue[MAX_QUEUE];
static unsigned int planned_count;
static uint64_t queue_ms;
static uint32_t rng;
static bool usb, quitting, settings_dirty, repeat_override;
static int saved_repeat, scan_action;
static const char *scan_error;
static long scan_poll;
static unsigned int playlist_seen;
static char filename[MAX_PATH];
static const char *const player_lists[] = {"track-a.m3u8", "track-b.m3u8"};

static unsigned int choose(unsigned int count)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng % count;
}

static const char *path_name(const char *path)
{
    const char *separator = rb->strrchr(path, '/');
    return separator ? separator + 1 : path;
}

static void format_duration(char *out, size_t size, uint64_t ms)
{
    unsigned long seconds = ms / 1000;
    rb->snprintf(out, size, "%lu:%02lu", seconds / 60, seconds % 60);
}

static bool valid_path(const char *path)
{
    return path[0] == '/' && rb->strlen(path) < MAX_PATH &&
           !rb->strchr(path, '\n') && !rb->strchr(path, '\r');
}

static bool playlist_path(const char *path)
{
    const char *ext = rb->strrchr(path, '.');
    return ext && (!rb->strcasecmp(ext, ".m3u") || !rb->strcasecmp(ext, ".m3u8"));
}

static bool valid_bounds(unsigned int from, unsigned int to)
{
    return from <= 9999 && to <= 9999 && (!from || !to || from <= to);
}

static void load_settings(void)
{
    uint8_t header[13];
    int fd = rb->open(SETTINGS_FILE, O_RDONLY);
    if (fd < 0)
        return;
    char value[sizeof(prefs.value)];
    bool valid = rb->read(fd, header, sizeof(header)) == sizeof(header) &&
                 rb->read(fd, value, sizeof(value)) == sizeof(value) &&
                 rb->memchr(value, '\0', sizeof(value)) && !rb->memcmp(header, "GNM1", 4);
    uint8_t view = NOW_PLAYING;
    if (valid && rb->read(fd, &view, sizeof(view)) != sizeof(view))
        view = NOW_PLAYING; /* v1.0 settings end after the source value */
    rb->close(fd);
    if (!valid)
        return;
    int minutes = header[4] | (header[5] << 8);
    unsigned int from = header[9] | (header[10] << 8);
    unsigned int to = header[11] | (header[12] << 8);
    if (minutes < 1 || minutes > MAX_MINUTES || header[6] >= SOURCE_COUNT ||
        header[7] > 1 || header[8] >= THEME_COUNT || !valid_bounds(from, to))
        return;
    if (header[6] == SOURCE_PLAYLIST && (!valid_path(value) || !playlist_path(value)))
        return;
    if ((header[6] == SOURCE_GENRE || header[6] == SOURCE_ARTIST || header[6] == SOURCE_ALBUM) &&
        !value[0])
        return;
    prefs.minutes = minutes;
    prefs.source = header[6];
    prefs.shuffle = header[7];
    prefs.theme = header[8];
    prefs.view = view < VIEW_COUNT ? view : NOW_PLAYING;
    prefs.from = from;
    prefs.to = to;
    rb->strlcpy(prefs.value, value, sizeof(prefs.value));
}

static bool save_settings(void)
{
    if (!settings_dirty)
        return true;
    uint8_t header[] = {'G','N','M','1', prefs.minutes, prefs.minutes >> 8, prefs.source,
                        prefs.shuffle, prefs.theme, prefs.from, prefs.from >> 8,
                        prefs.to, prefs.to >> 8};
    uint8_t view = prefs.view;
    int fd = rb->open(SETTINGS_FILE ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    bool ok = false;
    if (fd >= 0)
    {
        ok = rb->write(fd, header, sizeof(header)) == sizeof(header) &&
             rb->write(fd, prefs.value, sizeof(prefs.value)) == sizeof(prefs.value) &&
             rb->write(fd, &view, sizeof(view)) == sizeof(view);
        if (rb->close(fd) < 0)
            ok = false;
    }
    if (ok && rb->rename(SETTINGS_FILE ".tmp", SETTINGS_FILE) == 0)
    {
        settings_dirty = false;
        return true;
    }
    rb->remove(SETTINGS_FILE ".tmp");
    return false;
}

static void close_catalog(void)
{
    if (catalog >= 0)
    {
        rb->close(catalog);
        catalog = -1;
        rb->remove(CATALOG_FILE);
    }
}

static void release_player(bool stop)
{
    if (!repeat_override)
        return;
    if (stop)
        rb->audio_stop();
    if (rb->global_settings->repeat_mode == REPEAT_OFF)
        rb->global_settings->repeat_mode = saved_repeat;
    repeat_override = false;
}

static void cleanup(void *unused)
{
    (void)unused;
    release_player(true);
    close_catalog();
    save_settings();
}

static void system_event(int action)
{
    int result = rb->default_event_handler_ex(action, cleanup, NULL);
    if (result == SYS_USB_CONNECTED)
        usb = true;
    if (action == SYS_POWEROFF || action == SYS_REBOOT)
        quitting = true;
}

static int list_action(int action, struct gui_synclist *list)
{
    (void)list;
    if (action == ACTION_STD_MENU)
        return ACTION_STD_CANCEL;
    if (action == SYS_USB_CONNECTED || action == SYS_POWEROFF || action == SYS_REBOOT)
    {
        system_event(action);
        return ACTION_STD_CANCEL;
    }
    return action;
}

static const char *row_text(int row, void *data, char *line, size_t size)
{
    (void)line;
    (void)size;
    return ((const char *const *)data)[row];
}

static int show_list(char *title, int count,
                     const char *(*row)(int, void *, char *, size_t), void *data, int selected)
{
    struct simplelist_info info;
    rb->simplelist_info_init(&info, title, count, data);
    info.get_name = row;
    info.action_callback = list_action;
    info.selection = selected;
    if (rb->simplelist_show_list(&info))
    {
        usb = true;
        cleanup(NULL);
    }
    return usb || quitting ? -1 : info.selection;
}

static int choose_list(char *title, const char *const *rows, int count, int selected)
{
    return show_list(title, count, row_text, (void *)rows, selected);
}

static int poll_scan(void)
{
    long now = *rb->current_tick;
    if (TIME_BEFORE(now, scan_poll))
        return ACTION_NONE;
    scan_poll = now + REFRESH_TICKS;
    rb->yield();
    int action = rb->get_action(CONTEXT_LIST, TIMEOUT_NOBLOCK);
    if (action == ACTION_STD_MENU || action == ACTION_STD_CANCEL ||
        action == SYS_USB_CONNECTED || action == SYS_POWEROFF || action == SYS_REBOOT)
        return action;
    return ACTION_NONE;
}

static bool scan_cancelled(void)
{
    if (IS_SYSEVENT(scan_action))
        system_event(scan_action);
    return scan_action || usb || quitting;
}

static int tag_for_source(enum source_kind source)
{
    switch (source)
    {
    case SOURCE_GENRE: return tag_genre;
    case SOURCE_ARTIST: return tag_artist;
    case SOURCE_ALBUM: return tag_album;
    default: return -1;
    }
}

static bool matching_track(int tag, char *scratch)
{
    if (tag >= 0)
        return rb->tagcache_retrieve(&search, search.idx_id, tag, scratch, TAGCACHE_BUFSZ) &&
               !rb->strcasecmp(scratch, prefs.value);
    if (prefs.source == SOURCE_YEARS && (prefs.from || prefs.to))
    {
        long year = rb->tagcache_get_numeric(&search, tag_year);
        return year > 0 && (!prefs.from || year >= prefs.from) && (!prefs.to || year <= prefs.to);
    }
    return true;
}

static bool add_candidate(const char *path)
{
    if (!valid_path(path))
        return true;

    ++eligible;
    unsigned int slot = pool_count < capacity ? pool_count : prefs.shuffle ? choose(eligible) : capacity;
    if (slot >= capacity)
        return true;
    size_t size = rb->strlen(path) + 1;
    if (rb->write(catalog, path, size) != (ssize_t)size)
    {
        scan_error = "Could not write music index";
        return false;
    }
    pool[slot] = (struct candidate){ .offset = catalog_end };
    catalog_end += size;
    if (slot == pool_count)
        ++pool_count;
    return true;
}

static void scan_database(void)
{
    if (!rb->tagcache_get_stat()->ready || !rb->tagcache_search(&search, tag_filename))
    {
        rb->tagcache_search_finish(&search);
        scan_error = "Initialize the Rockbox Database first";
        return;
    }
    char path[TAGCACHE_BUFSZ], tag_value[TAGCACHE_BUFSZ];
    int tag = tag_for_source(prefs.source);
    while (rb->tagcache_get_next(&search, path, sizeof(path)))
    {
        scan_action = poll_scan();
        if (scan_action || (matching_track(tag, tag_value) && !add_candidate(path)))
            break;
    }
    rb->tagcache_search_finish(&search);
}

static bool visit_playlist(const char *path)
{
    scan_action = poll_scan();
    if (scan_action)
        return false;
    ++playlist_seen;
    if ((rb->filetype_get_attr(path) & FILE_ATTR_MASK) != FILE_ATTR_AUDIO)
        return true;
    return add_candidate(path);
}

static void scan_playlist(void)
{
    int fd = rb->open_utf8(prefs.value, O_RDONLY);
    if (fd < 0)
    {
        scan_error = "Could not open the selected playlist";
        return;
    }
    /* Verify every entry was visited. Rockbox's iterator can return success
       when its progress screen cancels before the last path. */
    char line[MAX_PATH + 1];
    unsigned int count = 0;
    int length;
    while ((length = rb->read_line(fd, line, sizeof(line))) > 0)
    {
        scan_action = poll_scan();
        if (scan_action)
            break;
        if (rb->strlen(line) == sizeof(line) - 1)
        {
            length = -1;
            break;
        }
        count += line[0] && line[0] != '#';
    }
    rb->close(fd);
    if (scan_action)
        return;
    if (length < 0)
    {
        scan_error = "Playlist has a long or unreadable line";
        return;
    }
    playlist_seen = 0;
    if (count && (!rb->playlist_entries_iterate(prefs.value, NULL, visit_playlist) || playlist_seen != count) &&
        !scan_error && !scan_action)
        scan_error = "Playlist scan stopped before the end";
}

static bool read_path(unsigned int entry)
{
    off_t offset = pool[entry].offset;
    if (rb->lseek(catalog, offset, SEEK_SET) != offset)
        return false;
    ssize_t size = rb->read(catalog, filename, sizeof(filename));
    return size > 0 && rb->memchr(filename, '\0', size) && valid_path(filename);
}

static bool append_track(void)
{
    unsigned int entry = pool_cursor;
    if (prefs.shuffle)
    {
        unsigned int next = pool_cursor + choose(pool_count - pool_cursor);
        struct candidate temp = pool[entry];
        pool[entry] = pool[next];
        pool[next] = temp;
    }
    ++pool_cursor;
    if (!read_path(entry))
        return false;
    int fd = rb->open(filename, O_RDONLY);
    if (fd < 0)
        return false;
    bool ok = rb->get_metadata(&probe, fd, filename);
    rb->close(fd);
    if (!ok || !probe.length)
        return false;
    struct planned_track *track = &queue[planned_count++];
    pool[entry].duration = probe.length;
    track->entry = entry;
    const char *title = probe.title && *probe.title ? probe.title : path_name(filename);
    if (probe.artist && *probe.artist)
        rb->snprintf(track->name, sizeof(track->name), "%s - %s", title, probe.artist);
    else
        rb->strlcpy(track->name, title, sizeof(track->name));
    queue_ms += probe.length;
    return true;
}

static const char *build_queue(void)
{
    close_catalog();
    catalog = rb->open(CATALOG_FILE, O_RDWR | O_CREAT | O_TRUNC, 0666);
    if (catalog < 0)
        return "Could not create music index";
    pool_count = pool_cursor = eligible = catalog_end = planned_count = 0;
    queue_ms = 0;
    scan_action = ACTION_NONE;
    scan_error = NULL;
    scan_poll = *rb->current_tick;
    rb->splash(0, "Finding music…");
    if (prefs.source == SOURCE_PLAYLIST)
        scan_playlist();
    else
        scan_database();
    if (scan_cancelled())
        return NULL;
    if (scan_error)
        return scan_error;

    uint64_t target = (uint64_t)prefs.minutes * 60000;
    rb->splash(0, "Building the queue…");
    while (pool_cursor < pool_count && planned_count < MAX_QUEUE && queue_ms < target)
    {
        scan_action = poll_scan();
        if (scan_action)
            break;
        append_track();
    }
    if (scan_cancelled())
        return NULL;
    if (!planned_count)
        return "No playable tracks matched";
    unsigned int first_pass = planned_count;
    while (queue_ms < target && planned_count < MAX_QUEUE)
    {
        const struct planned_track *track = &queue[planned_count % first_pass];
        queue_ms += pool[track->entry].duration;
        queue[planned_count++] = *track;
    }
    if (queue_ms < target)
        return "More than 512 tracks needed. Try a shorter timer.";
    return NULL;
}

static bool write_entry(int fd, const char *path)
{
    size_t size = rb->strlen(path);
    return rb->write(fd, path, size) == (ssize_t)size && rb->write(fd, "\n", 1) == 1;
}

static void save_playlist(void)
{
    const char *directory = (const char *)rb->global_settings->playlist_catalog_dir;
    if (!valid_path(directory))
        directory = PLAYLIST_CATALOG_DEFAULT_DIR;
    rb->mkdir(directory);
    char path[MAX_PATH], temp[MAX_PATH];
    const char *divider = directory[rb->strlen(directory) - 1] == '/' ? "" : "/";
    if (rb->snprintf(temp, sizeof(temp), "%s%s.goodnight-mix.tmp", directory, divider) >= (int)sizeof(temp))
    {
        rb->splash(HZ, "Playlist folder path too long");
        return;
    }
    int number;
    for (number = 1; number <= 999; ++number)
    {
        int length = rb->snprintf(path, sizeof(path), "%s%sGoodnight Mix %02d.m3u8", directory, divider, number);
        if (length >= (int)sizeof(path))
        {
            rb->splash(HZ, "Playlist folder path too long");
            return;
        }
        if (!rb->file_exists(path) && !rb->dir_exists(path))
            break;
    }
    if (number > 999)
    {
        rb->splash(HZ, "No free Goodnight Mix playlist name");
        return;
    }
    int fd = rb->open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
    {
        rb->splash(HZ, "Could not create playlist");
        return;
    }
    bool ok = true;
    for (unsigned int i = 0; i < planned_count && ok; ++i)
        ok = read_path(queue[i].entry) && write_entry(fd, filename);
    if (rb->close(fd) < 0)
        ok = false;
    if (ok && rb->rename(temp, path) == 0)
        rb->splashf(2 * HZ, "Saved %s", path);
    else
    {
        rb->remove(temp);
        rb->splash(HZ, "Could not save playlist");
    }
}

static char *tag_storage;
static unsigned int tag_offsets[MAX_VALUE_ROWS];

static int compare_tag_offsets(const void *left, const void *right)
{
    unsigned int a = *(const unsigned int *)left, b = *(const unsigned int *)right;
    return rb->strcasecmp(tag_storage + a, tag_storage + b);
}

static const char *tag_row(int row, void *data, char *line, size_t size)
{
    (void)data;
    (void)line;
    (void)size;
    return row == 0 ? "Type a name…" : tag_storage + tag_offsets[row - 1];
}

static bool choose_tag(enum source_kind source, char *value)
{
    tag_storage = (char *)pool;
    size_t written = 0;
    unsigned int count = 0;
    int tag = tag_for_source(source);
    char name[TAGCACHE_BUFSZ];
    scan_action = ACTION_NONE;
    scan_poll = *rb->current_tick;

    if (rb->tagcache_get_stat()->ready)
    {
        if (rb->tagcache_search(&search, tag))
        {
            rb->splash(0, "Reading Database tags…");
            while (count < MAX_VALUE_ROWS && rb->tagcache_get_next(&search, name, sizeof(name)))
            {
                scan_action = poll_scan();
                if (scan_action)
                    break;
                size_t size = rb->strlen(name) + 1;
                if (size == 1 || !rb->strcasecmp(name, "<Untagged>"))
                    continue;
                if (size > pool_bytes - written)
                    break;
                tag_offsets[count++] = written;
                rb->memcpy(tag_storage + written, name, size);
                written += size;
            }
        }
        rb->tagcache_search_finish(&search);
    }
    if (scan_cancelled())
        return false;
    rb->qsort(tag_offsets, count, sizeof(tag_offsets[0]), compare_tag_offsets);
    unsigned int unique = 0;
    for (unsigned int i = 0; i < count; ++i)
        if (!unique || compare_tag_offsets(&tag_offsets[i], &tag_offsets[unique - 1]))
            tag_offsets[unique++] = tag_offsets[i];

    int focus = 0;
    for (unsigned int i = 0; i < unique && prefs.source == source; ++i)
        if (!rb->strcasecmp(tag_storage + tag_offsets[i], prefs.value))
        {
            focus = i + 1;
            break;
        }
    char heading[16];
    rb->strlcpy(heading, source_names[source], sizeof(heading));
    int row = show_list(heading, unique + 1, tag_row, NULL, focus);
    if (row < 0)
        return false;
    if (row == 0)
    {
        if (prefs.source == source)
            rb->strlcpy(value, prefs.value, TAGCACHE_BUFSZ);
        if (rb->kbd_input(value, TAGCACHE_BUFSZ, NULL) != 0)
            return false;
        if (!value[0])
        {
            rb->splash(HZ, "Enter a tag or choose Any music");
            return false;
        }
    }
    else
        rb->strlcpy(value, tag_storage + tag_offsets[row - 1], TAGCACHE_BUFSZ);
    return true;
}

static bool choose_playlist(char *path)
{
    struct browse_context browse = {
        .dirfilter = SHOW_PLAYLIST,
        .flags = BROWSE_SELECTONLY | BROWSE_NO_CONTEXT_MENU | BROWSE_DIRFILTER,
        .title = "Choose playlist",
        .icon = Icon_Playlist,
        .root = "/",
        .buf = path,
        .bufsize = MAX_PATH,
    };
    rb->rockbox_browse(&browse);
    return (browse.flags & BROWSE_SELECTED) && valid_path(path) && playlist_path(path);
}

static bool enter_year(const char *heading, uint16_t *value)
{
    static unsigned short digits[] = {5,'0','1','2','3','4',5,'5','6','7','8','9',0xFEFF};
    char text[5] = "";
    if (*value)
        rb->snprintf(text, sizeof(text), "%u", (unsigned int)*value);
    rb->splash(HZ, heading);
    if (rb->kbd_input(text, sizeof(text), digits) != 0)
        return false;
    unsigned int year = 0;
    for (const char *p = text; *p; ++p)
    {
        if (*p < '0' || *p > '9')
            return false;
        year = year * 10 + (*p - '0');
    }
    *value = year;
    return true;
}

static void choose_source(void)
{
    int choice = choose_list("Music source", source_names, ARRAYLEN(source_names), prefs.source);
    if (choice < 0)
        return;
    char value[TAGCACHE_BUFSZ] = "";
    uint16_t from = prefs.from, to = prefs.to;
    if (choice == SOURCE_PLAYLIST && !choose_playlist(value))
        return;
    if (tag_for_source(choice) >= 0 && !choose_tag(choice, value))
        return;
    if (choice == SOURCE_YEARS)
    {
        if (!enter_year("From year (blank is any)", &from) ||
            !enter_year("To year (blank is any)", &to))
            return;
        if (!valid_bounds(from, to))
        {
            rb->splash(HZ, "From year must come before To year");
            return;
        }
    }
    prefs.source = choice;
    prefs.from = from;
    prefs.to = to;
    rb->strlcpy(prefs.value, value, sizeof(prefs.value));
    settings_dirty = true;
}

enum setup_row { EDIT_TIME, EDIT_SOURCE, EDIT_SHUFFLE, BUILD_QUEUE, EDIT_VIEW,
#ifdef HAVE_LCD_COLOR
                 EDIT_THEME,
#endif
                 LEAVE_APP, SETUP_COUNT };

static const char *setup_row_text(int row, void *data, char *line, size_t size)
{
    (void)data;
    switch (row)
    {
    case EDIT_TIME:
        rb->snprintf(line, size, "Minimum time: %d min", prefs.minutes);
        return line;
    case EDIT_SOURCE:
        if (prefs.source == SOURCE_YEARS)
        {
            char from[6] = "Any", to[6] = "Any";
            if (prefs.from)
                rb->snprintf(from, sizeof(from), "%u", (unsigned)prefs.from);
            if (prefs.to)
                rb->snprintf(to, sizeof(to), "%u", (unsigned)prefs.to);
            rb->snprintf(line, size, "Years: %s to %s", from, to);
        }
        else if (prefs.source == ANY_MUSIC)
            rb->strlcpy(line, "Source: Any music", size);
        else
            rb->snprintf(line, size, "%s: %s", source_names[prefs.source],
                         prefs.source == SOURCE_PLAYLIST ? path_name(prefs.value) : prefs.value);
        return line;
    case EDIT_SHUFFLE: return prefs.shuffle ? "Shuffle: On" : "Shuffle: Off";
    case BUILD_QUEUE: return "Build and preview queue";
    case EDIT_VIEW:
        rb->snprintf(line, size, "Player view: %s", view_names[prefs.view]);
        return line;
#ifdef HAVE_LCD_COLOR
    case EDIT_THEME:
        rb->snprintf(line, size, "Radio theme: %s", theme_names[prefs.theme]);
        return line;
#endif
    default: return "Exit";
    }
}

enum review_row { START_MIX, SAVE_MIX, REBUILD_MIX, FIRST_TRACK };

static const char *review_row_text(int row, void *data, char *line, size_t size)
{
    (void)data;
    switch (row)
    {
    case START_MIX: return "Accept and play";
    case SAVE_MIX: return "Save as playlist";
    case REBUILD_MIX: return "Build another queue";
    default:
    {
        const struct planned_track *track = &queue[row - FIRST_TRACK];
        char time[15];
        format_duration(time, sizeof(time), pool[track->entry].duration);
        rb->snprintf(line, size, "%d. %s  [%s]", row - FIRST_TRACK + 1, track->name, time);
        return line;
    }
    }
}

/* Only count intervals bracketed by observed, unpaused music. Loading,
   buffering between songs and time spent in a paused menu cannot eat the timer. */
struct listening_clock {
    uint32_t elapsed, previous;
    bool running;
};

static void observe_clock(struct listening_clock *clock, uint32_t now, bool heard)
{
    if (clock->running && heard)
        clock->elapsed += now - clock->previous;
    clock->previous = now;
    clock->running = heard;
}

struct media_clock {
    uint32_t elapsed, previous_sample, previous_tick;
    int position;
    bool running;
};

static void observe_media_clock(struct media_clock *clock, uint32_t now, int position,
                                uint32_t sample, bool heard)
{
    if (heard && clock->running && position == clock->position &&
        sample == clock->previous_sample)
        return;
    if (heard && clock->running && position == clock->position &&
        sample > clock->previous_sample)
    {
        uint32_t step = sample - clock->previous_sample;
        uint64_t interval = (uint64_t)(now - clock->previous_tick) * 1000 / HZ;
        /* PCM position can update in chunks. Ignore seek jumps, and don't
           let a stalled audio stream spend the timer. */
        if (step <= interval + 500)
            clock->elapsed += step;
    }
    clock->position = position;
    clock->running = heard;
    clock->previous_sample = sample;
    clock->previous_tick = now;
}

static uint32_t heard_ms(const struct listening_clock *clock, const struct media_clock *media)
{
    return MIN((uint64_t)clock->elapsed * 1000 / HZ, media->elapsed);
}

static bool start_track(unsigned int index)
{
    if (!read_path(queue[index].entry) || !rb->file_exists(filename))
        return false;
    const char *list = !rb->strcmp(rb->playlist_get_current()->filename, DATA_DIR "/track-a.m3u8") ?
                       player_lists[1] : player_lists[0];
    char path[MAX_PATH];
    rb->snprintf(path, sizeof(path), DATA_DIR "/%s", list);
    int fd = rb->open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return false;
    bool valid = write_entry(fd, filename);
    if (rb->close(fd) < 0)
        valid = false;
    if (!valid)
    {
        rb->remove(path);
        return false;
    }

    /* No following track is eligible until the timer decides it is needed. */
    if (!repeat_override)
    {
        saved_repeat = rb->global_settings->repeat_mode;
        rb->global_settings->repeat_mode = REPEAT_OFF;
        repeat_override = true;
    }
    if (rb->playlist_create(DATA_DIR, list) < 0 || rb->playlist_amount() != 1)
        return false;
    rb->playlist_start(0, 0, 0);
    return true;
}

/* Stock Now Playing leaves when audio stops. Give Rockbox one buffered
   successor on non-final songs so normal track changes keep the WPS open. */
#define RESIDENT_EXIT MAKE_SYS_EVENT(SYS_EVENT_CLS_PRIVATE, 0x47)
static uintptr_t resident_stack[8192 / sizeof(uintptr_t)];
static struct event_queue resident_events;
static unsigned int resident_thread;
static struct {
    struct listening_clock clock;
    struct media_clock media;
    unsigned int target, next, prefetched, amount, failures;
    long start_deadline, restart_at;
    volatile bool active, restarting;
    bool seen, trimmed;
    char playlist[MAX_PATH];
    char kept_track[MAX_PATH];
} resident;

static bool resident_owns_playlist(const struct mp3entry *track)
{
    if (rb->strcmp(resident.playlist, rb->playlist_get_current()->filename) ||
        rb->playlist_amount() != (int)resident.amount)
        return false;
    return !resident.trimmed || !track || !rb->strcmp(resident.kept_track, track->path);
}

static void end_resident_mix(bool stop)
{
    if (!resident.active)
        return;
    const struct mp3entry *track = rb->audio_current_track();
    release_player(stop && resident_owns_playlist(track));
    close_catalog();
    resident.active = false;
}

static unsigned int take_next_slot(void)
{
    unsigned int slot = resident.next;
    resident.next = (slot + 1) % planned_count;
    return slot;
}

static bool start_resident_track(void)
{
    while (resident.failures < planned_count)
    {
        if (start_track(take_next_slot()))
        {
            rb->strlcpy(resident.playlist, rb->playlist_get_current()->filename,
                        sizeof(resident.playlist));
            resident.amount = 1;
            resident.trimmed = resident.seen = resident.clock.running = false;
            resident.media.running = false;
            resident.restarting = false;
            resident.start_deadline = *rb->current_tick + 8 * HZ;
            return true;
        }
        ++resident.failures;
    }
    return false;
}

static void prefetch_resident_track(void)
{
    for (unsigned int attempt = 0; attempt < planned_count; ++attempt)
    {
        unsigned int slot = take_next_slot();
        if (!read_path(queue[slot].entry) || !rb->file_exists(filename))
            continue;
        if (rb->playlist_insert_track(NULL, filename, PLAYLIST_INSERT_LAST, false, true) < 0)
        {
            resident.next = slot;
            break;
        }
        resident.prefetched = slot;
        ++resident.amount;
        rb->audio_flush_and_reload_tracks();
        break;
    }
}

static void poll_resident_mix(void)
{
    long now = *rb->current_tick;
    int status = rb->audio_status();
    bool paused = status & AUDIO_STATUS_PAUSE;
    const struct mp3entry *track = status & AUDIO_STATUS_PLAY ? rb->audio_current_track() : NULL;
    uint32_t sample = track ? track->elapsed : 0;
    int position = track ? rb->playlist_get_display_index() : 0;
    bool heard = sample && !paused;
    observe_clock(&resident.clock, (uint32_t)now, heard);
    observe_media_clock(&resident.media, (uint32_t)now, position, sample, heard);
    uint32_t elapsed = heard_ms(&resident.clock, &resident.media);
    if (!track && !(status & AUDIO_STATUS_PLAY))
    {
        if (!resident.seen && TIME_BEFORE(now, resident.start_deadline))
            return;
        /* Rockbox clears the resume position on natural end of playlist.
           An explicit Stop saves it, even with an automatic transition pending. */
        if (rb->global_status->resume_index >= 0 ||
            rb->strcmp(resident.playlist, rb->playlist_get_current()->filename) ||
            elapsed >= resident.target)
        {
            end_resident_mix(false);
            return;
        }
        /* Stock WPS issues its own Stop when closing after it sees EOF.
           Let it finish leaving before starting a replacement playlist. */
        if (!resident.restarting)
        {
            resident.restarting = true;
            resident.restart_at = now + HZ;
            if (!resident.seen)
                ++resident.failures;
        }
        else if (!TIME_BEFORE(now, resident.restart_at) && !start_resident_track())
            end_resident_mix(false);
        return;
    }
    if (!resident_owns_playlist(track) || rb->global_settings->repeat_mode != REPEAT_OFF)
    {
        end_resident_mix(false);
        return;
    }
    if (!sample)
    {
        if (!resident.seen && !paused && TIME_AFTER(now, resident.start_deadline))
            end_resident_mix(true);
        return;
    }
    resident.seen = true;
    resident.failures = 0;
    if (resident.trimmed || paused || !track->length)
        return;

    uint32_t left = track->length - MIN(sample, track->length);
    uint32_t required = resident.target - MIN(elapsed, resident.target);
    if (position == (int)resident.amount)
    {
        /* Buffer early enough for disk spin-up. A tight timer boundary is
           handled at natural EOF instead of risking an extra audible song. */
        if (left <= 12000 && left > 500 && required > left + 1000)
            prefetch_resident_track();
    }
    else if (position > 0 && required <= left)
    {
        /* A rewind can turn an earlier song into the final song. Keep that
           song playing and discard any prepared successor. */
        rb->strlcpy(resident.kept_track, track->path, sizeof(resident.kept_track));
        if (rb->playlist_remove_all_tracks(NULL) == 0)
        {
            resident.next = resident.prefetched;
            resident.amount = 1;
            resident.trimmed = true;
            rb->strlcpy(resident.playlist, rb->playlist_get_current()->filename,
                        sizeof(resident.playlist));
            rb->audio_flush_and_reload_tracks();
        }
    }
}

static void resident_loop(void)
{
    struct queue_event event;
    for (;;)
    {
        rb->queue_wait_w_tmo(&resident_events, &event, resident.active ? MAX(1, HZ / 20) : TIMEOUT_BLOCK);
        switch (event.id)
        {
        case RESIDENT_EXIT:
            end_resident_mix(true);
            return;
        case SYS_USB_CONNECTED:
            end_resident_mix(false);
#ifdef HAVE_USBSTACK
            rb->usb_acknowledge(SYS_USB_CONNECTED_ACK);
#endif
            break;
        case SYS_POWEROFF:
        case SYS_REBOOT:
            end_resident_mix(false);
            break;
        case SYS_TIMEOUT:
            if (resident.active)
                poll_resident_mix();
            break;
        }
    }
}

static int exit_resident(bool reenter)
{
    /* When Files opened the plugin, stock WPS can return through Rockbox's
       plugin launcher at EOF. That visit must not kill a pending continuation. */
    if (reenter && resident.active &&
        (resident.restarting ||
         (!rb->audio_status() && rb->global_status->resume_index < 0)))
        return PLUGIN_TSR_CONTINUE;
    rb->queue_post(&resident_events, RESIDENT_EXIT, 0);
    rb->thread_wait(resident_thread);
    rb->queue_delete(&resident_events);
    return reenter ? PLUGIN_TSR_SUSPEND : PLUGIN_TSR_TERMINATE;
}

static bool open_now_playing(void)
{
    resident.target = prefs.minutes * 60000u;
    if (!start_resident_track())
    {
        release_player(true);
        return false;
    }
    resident.active = true;
    rb->queue_init(&resident_events, true);
    resident_thread = rb->create_thread(resident_loop, resident_stack, sizeof(resident_stack),
                                        0, "Goodnight Mix" IF_PRIO(, PRIORITY_BACKGROUND)
                                        IF_COP(, CPU));
    if (!resident_thread)
    {
        rb->queue_delete(&resident_events);
        resident.active = false;
        release_player(true);
        return false;
    }
    rb->plugin_tsr(exit_resident);
    return true;
}

static void player_status(char *out, size_t size, uint32_t elapsed,
                          unsigned int target, bool paused)
{
    if (paused)
        rb->strlcpy(out, "Paused", size);
    else if (elapsed >= target)
        rb->strlcpy(out, "Finishing this song", size);
    else
    {
        char remaining[20];
        uint32_t ms = target - elapsed + 999;
        format_duration(remaining, sizeof(remaining), ms);
        rb->snprintf(out, size, "Minimum left %s", remaining);
    }
}

struct standard_player {
    struct gui_synclist list;
    char status[44], title[80], artist[80];
    bool paused;
};

static const char *standard_player_row(int row, void *data, char *line, size_t size)
{
    const struct standard_player *player = data;
    switch (row)
    {
    case 0: return player->paused ? "Resume" : "Pause";
    case 1: return "Stop mix";
    case 2: return player->status;
    case 3: return player->title;
    default:
        rb->strlcpy(line, player->artist, size);
        return line;
    }
}

static void draw_standard_player(struct standard_player *player,
                                 uint32_t elapsed, unsigned int target,
                                 unsigned int index, const struct mp3entry *track, bool paused)
{
    player->paused = paused;
    player_status(player->status, sizeof(player->status), elapsed, target, paused);
    rb->strlcpy(player->title, track && track->title && *track->title ? track->title : queue[index].name,
                sizeof(player->title));
    rb->strlcpy(player->artist, track && track->artist ? track->artist : "", sizeof(player->artist));
    int rows = player->artist[0] ? 5 : 4;
    if (rows != rb->gui_synclist_get_nb_items(&player->list))
    {
        rb->gui_synclist_set_nb_items(&player->list, rows);
        if (rb->gui_synclist_get_sel_pos(&player->list) >= rows)
            rb->gui_synclist_select_item(&player->list, rows - 1);
    }
    rb->gui_synclist_draw(&player->list);
}

static void draw_player(uint32_t elapsed, unsigned int target, unsigned int index,
                        const struct mp3entry *track, bool paused)
{
    struct screen *display = rb->screens[SCREEN_MAIN];
    struct viewport view;
    rb->viewport_set_defaults(&view, SCREEN_MAIN);
    view.x = view.y = 0;
    view.width = display->getwidth();
    view.height = display->getheight();
    view.drawmode = DRMODE_SOLID;
    struct viewport *previous = rb->lcd_set_viewport(&view);
#ifdef HAVE_LCD_COLOR
    const unsigned int *colors = player_colors[prefs.theme];
    rb->lcd_set_background(colors[0]);
    rb->lcd_set_foreground(colors[0]);
    rb->lcd_fillrect(0, 0, view.width, view.height);
    rb->lcd_set_foreground(colors[1]);
#else
    rb->lcd_clear_display();
#endif

    int line;
    rb->lcd_getstringsize("M", NULL, &line);
    int margin = MAX(2, view.width / 16);
    bool roomy = view.height >= line * 8;
    int y = roomy ? line : 1;
    int step = roomy ? line + line / 3 : line;
#ifdef HAVE_LCD_COLOR
    rb->lcd_set_foreground(colors[2]);
#endif
    rb->lcd_putsxy(margin, y, "Goodnight Mix");
    if (roomy)
        rb->lcd_hline(margin, view.width - margin - 1, y + line + 2);
    y += roomy ? step * 2 : step;
#ifdef HAVE_LCD_COLOR
    rb->lcd_set_foreground(colors[1]);
#endif
    const char *title = track && track->title && *track->title ? track->title : queue[index].name;
    if (y + line <= view.height)
        rb->lcd_putsxy(margin, y, title);
    if (roomy && track && track->artist && *track->artist)
        rb->lcd_putsxy(margin, y + step, track->artist);

    char status[44];
    player_status(status, sizeof(status), elapsed, target, paused);
    int status_y = roomy ? view.height * 2 / 3 : y + step;
    if (status_y + line <= view.height)
        rb->lcd_putsxy(margin, status_y, status);
    if (roomy)
    {
        int width = view.width - 2 * margin, bar_y = status_y + step + 3;
#ifdef HAVE_LCD_COLOR
        rb->lcd_set_foreground(colors[2]);
#endif
        int needle = margin + (uint64_t)(width - 1) * MIN(elapsed, target) / target;
        rb->lcd_hline(margin, margin + width - 1, bar_y + 4);
        for (int tick = 0; tick <= 12; ++tick)
        {
            int x = margin + (width - 1) * tick / 12;
            rb->lcd_vline(x, bar_y + (tick % 3 ? 2 : 0), bar_y + 4);
        }
        rb->lcd_fillrect(MAX(margin, needle - 1), bar_y - 3, 3, 10);
        rb->lcd_putsxy(margin, view.height - line - 5, "Select: pause   Back: stop");
    }
    rb->lcd_update();
    rb->lcd_set_viewport(previous);
}

static bool stop_requested(bool paused)
{
    if (!paused)
        rb->audio_pause();
    const char *const options[] = {"Keep playing", "Stop mix"};
    bool stop = choose_list("Stop Goodnight Mix?", options, ARRAYLEN(options), 0) == 1;
    if (!stop && !paused && !usb && !quitting)
        rb->audio_resume();
    return stop;
}

static bool play_mix(void)
{
    if (rb->get_sleep_timer() > 0)
    {
        rb->splash(2 * HZ, "Turn off Rockbox's sleep timer first");
        return false;
    }
    if (!rb->warn_on_pl_erase())
        return false;
    if (!save_settings())
        rb->splash(HZ, "Could not save Goodnight Mix settings");
    if (prefs.view == NOW_PLAYING)
    {
        if (open_now_playing())
            return true;
        rb->splash(2 * HZ, "Could not start Goodnight Mix");
        return false;
    }

    const unsigned int target = prefs.minutes * 60000u;
    bool standard = prefs.view == STANDARD_LIST;
    struct standard_player player = {0};
    if (standard)
    {
        rb->gui_synclist_init(&player.list, standard_player_row, &player, false, 1, NULL);
        rb->gui_synclist_set_title(&player.list, "Goodnight Mix", Icon_NOICON);
    }
    struct listening_clock clock = {0};
    struct media_clock media = {0};
    unsigned int index = 0, failures = 0;
    bool finished = false, interrupted = false;
    long redraw = *rb->current_tick;

    while (!usb && !quitting && failures < planned_count)
    {
        if (!start_track(index))
        {
            ++failures;
            index = (index + 1) % planned_count;
            continue;
        }
        bool seen = false;
        long start_deadline = *rb->current_tick + 8 * HZ;
        for (;;)
        {
            long now = *rb->current_tick;
            int status = rb->audio_status();
            bool paused = status & AUDIO_STATUS_PAUSE;
            struct mp3entry *track = status & AUDIO_STATUS_PLAY ? rb->audio_current_track() : NULL;
            if (track && rb->strcmp(track->path, filename))
                track = NULL;
            bool heard = track && track->elapsed && !paused;
            observe_clock(&clock, (uint32_t)now, heard);
            observe_media_clock(&media, (uint32_t)now, index, track ? track->elapsed : 0, heard);
            seen |= heard;

            if (!(status & AUDIO_STATUS_PLAY) && !paused && (seen || TIME_AFTER(now, start_deadline)))
                break;
            if (!seen && !paused && TIME_AFTER(now, start_deadline))
            {
                rb->audio_stop();
                break;
            }
            if (!TIME_BEFORE(now, redraw))
            {
                if (standard)
                    draw_standard_player(&player, heard_ms(&clock, &media), target, index, track, paused);
                else
                    draw_player(heard_ms(&clock, &media), target, index, track, paused);
                redraw = now + (standard ? HZ / 2 : REFRESH_TICKS);
            }
            int action = rb->get_action(standard ? CONTEXT_LIST : CONTEXT_WPS, MAX(1, HZ / 20));
            if (IS_SYSEVENT(action))
            {
                system_event(action);
                if (usb || quitting)
                    break;
            }
            else if (standard && rb->gui_synclist_do_button(&player.list, &action))
                continue;
            else if ((!standard && (action == ACTION_WPS_PLAY || action == ACTION_WPS_BROWSE)) ||
                     (action == ACTION_STD_OK && (!standard || rb->gui_synclist_get_sel_pos(&player.list) == 0)))
            {
                clock.running = false;
                media.running = false;
                if (paused)
                    rb->audio_resume();
                else
                    rb->audio_pause();
            }
            else if (action == ACTION_WPS_MENU || action == ACTION_STD_CANCEL ||
                     action == ACTION_WPS_STOP || action == ACTION_STD_MENU ||
                     (standard && action == ACTION_STD_OK && rb->gui_synclist_get_sel_pos(&player.list) == 1))
            {
                clock.running = false;
                media.running = false;
                if (stop_requested(paused) || usb || quitting)
                {
                    interrupted = true;
                    break;
                }
            }
        }
        clock.running = false;
        media.running = false;
        if (interrupted || usb || quitting)
            break;
        if (heard_ms(&clock, &media) >= target)
        {
            finished = true;
            break;
        }
        failures = seen ? 0 : failures + 1;
        index = (index + 1) % planned_count;
    }

    release_player(!finished);
    if (finished)
        rb->splash(HZ, "Finished the final song");
    else if (!interrupted && !usb && !quitting)
        rb->splash(2 * HZ, "Playback failed before the minimum");
    return false;
}

static bool review_queue(void)
{
    int focus = FIRST_TRACK;
    while (!usb && !quitting)
    {
        const char *error = build_queue();
        if (error || scan_action || usb || quitting)
        {
            if (error && !usb && !quitting)
                rb->splash(2 * HZ, error);
            break;
        }
        char heading[52], estimated[16];
        format_duration(estimated, sizeof(estimated), queue_ms);
        rb->snprintf(heading, sizeof(heading), "%u tracks, %s planned", planned_count, estimated);
        while (!usb && !quitting)
        {
            int choice = show_list(heading, FIRST_TRACK + planned_count, review_row_text, NULL, focus);
            if (choice < 0)
                return false;
            focus = choice;
            if (choice == START_MIX)
            {
                if (play_mix())
                    return true;
            }
            else if (choice == SAVE_MIX)
                save_playlist();
            else if (choice == REBUILD_MIX)
            {
                focus = FIRST_TRACK;
                break;
            }
        }
    }
    return false;
}

enum plugin_status plugin_start(const void *parameter)
{
    (void)parameter;
    pool = rb->plugin_get_buffer(&pool_bytes);
    capacity = MIN(pool_bytes / sizeof(*pool), 65535u);
    if (!pool || !capacity)
    {
        rb->splash(2 * HZ, "Goodnight Mix is out of memory");
        return PLUGIN_ERROR;
    }
    rb->mkdir(PLUGIN_APPS_DATA_DIR);
    rb->mkdir(DATA_DIR);
    load_settings();
    rng = (uint32_t)*rb->current_tick ^ 0x6ab9a341u;
    if (!rng)
        rng = 1;
    FOR_NB_SCREENS(i)
        rb->viewportmanager_theme_enable(i, true, NULL);

    int focus = EDIT_TIME;
    bool now_playing = false;
    while (!usb && !quitting)
    {
        int choice = show_list("Goodnight Mix", SETUP_COUNT, setup_row_text, NULL, focus);
        if (choice < 0 || choice == LEAVE_APP)
            break;
        focus = choice;
        if (choice == EDIT_TIME)
        {
            int minutes = prefs.minutes;
            if (rb->set_int("Minimum time", "min", UNIT_MIN, &minutes, NULL, 1, 1, MAX_MINUTES, NULL))
            {
                usb = true;
                break;
            }
            prefs.minutes = minutes;
            settings_dirty = true;
        }
        else if (choice == EDIT_SOURCE)
            choose_source();
        else if (choice == EDIT_SHUFFLE)
        {
            prefs.shuffle = !prefs.shuffle;
            settings_dirty = true;
        }
        else if (choice == BUILD_QUEUE)
        {
            if (review_queue())
            {
                now_playing = true;
                break;
            }
            close_catalog();
        }
        else if (choice == EDIT_VIEW)
        {
            int view = choose_list("Player view", view_names, ARRAYLEN(view_names), prefs.view);
            if (view >= 0)
            {
                prefs.view = view;
                settings_dirty = true;
            }
        }
#ifdef HAVE_LCD_COLOR
        else if (choice == EDIT_THEME)
        {
            int theme = choose_list("Radio theme", theme_names, ARRAYLEN(theme_names), prefs.theme);
            if (theme >= 0)
            {
                prefs.theme = theme;
                settings_dirty = true;
            }
        }
#endif
    }

    if (!now_playing)
        cleanup(NULL);
    if (!usb && !quitting && settings_dirty)
        rb->splash(HZ, "Could not save Goodnight Mix settings");
    FOR_NB_SCREENS(i)
        rb->viewportmanager_theme_undo(i, false);
    return now_playing ? PLUGIN_GOTO_WPS : (usb ? PLUGIN_USB_CONNECTED : PLUGIN_OK);
}
