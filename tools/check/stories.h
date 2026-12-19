/* What readers do, as they would do it. Each starts on Home with ten books,
 * The Count of Monte Cristo open at page 412 and Dracula before it. */
static size_t stories(void)
{
    size_t n = 0;
    STORY("continue the book being read") { ++n; tap("Continue reading"); opened_book("The Count of Monte Cristo"); }
    STORY("open a recent book") { ++n; struct shown *s = need("Dracula"); if (s) tap_at(s->at.x + 40, s->at.y - 150); opened_book("Dracula"); }
    STORY("a book that was read leads Home") { ++n; struct shown *s = need("Dracula"); if (s) tap_at(s->at.x + 40, s->at.y - 150); opened_book("Dracula"); back_from_book(9); struct shown *d = need("Dracula"); if (d && d->font != UI_BOLD) fail("story", "%s", story); }
    STORY("turn the new books") { ++n; swipe(500, 1100, 500, 500); see("Treasure Island"); struct shown *t = need("New books"); int y = t ? t->at.y + 200 : 900; swipe(800, y, 300, y); gone("Treasure Island"); swipe(300, y, 800, y); see("Treasure Island"); }
    STORY("a shelf turns forward and back by its arrows") { ++n; swipe(500, 1100, 500, 500); struct shown *t = need("New books"); if (!t) return n; struct ui_box on = shelf_turn(t->at.y, true), back = shelf_turn(t->at.y, false); tap_at(on.x + on.w / 2, on.y + on.h / 2); gone("Treasure Island"); tap_at(back.x + back.w / 2, back.y + back.h / 2); see("Treasure Island"); }
    STORY("the book stands in Home's place: a hold goes Home, a tap opens the book") { ++n; go(SETTINGS); hold_at(536, 1400); see("Continue reading"); go(SETTINGS); tap_at(536, 1400); opened_book("The Count of Monte Cristo"); }
    STORY("with the book at the end, Home is a tap away again") { ++n; go(SETTINGS); tap("Personalize"); tap("Book"); tap("At the end"); tap("Personalize"); see("At the end"); tap("Settings"); tap_at(536, 1400); see("Continue reading"); }
    STORY("a page inside Settings has no book at the end of the line") { ++n; go(SETTINGS); tap("Display"); tap_at(UI_W - 50, 1400); see("Front light"); }
    STORY("search from any place") { ++n; go(APPS); tap_at(60, 1400); key("moby"); see("Moby Dick"); }
    STORY("a book row's arrow opens its page, as a hold does") { ++n; go(APPS); tap_at(60, 1400); key("moby"); struct shown *s = need("Moby Dick"); if (s) tap_at(UI_W - M - 28, s->at.y + 20); see("Read in KOReader"); see("Delete book"); }
    STORY("a book page opened from search takes its own taps, not the keyboard's") { ++n; go(APPS); tap_at(60, 1400); key("moby"); hold_on("Moby Dick"); tap("Delete book"); see("Delete this book?"); tap("Cancel"); }
    STORY("all recent books") { ++n; tap("Recent books"); see("All books"); see("By recent"); see("The Count of Monte Cristo"); }
    STORY("scroll Home and come back") { ++n; swipe(500, 1100, 500, 500); gone("Continue reading"); see("This week"); swipe(500, 500, 500, 1100); see("Continue reading"); }
    STORY("a tap on what is cut off turns to it") { ++n; tap("This week"); gone("Continue reading"); see("This week"); }
    STORY("the highlight of the day opens its notes") { ++n; swipe(500, 1100, 500, 500); tap("From your highlights"); see("Notes"); see("Save"); }
    STORY("reading time from Home and back") { ++n; tap("This week"); if (!find("Reading")) tap("This week"); see("Reading"); see("This month"); tap("Home"); see("This week"); }
    STORY("hide a block") { ++n; hold_on("Recent books"); see("Arrange Home"); tap("Recent books"); tap("Home"); gone("Recent books"); }
    STORY("move a block by dragging it") { ++n; above("Continue reading", "Recent books"); drag_text("Recent books", "The Count of Monte Cristo", -60); above("Recent books", "Continue reading"); }
    STORY("reset Home") { ++n; hold_on("Recent books"); tap("Recent books"); tap("Reset"); tap("Home"); see("Recent books"); }
    STORY("Home stands in the middle") { ++n; if (tab_at(2) != HOME) fail("story", "%s", story); }
    STORY("move a place") { ++n; drag_to(slot_box(FIRST_PLACE + 4, NAVBAR).x + 80, NAV + 60, SIDE + 20, NAV + 60); if (tab_at(0) != SETTINGS) fail("story", "%s", story); go(SETTINGS); see("Software update"); }
    STORY("a place drops where the finger lifts, after a quick last move") { ++n; int x = slot_box(FIRST_PLACE + 4, NAVBAR).x + 80; clock_ms += 400; touch_at(0, x, NAV + 60); clock_ms += 600; live_lift(clock_ms);
        touch_at(1, x - 50, NAV + 60); touch_at(2, SIDE + 20, NAV + 60); if (tab_at(0) != SETTINGS) fail("story", "%s", story); }
    STORY("move a quick control") { ++n; tap_at(536, 48); drag_to(toggle_box(4).x + 90, BAR + 70, 60, BAR + 70); if (control_at(0) != 4) fail("story", "%s", story); }
    STORY("find a book by its name") { ++n; go(LIBRARY_TAB); tap_at(60, 1400); key("moby"); see("Moby Dick"); gone("Dracula"); }
    STORY("find a book with a typo") { ++n; go(HOME); tap_at(60, 1400); key("mobu"); see("Moby Dick"); gone("Dracula"); gone("Treasure Island"); }
    STORY("find a book whose first letter was mistyped") { ++n; go(HOME); tap_at(60, 1400); key("aracula"); see("Dracula"); }
    STORY("search from another place looks in every book, whatever shelf the library was left on") { ++n; go(LIBRARY_TAB); tap("All books"); tap("Finished"); go(APPS); tap_at(60, 1400); key("dracula"); see("Dracula"); }
    STORY("with the book as Home and the strip, the empty end of the raised bar lowers it") { ++n; go(SETTINGS); tap("Personalize"); tap("Style"); tap_at(line_card(STRIP).x + 100, line_card(STRIP).y + 200); tap("Personalize"); tap("Settings"); tap_at(536, 1430); tap_at(UI_W - 60, DOCK.y + 60); if (dock) fail("story", "%s", story); tap_at(536, 1430); hold_at(slot_box(FIRST_PLACE + tab_place(HOME), DOCK).x + TAB / 2, DOCK.y + 60); see("Continue reading"); }
    STORY("a heading works at once, even when its block is cut off below") { ++n; tap("This week"); see("Days in a row"); }
    STORY("every word of a long search counts, the ninth too") { ++n; go(HOME); tap_at(60, 1400); key("the of the of the of the of zq"); gone("The Adventures of Sherlock Holmes"); }
    STORY("the light follows a finger while it slides, and keeps the level it lifts at") { ++n; tap_at(536, 40); int y = SLIDER.y + 60, end = SLIDER.x + SLIDER.w - 10; touch_at(0, SLIDER.x + 30, y); touch_at(1, SLIDER.x + SLIDER.w / 2, y); touch_at(1, end, y); if (ereaderos_light_get() != EREADEROS_LIGHT_MAX || setting("frontlight", -1) == EREADEROS_LIGHT_MAX) fail("story", "%s: moving, the light is %d and kept %d", story, ereaderos_light_get(), setting("frontlight", -1)); touch_at(2, end, y); if (setting("frontlight", -1) != EREADEROS_LIGHT_MAX) fail("story", "%s: kept %d", story, setting("frontlight", -1)); swipe(end - 20, y, SLIDER.x + 10, y); if (setting("frontlight", -1) != 0) fail("story", "%s: kept %d", story, setting("frontlight", -1)); }
    STORY("a slide up from the light closes quick controls and leaves the light") { ++n; tap_at(536, 40); int y = SLIDER.y + 60, was = setting("frontlight", -1); touch_at(0, SLIDER.x + SLIDER.w - 30, y); touch_at(1, SLIDER.x + SLIDER.w - 30, y - 200); touch_at(2, SLIDER.x + SLIDER.w - 30, y - 300); if (sheet || setting("frontlight", -1) != was || ereaderos_light_get() != was) fail("story", "%s", story); }
    STORY("in the raised strip, a tap on the cover reads on and a hold goes Home") { ++n; go(SETTINGS); tap("Personalize"); tap("Style"); tap_at(line_card(STRIP).x + 100, line_card(STRIP).y + 200); tap("Personalize"); tap("Settings"); struct ui_box b = slot_box(FIRST_PLACE + tab_place(HOME), DOCK); tap_at(536, 1430); hold_at(b.x + TAB / 2, DOCK.y + DOCK.h - 20); see("Continue reading"); tap_at(536, 1430); tap_at(b.x + TAB / 2, DOCK.y + DOCK.h - 20); opened_book("The Count of Monte Cristo"); }
    STORY("fast typing keeps every key, fingers overlapping") { ++n; go(APPS); tap("Discover"); tap("Search"); see("Title or author"); roll('m', 'o'); key("by"); see("moby"); }
    STORY("discover opens on its shelves, searches, and a book's page asks to add it, saying so when it cannot") { ++n; go(APPS); tap("Discover"); see("Popular"); see("Frankenstein");
        tap("Search"); see("Title or author"); key("moby"); key_enter(); see("In library");
        see("In library"); tap("In library"); see("Book"); see("Read"); gone("Add to library"); tap("Discover");
        tap("Frankenstein"); see("Add to library"); gone("AZW3"); gone("MOBI"); gone("PDF"); tap("Add to library"); see("Try again"); }
    STORY("discover shows covers or a list, as library does, from the same choice") { ++n; go(APPS); tap("Discover"); see("In library"); see("Frankenstein"); gone("Herman Melville");
        tap_at(VIEW.x + VIEW.w / 2, VIEW.y + VIEW.h / 2); see("Herman Melville"); see("In library"); tap("Apps"); go(SETTINGS); tap("Personalize"); see("Library and Discover"); see("List");
        tap("Library and Discover"); tap("Covers"); tap("Personalize"); see("Covers"); }
    STORY("discover keeps its books in view when the view changes in settings") { ++n; /* a shelf of 30, its third screen of covers */
        char many[2048], was[2048] = "";
        size_t k = 0;
        ssize_t had = ereaderos_read_file(EREADEROS_RUN "/discover/list", was, sizeof was); /* the other stories' list, put back after */
        for (int b = 1; b <= 30; ++b) k += (size_t)snprintf(many + k, sizeof many - k, "/ebooks/a-writer/book-%d\tBook %d\tA Writer\n", b, b);
        disk_put(EREADEROS_RUN "/discover/list", many, k, 0);
        go(APPS); tap("Discover"); swipe(900, 700, 150, 700); swipe(900, 700, 150, 700); see("Book 25");
        tap("Apps"); go(SETTINGS); tap("Personalize"); tap("Library and Discover"); tap("List"); tap("Personalize"); tap("Settings"); go(APPS); tap("Discover");
        see("Book 25");
        if (had > 0) disk_put(EREADEROS_RUN "/discover/list", was, (size_t)had, 0); }
    STORY("back from a collection's page returns to the page it was opened from") { ++n;
        char name[16];
        for (int c = 1; c <= 20; ++c) snprintf(name, sizeof name, "Shelf %02d", c), (void)collections_add(name, nullptr);
        (void)collections_add("Zeta", nullptr), (void)collections_add("Zeta/Inner", nullptr), load();
        go(LIBRARY_TAB); tap("All books"); for (int k = 0; k < 4 && !find("Zeta"); ++k) swipe(900, 700, 150, 700);
        tap("Zeta"); see("All in Zeta"); tap("Back"); see("Zeta"); gone("All in Zeta"); }
    STORY("a book's page says where it is from, its facts and what it is, and all of it a tap on") { ++n; go(APPS); tap("Discover"); tap("Frankenstein");
        see("Standard Ebooks"); see("Reading time"); see("5 h 12 min"); see("77,898"); see("English"); see("More about this book");
        tap("More about this book"); see("About this book"); swipe(900, 700, 150, 700); see("Details"); see("Fairly difficult"); see("12 May 2015"); see("Horror, Science fiction");
        tap("Book"); see("Add to library"); tap("More by Mary Shelley"); see("“Mary Shelley”"); }
    STORY("a new kindle finds books on standard ebooks, and gutenberg waits to be turned on") { ++n; /* the config without either switch */
        char was[2048] = "", kept_lines[2048];
        size_t k = 0;
        (void)ereaderos_read_file(EREADEROS_CONFIG, was, sizeof was);
        for (const char *l = was; *l; l += strcspn(l, "\n") + (l[strcspn(l, "\n")] != 0))
            if (strncmp(l, "discover_", 9)) k += (size_t)snprintf(kept_lines + k, sizeof kept_lines - k, "%.*s\n", (int)strcspn(l, "\n"), l);
        disk_put(EREADEROS_CONFIG, kept_lines, k, 0), load();
        go(APPS); tap("Discover"); tap("Popular"); gone("Most read"); see("Adventure"); }
    STORY("a collection holds collections: its page shows them, a shelf of it holds their books, back goes up") { ++n;
        const char *book = at(list.items[0].path), *title = at(list.items[0].title);
        (void)collections_add("Fantasy", nullptr), (void)collections_add("Fantasy/Tolkien", book), load();
        go(LIBRARY_TAB); tap("All books"); see("Fantasy"); gone("Tolkien"); tap("Fantasy"); see("All in Fantasy"); see("Tolkien");
        tap("New collection"); key("dwarves"); tap("Create"); see("Dwarves"); see("Tolkien");
        if (coll_find("Fantasy/Dwarves", 15) == collections_count()) fail("story", "%s: the new one is not inside", story);
        tap("All in Fantasy"); see(title); tap("Fantasy"); see("All books"); tap("Fantasy"); see("All in Fantasy"); tap("Back"); see("All books"); gone("All in Fantasy"); }
    STORY("each source can be turned off, and discover shows only what is on") { ++n; go(SETTINGS); tap("Discover"); see("Standard Ebooks"); see("Project Gutenberg");
        tap("Project Gutenberg"); tap("Settings"); go(APPS); tap("Discover"); tap("Popular"); gone("Most read"); see("Adventure"); tap("Discover"); tap("Apps");
        go(SETTINGS); tap("Discover"); tap("Standard Ebooks"); tap("Settings"); go(APPS); tap("Discover"); see("Every source is off");
        tap_at(M + 80, FILTER.y + FILTER.h / 2); see("Every source is off"); }
    STORY("koreader's edit of a book's title and author stands over the book's own, in the library too") { ++n;
        static const char custom[] = "return {\n    [\"custom_props\"] = {\n        [\"authors\"] = \"Abraham Stoker\",\n        [\"title\"] = \"Dracula, as edited\",\n    },\n}\n";
        disk_put(DOCS "Dracula - Bram Stoker.sdr/custom_metadata.lua", custom, sizeof custom - 1, 0); books_stale = true;
        go(LIBRARY_TAB); press_icon_at(VIEW); see("Dracula, as edited"); see("Abraham Stoker");
        disk_put(DOCS "Dracula - Bram Stoker.sdr/custom_metadata.lua", "return {}\n", 10, 0); books_stale = true; }
    STORY("a new kindle starts with its clock, wi-fi and how books come in, once") { ++n;
        static const char fresh[] = "line=0\n"; disk_put(EREADEROS_CONFIG, fresh, sizeof fresh - 1, 0); setup_check(); apply_settings(); draw(SCREEN);
        see("Welcome to ereaderOS"); tap("Time zone"); see("Europe"); tap("Europe"); see("Amsterdam"); see("UTC+1"); tap("Amsterdam"); see("Welcome to ereaderOS"); see("Amsterdam");
        tap("Next"); see("Connect to Wi-Fi"); tap("Next"); see("Add your books"); see("LocalSend"); tap("Start"); see("Continue reading");
        setup_check(); see("Continue reading"); go(SETTINGS); tap("Date and time"); see("Amsterdam"); }
    STORY("free dictionaries are a tap away in settings") { ++n; go(SETTINGS); see("Dictionaries"); tap("Dictionaries"); see("English"); see("108,121 words, 15 MB"); see("English, larger"); }
    STORY("the reading page counts the year's finished books against a goal that steps either way") { ++n; tap("This week"); see("Finished this year"); see("0 of 12");
        struct ui_box on = step_on(goal_row()); tap_at(on.x + on.w / 2, on.y + on.h / 2); see("0 of 13"); }
    STORY("a pin chosen twice is asked at a wake, wrong ones refused, the right one opens") { ++n;
        static const char choose[] = "1234k1234k", wrong[] = "0000k", right[] = "1234k";
        go(SETTINGS); tap("Sleep"); tap("PIN at wake"); see("Choose a PIN");
        for (const char *c = choose; *c; ++c) { struct ui_box b = pin_key(*c == 'k' ? 9 : *c == '0' ? 10 : *c - '1'); tap_at(b.x + b.w / 2, b.y + b.h / 2); }
        see("Change PIN"); lock_now(nullptr); draw(SCREEN); see("Enter your PIN"); gone("Change PIN");
        for (const char *c = wrong; *c; ++c) { struct ui_box b = pin_key(*c == 'k' ? 9 : *c == '0' ? 10 : *c - '1'); tap_at(b.x + b.w / 2, b.y + b.h / 2); }
        see("Wrong PIN");
        for (const char *c = right; *c; ++c) { struct ui_box b = pin_key(*c == 'k' ? 9 : *c == '0' ? 10 : *c - '1'); tap_at(b.x + b.w / 2, b.y + b.h / 2); }
        gone("Enter your PIN"); see("Change PIN"); (void)ereaderos_config_set("pin", ""); }
    STORY("a book's page offers the formats its source has, the first picked") { ++n; go(APPS); tap("Discover"); tap("Search"); key("alice"); key_enter();
        tap("Alice's Adventures in Wonderland"); see("EPUB"); gone("AZW3"); see("MOBI"); gone("PDF"); tap("MOBI"); see("Add to library"); }
    STORY("a book is on this kindle by its title and author, whoever offers it and however they are written") { ++n;
        char t[256], u[256]; ereaderos_book_key("The Count of Monte Cristo: A Romance", true, t), ereaderos_book_key("Count of Monte-Cristo", true, u);
        if (strcmp(t, u)) fail("story", "%s: titles %s and %s differ", story, t, u);
        ereaderos_book_key("Dumas, Alexandre", false, t), ereaderos_book_key("Alexandre Dumas", false, u);
        if (strcmp(t, u)) fail("story", "%s: authors %s and %s differ", story, t, u);
        ereaderos_book_key("Été", true, t);
        if (strcmp(t, "ete")) fail("story", "%s: Été reads %s", story, t); }
    STORY("discover's shelves pick like library's show, the one in view checked") { ++n; go(APPS); tap("Discover"); tap("Popular"); see("Show"); see("New"); see("Adventure");
        tap("Adventure"); see("Adventure"); see("Frankenstein"); }
    STORY("find a book by author and title together") { ++n; go(HOME); tap_at(60, 1400); key("stoker drac"); see("Dracula"); gone("Moby Dick"); }
    STORY("a collections file cut short shows none of it") { ++n; static const char cut[] = "return {\n    [\"Poems\"] = {\n        [1] = {\n            [\"file\"] = \"" DOCS "Dracula - Bram Stoker.epub\",\n        },\n    },\n    [\"Voyages\"] = {\n        [1] = {\n"; disk_put(KO_HOME "/settings/collection.lua", cut, sizeof cut - 1, 0); collections_load(); go(LIBRARY_TAB); tap("All books"); gone("Poems"); gone("Voyages"); }
    STORY("books by one shelf") { ++n; go(LIBRARY_TAB); tap("All books"); tap("New"); gone("The Count of Monte Cristo"); see("Moby Dick"); }
    STORY("sort books by title") { ++n; go(LIBRARY_TAB); tap("By recent"); tap("By title"); see("All books"); see("By title"); }
    STORY("a book's page") { ++n; go(LIBRARY_TAB); if (!find("Moby Dick")) swipe(800, 700, 200, 700); struct shown *s = need("Moby Dick"); if (s) hold_at(s->at.x + 40, s->at.y - 150); see("Read in KOReader"); see("Delete book"); tap("Library"); see("All books"); }
    STORY("finish a book and take it back") { ++n; hold_at(200, 480); tap("Mark as finished"); see("Mark as reading"); tap("Mark as reading"); see("Mark as finished"); }
    STORY("make a collection") { ++n; hold_at(200, 480); tap("Collections"); tap("New collection"); key("Classics"); tap("Create"); see("Classics"); }
    STORY("a book's notes") { ++n; hold_at(200, 480); tap("Notes and highlights"); see("The sea is the cemetery"); tap("Book"); see("Read in KOReader"); }
    STORY("deleting asks first") { ++n; hold_at(200, 480); tap("Delete book"); see("Delete this book?"); tap("Cancel"); see("Read in KOReader"); }
    STORY("larger text") { ++n; go(SETTINGS); tap("Display"); tap("Text size"); tap("Larger"); tap("Display"); see("Larger"); }
    STORY("the bottom bar as icons") { ++n; go(SETTINGS); tap("Personalize"); tap("Style"); tap_at(line_card(ICONS).x + 100, line_card(ICONS).y + 200); if (line != ICONS) fail("story", "%s", story); tap("Personalize"); tap("Settings"); hold_at(slot_box(FIRST_PLACE + 2, NAVBAR).x + 80, 1400); see("Continue reading"); }
    STORY("the bottom bar as a strip: press, slide, let go") { ++n; go(SETTINGS); tap("Personalize"); tap("Style"); tap_at(line_card(STRIP).x + 100, line_card(STRIP).y + 200); tap("Personalize"); tap("Settings"); swipe(536, 1430, SIDE + 80, DOCK.y + 60); see("All books"); tap_at(536, 1430); tap("Settings"); see("Connections"); }
    STORY("the strip opens on a tap or a hold, and a swipe along it turns to the next place") { ++n; go(SETTINGS); tap("Personalize"); tap("Style"); tap_at(line_card(STRIP).x + 100, line_card(STRIP).y + 200); tap("Personalize"); tap("Settings"); struct ui_box lib = slot_box(FIRST_PLACE + tab_place(LIBRARY_TAB), DOCK), files = slot_box(FIRST_PLACE + tab_place(FILES), DOCK); tap_at(536, 1430); press_icon_at(lib); see("All books"); hold_at(536, 1430); press_icon_at(files); see("Documents"); swipe(800, 1430, 300, 1430); see("Continue reading"); }
    STORY("no date, no percentage") { ++n; go(SETTINGS); tap("Personalize"); tap("Date"); gone("Wed 25 Nov"); tap("Battery percentage"); gone("76%"); }
    STORY("back by a swipe from either edge") { ++n; go(SETTINGS); tap("Display"); swipe(1060, 700, 600, 700); see("Connections"); tap("Display"); swipe(10, 700, 500, 700); see("Connections"); }
    STORY("night mode from quick controls") { ++n; tap_at(536, 48); tap("Night mode"); if (!night_shown) fail("story", "%s", story); tap("Night mode"); if (night_shown) fail("story", "%s", story); }
    STORY("quick night mode keeps the schedule") { /* the other state holds until the schedule's next change; a second tap ends it */
        ++n; go(SETTINGS); tap("Display"); tap("Night mode"); tap("Scheduled"); bool was = night_shown;
        tap_at(536, 48); tap("Night mode"); if (night_shown == was || setting("dark", 0) != 2) fail("story", "%s: the schedule went", story);
        tap("Night mode"); if (night_shown != was || setting("dark", 0) != 2) fail("story", "%s: the hold stayed", story);
    }
    STORY("night mode on a schedule") { ++n; go(SETTINGS); tap("Display"); tap("Night mode"); tap("Scheduled"); tap("Display"); see("Scheduled"); see("Starts"); see("Ends"); }
    STORY("join a network with a password") { ++n; go(SETTINGS); tap("Wi-Fi"); see("Cafe"); tap("Cafe"); }
    STORY("the second symbols layer types what the first lacks") { /* with the first, every printable character: a Wi-Fi password may use any */
        ++n; go(LIBRARY_TAB); tap("All books"); tap("New collection"); tap("123"); tap("#+="); key("\\|{}^`");
        if (strcmp(new_name, "\\|{}^`")) fail("story", "%s: typed %s", story, new_name);
    }
    STORY("Wi-Fi off") { ++n; tap_at(536, 48); tap("Wi-Fi"); if (wifi_on()) fail("story", "%s", story); }
    STORY("sleep and wake") { ++n; tap_at(536, 48); tap("Sleep now"); if (!asleep) fail("story", "%s", story); on_n = 0; live_power(); draw(SCREEN); see("Continue reading"); }
    STORY("the sleep screen's style") { ++n; go(SETTINGS); tap("Sleep"); tap("Cover style"); tap("Whole cover"); tap("Sleep"); see("Whole cover"); tap("Cover style"); tap("Framed"); tap("Sleep"); see("Framed"); }
    STORY("no magnetic cover") { ++n; go(SETTINGS); tap("Sleep"); tap("Magnetic cover"); if (setting("cover", 1)) fail("story", "%s", story); }
    STORY("restart asks first") { ++n; go(SETTINGS); tap("Advanced"); tap("Restart"); see("Restart ereaderOS?"); tap("Cancel"); see("Advanced"); }
    STORY("back by the edge") { ++n; go(SETTINGS); tap("Display"); swipe(10, 700, 400, 700); see("Connections"); }
    STORY("every place is one tap away") { ++n; go(SETTINGS); see("Connections"); go(APPS); see("Terminal"); go(FILES); see("Documents"); go(LIBRARY_TAB); see("All books"); go(HOME); see("Continue reading"); }
    STORY("settings group by space: rows of a group close, groups apart") { ++n; go(SETTINGS); grouped("Wi-Fi", "LocalSend", "LocalSend", "Device"); tap("Personalize"); grouped("Style", "Book", "Book", "Home and Library"); }
    STORY("slides along the bar go round, in the owner's order") { ++n; go(SETTINGS); swipe(800, 1400, 300, 1400); see("All books"); swipe(300, 1400, 800, 1400); see("Connections");
        (void)ereaderos_config_set(layouts[TAB_ORDER].key, "salfh"); apply_settings(); go(LIBRARY_TAB); swipe(300, 1400, 800, 1400); see("Terminal"); go(HOME); swipe(800, 1400, 300, 1400); see("Connections");
        (void)ereaderos_config_set(layouts[TAB_ORDER].key, layouts[TAB_ORDER].own); apply_settings(); }
    STORY("slide along the line to the next place, from inside a page too") { ++n; swipe(800, 1400, 300, 1400); see("Terminal"); swipe(300, 1400, 800, 1400); see("Continue reading"); go(SETTINGS); tap("Display"); swipe(300, 1400, 800, 1400); see("Terminal"); }
    STORY("back from a page inside a page") { ++n; go(SETTINGS); tap("Advanced"); tap("Device status"); tap("Advanced"); see("Restart"); tap("Settings"); see("Connections"); }
    STORY("the terminal from Apps") { ++n; go(APPS); tap("Terminal"); if (!launching) fail("story", "%s", story); launching = false; }
    return n;
}
