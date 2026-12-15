#include "Window.h"
#include "HelpWindow.h"
#include "Metadata.h"
// gtkmm.h includes this header only from gtkmm 4.16; it exists from gtkmm 4.10.
#include <gtkmm/eventcontrollerlegacy.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <future>
#include <iostream>
#include <sstream>

namespace xvista {
namespace {
using Completion = std::function<void()>;
constexpr const char* ModeLabels[] = {"One file only", "In order", "List loop", "Shuffle", "Random", "One file loop"};
// Accent, hover, pressed, light selection, dark selection, dark accent text (WVista Appearance.cs).
constexpr const char* AccentColors[][6] = {
    {"#2563EB", "#1D4ED8", "#1E40AF", "#DBEAFE", "#223B62", "#8DB9FF"},
    {"#157347", "#11623C", "#0D5031", "#DCF3E4", "#203E31", "#7ED7A5"},
    {"#C43B3B", "#AE3030", "#932727", "#FCE2E2", "#542D34", "#FFAAAA"},
    {"#7B3FB7", "#69339F", "#582989", "#EEE1FA", "#413051", "#D4ABFF"},
    {"#586575", "#485463", "#394553", "#E3E8EE", "#3B4552", "#CED7E3"}};
constexpr const char* AccentNames[] = {"Blue", "Green", "Red", "Purple", "Grey"};
constexpr const char* ThemeNames[] = {"System", "Light", "Dark"};

void accessibleName(Gtk::Widget& widget, const std::string& name)
{
    Glib::Value<Glib::ustring> value;
    value.init(Glib::Value<Glib::ustring>::value_type());
    value.set(name);
    widget.update_property(Gtk::Accessible::Property::LABEL, value);
}

void buttonIcon(Gtk::Button& widget, const std::string& name, const std::string& icon, const std::string& tooltip = {})
{
    const auto bundledIcon = "xvista-" + icon;
    if (widget.get_icon_name().raw() != bundledIcon) widget.set_icon_name(bundledIcon);
    widget.set_tooltip_text(tooltip.empty() ? name : tooltip);
    accessibleName(widget, name);
    widget.add_css_class("icon-control");
}

Gtk::Button& button(Gtk::Box& box, const std::string& name, const std::string& icon,
                    const std::function<void()>& action, const std::string& tooltip = {})
{
    auto* widget = Gtk::make_managed<Gtk::Button>();
    buttonIcon(*widget, name, icon, tooltip);
    widget->add_css_class("flat");
    widget->signal_clicked().connect(action);
    box.append(*widget);
    return *widget;
}

Gtk::Label* label(const std::string& text, const std::string& css = {})
{
    auto* widget = Gtk::make_managed<Gtk::Label>(text);
    widget->set_xalign(0);
    widget->set_ellipsize(Pango::EllipsizeMode::END);
    if (!css.empty()) widget->add_css_class(css);
    return widget;
}

Gtk::Label* wrapped(const std::string& text, const std::string& css = {})
{
    auto* widget = Gtk::make_managed<Gtk::Label>(text);
    widget->set_xalign(0);
    widget->set_wrap(true);
    widget->set_max_width_chars(60);
    if (!css.empty()) widget->add_css_class(css);
    return widget;
}

void setInfo(Gtk::Label& widget, const std::string& text)
{
    widget.set_text(text);
    widget.set_tooltip_text(text);
}

std::string fileName(const std::string& path) { return std::filesystem::path(path).filename().string(); }

std::ostream& console() { return std::cerr << Product::current().executable << ": "; }

std::string initialMessage(const Product& product)
{
    const char* media = product.bothKinds() ? "an image, video" : product.images ? "an image" : "a video";
    return std::string("Open ") + media + " or folder.\nDrop a file here, or press Ctrl+O.";
}

std::string joined(const std::vector<std::string>& items)
{
    std::string text;
    for (const auto& item : items) text += item + ";";
    return text;
}

std::string grouped(long long value)
{
    auto text = std::to_string(value);
    for (int i = static_cast<int>(text.size()) - 3; i > (value < 0 ? 1 : 0); i -= 3) text.insert(static_cast<std::size_t>(i), ",");
    return text;
}

std::string lowerText(const std::string& value)
{
    gchar* folded = g_utf8_casefold(value.c_str(), -1);
    std::string result = folded;
    g_free(folded);
    return result;
}

Glib::RefPtr<Gio::MenuItem> menuItem(const std::string& label, const std::string& action, const std::string& accel = {})
{
    auto item = Gio::MenuItem::create(label, action);
    if (!accel.empty()) item->set_attribute_value("accel", Glib::Variant<Glib::ustring>::create(accel));
    return item;
}

bool keyboardBusy(GtkWidget* widget)
{
    for (; widget; widget = gtk_widget_get_parent(widget)) {
        if (GTK_IS_EDITABLE(widget) || GTK_IS_TEXT(widget) || GTK_IS_TEXT_VIEW(widget) || GTK_IS_DROP_DOWN(widget) ||
            GTK_IS_POPOVER(widget)) return true;
    }
    return false;
}

bool within(Gtk::Widget* focus, Gtk::Widget& widget) { return focus && (focus == &widget || focus->is_ancestor(widget)); }

std::vector<std::string> droppedFiles(const Glib::ValueBase& value)
{
    std::vector<std::string> paths;
    if (!G_VALUE_HOLDS(value.gobj(), GDK_TYPE_FILE_LIST)) return paths;
    auto* list = static_cast<GdkFileList*>(g_value_get_boxed(value.gobj()));
    GSList* files = list ? gdk_file_list_get_files(list) : nullptr;
    for (GSList* item = files; item; item = item->next) {
        if (char* path = g_file_get_path(G_FILE(item->data))) {
            paths.emplace_back(path);
            g_free(path);
        }
    }
    g_slist_free(files);
    return paths;
}

// Runs action on the UI thread unless the window owning alive has been destroyed.
void postMain(const std::weak_ptr<int>& alive, Completion action)
{
    using Item = std::pair<std::weak_ptr<int>, Completion>;
    g_idle_add_full(G_PRIORITY_DEFAULT, [](gpointer data) -> gboolean {
        auto* item = static_cast<Item*>(data);
        if (!item->first.expired()) {
            try { item->second(); }
            catch (const std::exception& error) { console() << error.what() << '\n'; }
        }
        return G_SOURCE_REMOVE;
    }, new Item(alive, std::move(action)), [](gpointer data) { delete static_cast<Item*>(data); });
}

std::string metadataIdentity(const std::string& path)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    const auto time = std::filesystem::last_write_time(path, error);
    return path + "|" + std::to_string(size) + "|" + std::to_string(time.time_since_epoch().count());
}

// ListView::scroll_to and Widget::compute_point need gtkmm 4.12; Ubuntu 24.04 ships gtkmm 4.10 with GTK 4.14.
void scrollToRow(Gtk::ListView& view, guint row, bool focus)
{
#if GTKMM_CHECK_VERSION(4, 12, 0)
    view.scroll_to(row, focus ? Gtk::ListScrollFlags::FOCUS : Gtk::ListScrollFlags::NONE);
#elif GTK_CHECK_VERSION(4, 12, 0)
    gtk_list_view_scroll_to(view.gobj(), row, focus ? GTK_LIST_SCROLL_FOCUS : GTK_LIST_SCROLL_NONE, nullptr);
#else
    (void)view;
    (void)row;
    (void)focus;
#endif
}

bool pointIn(Gtk::Widget& from, Gtk::Widget& to, double x, double y, double& outX, double& outY)
{
#if GTKMM_CHECK_VERSION(4, 12, 0)
    const auto point = from.compute_point(to, Gdk::Graphene::Point(static_cast<float>(x), static_cast<float>(y)));
    if (!point) return false;
    outX = point->get_x();
    outY = point->get_y();
    return true;
#else
    return from.translate_coordinates(to, x, y, outX, outY);
#endif
}
} // namespace

Window::Window(const Glib::RefPtr<Gtk::Application>& application, SettingsStore store, ViewerSettings settings,
               std::optional<std::string> initialPath, std::filesystem::path executable)
    : Gtk::ApplicationWindow(application), store_(std::move(store)), settings_(std::move(settings)),
      initialPath_(std::move(initialPath)), executable_(std::move(executable))
{
    set_title(product_.name);
    set_icon_name(product_.applicationId);
    set_size_request(900, 550);
    Gtk::IconTheme::get_for_display(get_display())->add_resource_path("/org/tianwang/xvista/icons");
    add_css_class("xvista");
    {
        auto* gtkSettings = gtk_settings_get_default();
        gboolean preferDark = FALSE;
        gchar* theme = nullptr;
        g_object_get(gtkSettings, "gtk-application-prefer-dark-theme", &preferDark, "gtk-theme-name", &theme, nullptr);
        systemTheme_ = theme ? theme : "";
        systemDark_ = preferDark || lowerText(systemTheme_).find("dark") != std::string::npos;
        g_free(theme);
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(gtkSettings), "gtk-interface-color-scheme")) {
            int scheme = 0;
            g_object_get(gtkSettings, "gtk-interface-color-scheme", &scheme, nullptr);
            if (scheme == 2) systemDark_ = true; // GTK_INTERFACE_COLOR_SCHEME_DARK
        }
    }
    auto css = Gtk::CssProvider::create();
    css->load_from_data(R"(
        .xvista .panel { border-width: 1px; border-style: solid; }
        .xvista .panel-header { padding: 5px 9px; border-bottom-width: 1px; border-bottom-style: solid; }
        .xvista .controls { padding: 6px 10px; border-width: 1px; border-style: solid; }
        .xvista .fullscreen .controls { border-width: 1px 0 0 0; }
        .xvista .section-title { font-size: 16px; font-weight: 600; }
        .xvista .semibold { font-weight: 600; }
        .xvista .clock { font-family: monospace; }
        .xvista .icon-control { min-width: 26px; min-height: 26px; padding: 3px; margin: 1px; }
        .xvista .text-control { padding: 3px 7px; min-height: 26px; }
        .xvista .zoom-text { min-width: 54px; }
        .xvista .kind-switch { padding: 2px; border-radius: 8px; }
        .xvista .kind-switch .kind-button { padding: 3px 12px; min-height: 22px; border: none; border-radius: 6px;
            background: none; box-shadow: none; outline-offset: -2px; }
        .xvista .kind-switch .kind-button.kind-active { font-weight: 600; box-shadow: 0 1px 2px rgba(0, 0, 0, 0.25); }
        .xvista .folder-tabs { border-top-width: 1px; border-top-style: solid; }
        .xvista .folder-tabs .tab-button { padding: 4px 6px 5px 6px; min-height: 24px; border: none; border-radius: 0;
            border-top: 3px solid transparent; background: none; box-shadow: none; outline-offset: -3px; }
        .xvista .status-bar { padding: 3px 8px; }
        .xvista .view-message { font-size: 16px; margin: 30px; }
        .xvista .video-surface { background-color: black; }
        .xvista .folder-row { padding: 3px 4px; }
        .xvista .metadata-grid { padding: 0; }
        .xvista .metadata-grid .metadata-header { padding: 5px; font-weight: 600; }
        .xvista .metadata-grid .metadata-cell { padding: 4px; border-bottom-width: 1px; border-bottom-style: solid; }
    )");
    Gtk::StyleContext::add_provider_for_display(get_display(), css, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    appearance_ = Gtk::CssProvider::create();
    Gtk::StyleContext::add_provider_for_display(get_display(), appearance_, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    applyAppearance();

    const auto startKind = knownMediaKind(initialPath_.value_or(settings_.lastFile.value_or("")));
    windowKind_ = product_.accept(startKind.value_or(settings_.kind));
    restorePlacement();

    set_child(root_);
    buildMenu(application);
    panels_.set_vexpand(true);
    panels_.set_margin(8);
    panels_.set_wide_handle(true);
    root_.append(panels_);
    buildFolderPanel();
    updateTabs();
    buildView();
    buildControls();
    rightColumn_.append(view_);
    rightColumn_.append(controlsDock_);
    panels_.set_start_child(folderPanel_);
    panels_.set_end_child(rightColumn_);
    panels_.set_resize_start_child(false);
    panels_.set_shrink_start_child(false);
    panels_.set_shrink_end_child(false);
    panels_.set_position(static_cast<int>(std::lround(std::clamp(settings_.sidebarWidth, 170.0, 480.0))));
    buildStatusBar();
    updating_ = true;
    volume_.set_value(settings_.volume);
    mode_.set_selected(static_cast<guint>(settings_.mode));
    buttonIcon(mute_, "Mute", settings_.muted ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic",
               "Mute / restore volume");
    updating_ = false;
    updateInfoVisibility();

    auto keys = Gtk::EventControllerKey::create();
    keys->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    keys->signal_key_pressed().connect([this](guint key, guint, Gdk::ModifierType state) { return onKey(key, state); }, false);
    add_controller(keys);
    auto drop = Gtk::DropTarget::create(GDK_TYPE_FILE_LIST, Gdk::DragAction::COPY);
    drop->signal_drop().connect([this](const Glib::ValueBase& value, double, double) {
        const auto paths = droppedFiles(value);
        if (paths.empty()) return false;
        start([&] { openPath(paths.front()); });
        return true;
    }, false);
    add_controller(drop);
    signal_close_request().connect([this] { return closeRequested(); }, false);
    timer_ = Glib::signal_timeout().connect(sigc::mem_fun(*this, &Window::poll), 100);

    // WVista Window_Loaded: wait for the first layout so Fit previews are decoded at the view size.
    auto attempts = std::make_shared<int>(0);
    Glib::signal_timeout().connect([this, attempts, alive = std::weak_ptr<int>(alive_)] {
        if (alive.expired()) return false;
        if (view_.get_width() <= 1 && ++*attempts < 100) return true;
        if (initialPath_) {
            const auto path = *initialPath_;
            start([&] { openPath(path); });
        } else {
            // The active tab of the last kind, resuming its remembered file and video position.
            const auto kind = settings_.kind;
            start([&] { browse(tabFolder(settings_, kind, activeTab(settings_, kind)), kind); });
        }
        return false;
    }, 20);
}

Window::~Window()
{
    timer_.disconnect();
    alive_.reset();
    for (const auto& cancel : {folderCancel_, mediaCancel_, prefetchCancel_, metadataCancel_}) cancel->cancel();
    for (auto& worker : workers_) if (worker.thread.joinable()) worker.thread.join();
    player_.reset();
    if (entryMenuParented_) entryMenu_.unparent();
    //  GTK has already destroyed the window (and its tree) when it was closed; only a live one needs this
    if (gobj()) unset_child();
}

void Window::buildMenu(const Glib::RefPtr<Gtk::Application>& application)
{
    const auto act = [this](const char* name, std::function<void()> action) {
        add_action(name, [this, action] { start(action); });
    };
    act("open-file", [this] { openFileDialog(); });
    act("open-folder", [this] { openFolderDialog(); });
    act("new-window", [this] { newWindow(); });
    act("show-file", [this] { showInFileManager(); });
    act("associations", [this] { registerAssociations(); });
    act("exit", [this] { close(); });
    act("fullscreen", [this] { toggleFullscreen(); });
    autoAction_ = add_action("auto-size", [this] { start([this] { setSizing(ImageSizing::Auto); }); });
    fitAction_ = add_action("fit", [this] { start([this] { setSizing(ImageSizing::Fit); }); });
    actualAction_ = add_action("actual-size", [this] { start([this] { setSizing(ImageSizing::Actual); }); });
    zoomInAction_ = add_action("zoom-in", [this] { start([this] { zoomBy(1.25); }); });
    zoomOutAction_ = add_action("zoom-out", [this] { start([this] { zoomBy(1 / 1.25); }); });
    act("info", [this] { toggleInfo(); });
    act("refresh", [this] {
        if (!folder_) return;
        const auto path = folder_->path;
        const auto file = currentPath_;
        const bool exists = file && std::filesystem::is_regular_file(*file);
        browse(path, settings_.kind, true, exists ? Completion([this, file] { openMedia(*file); }) : Completion());
    });
    act("play-pause", [this] { playPause(); });
    act("stop", [this] { stop(); });
    act("previous", [this] { navigate(false); });
    act("next", [this] { navigate(true); });
    act("frame-next", [this] { stepFrame(false); });
    act("frame-previous", [this] { stepFrame(true); });
    act("load-subtitles", [this] { loadSubtitles(); });
    subtitlesAction_ = add_action_bool("subtitles", [this] {
        start([this] { setSubtitlesVisible(!subtitlesShown_); });
    }, subtitlesShown_);
    themeAction_ = add_action_radio_string("theme", [this](const Glib::ustring& value) {
        for (int i = 0; i < 3; ++i) if (value == ThemeNames[i]) settings_.theme = static_cast<AppTheme>(i);
        themeAction_->change_state(value);
        applyAppearance();
    }, ThemeNames[static_cast<int>(settings_.theme)]);
    accentAction_ = add_action_radio_string("accent", [this](const Glib::ustring& value) {
        for (int i = 0; i < 5; ++i) if (value == AccentNames[i]) settings_.accent = static_cast<AccentScheme>(i);
        accentAction_->change_state(value);
        applyAppearance();
    }, AccentNames[std::clamp(static_cast<int>(settings_.accent), 0, 4)]);
    hardwareAction_ = add_action_bool("hardware", [this] {
        settings_.hardwareDecoding = !settings_.hardwareDecoding;
        hardwareAction_->change_state(settings_.hardwareDecoding);
        if (player_) player_->setHardwareDecoding(settings_.hardwareDecoding);
        setStatus(settings_.hardwareDecoding ? "Hardware decoding: automatic; software fallback when unavailable."
                                             : "Software video decoding selected.");
    }, settings_.hardwareDecoding);
    trackAction_ = add_action_radio_integer("subtitle-track", [this](int id) {
        const auto path = currentPath_;
        start([this, id, path] {
            if (currentPath_ != path || !player_ || !player_->state().loaded) return;
            player_->selectSubtitle(id);
            subtitlesShown_ = true;
            player_->setSubtitlesVisible(true);
            play_.grab_focus();
        });
    }, -1);
    act("help-topics", [this] { helpTopics(); });
    act("about", [this] { about(); });
    act("detect-formats", [this] { detectFormats(); });
    (void)application;

    auto bar = Gio::Menu::create();
    auto file = Gio::Menu::create();
    auto section = Gio::Menu::create();
    section->append_item(menuItem("_Open file...", "win.open-file", "<Control>o"));
    section->append_item(menuItem("Open _folder...", "win.open-folder", "<Control><Shift>o"));
    section->append_item(menuItem("New _window", "win.new-window", "<Control>n"));
    file->append_section(section);
    section = Gio::Menu::create();
    section->append("Show in _file manager", "win.show-file");
    section->append("Register _Open with associations...", "win.associations");
    file->append_section(section);
    section = Gio::Menu::create();
    section->append_item(menuItem("E_xit", "win.exit", "<Alt>x"));
    file->append_section(section);
    bar->append_submenu("_File", file);
    auto view = Gio::Menu::create();
    section = Gio::Menu::create();
    section->append_item(menuItem("_Fullscreen", "win.fullscreen", "F11"));
    section->append_item(menuItem("A_uto size", "win.auto-size", "<Control>Return"));
    section->append_item(menuItem("_Fit image", "win.fit", "0"));
    section->append_item(menuItem("_Actual image size (1:1)", "win.actual-size", "1"));
    section->append_item(menuItem("Zoom _in", "win.zoom-in", "<Control>plus"));
    section->append_item(menuItem("Zoom _out", "win.zoom-out", "<Control>minus"));
    section->append_item(menuItem("File _information", "win.info", "i"));
    view->append_section(section);
    section = Gio::Menu::create();
    section->append_item(menuItem("_Refresh folder", "win.refresh", "F5"));
    view->append_section(section);
    bar->append_submenu("_View", view);
    auto playback = Gio::Menu::create();
    section = Gio::Menu::create();
    section->append_item(menuItem("_Play / Pause", "win.play-pause", "space"));
    section->append("_Stop", "win.stop");
    section->append_item(menuItem("_Previous file", "win.previous", "<Control>Left"));
    section->append_item(menuItem("_Next file", "win.next", "<Control>Right"));
    playback->append_section(section);
    section = Gio::Menu::create();
    section->append_item(menuItem("Next _frame", "win.frame-next", "period"));
    section->append_item(menuItem("Previous f_rame", "win.frame-previous", "comma"));
    playback->append_section(section);
    section = Gio::Menu::create();
    section->append("Load _subtitles...", "win.load-subtitles");
    section->append("Show subtitles", "win.subtitles");
    playback->append_section(section);
    bar->append_submenu("_Playback", playback);
    auto options = Gio::Menu::create();
    auto appearance = Gio::Menu::create();
    section = Gio::Menu::create();
    section->append("Follow _system", "win.theme::System");
    section->append("_Light", "win.theme::Light");
    section->append("_Dark", "win.theme::Dark");
    appearance->append_section(section);
    section = Gio::Menu::create();
    section->append("_Blue", "win.accent::Blue");
    section->append("_Green", "win.accent::Green");
    section->append("_Purple", "win.accent::Purple");
    section->append("_Grey", "win.accent::Grey");
    appearance->append_section(section);
    options->append_submenu("_Appearance", appearance);
    section = Gio::Menu::create();
    section->append("_Hardware decoding", "win.hardware");
    options->append_section(section);
    section = Gio::Menu::create();
    section->append("_Detect Supported Formats", "win.detect-formats");
    options->append_section(section);
    bar->append_submenu("_Options", options);
    auto help = Gio::Menu::create();
    help->append_item(menuItem("_Help Topics", "win.help-topics", "F1"));
    help->append("_About " + std::string(product_.name), "win.about");
    bar->append_submenu("_Help", help);
    menuBar_ = Gtk::make_managed<Gtk::PopoverMenuBar>(bar);
    root_.append(*menuBar_);
}

void Window::buildFolderPanel()
{
    folderPanel_.add_css_class("panel");
    folderPanel_.add_css_class("surface");
    folderPanel_.set_size_request(170, -1);
    auto* header = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 0);
    header->add_css_class("panel-header");
    auto* titleRow = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 4);
    auto* title = label("Folders", "section-title");
    title->set_hexpand(true);
    titleRow->append(*title);
    button(*titleRow, "Open folder", "folder-open-symbolic", [this] { start([this] { openFolderDialog(); }); }, "Open folder");
    header->append(*titleRow);
    folderHeading_.set_text("Choose a folder");
    folderHeading_.set_xalign(0);
    folderHeading_.set_ellipsize(Pango::EllipsizeMode::END);
    folderHeading_.add_css_class("semibold");
    folderHeading_.set_margin_start(3);
    folderHeading_.set_margin_end(3);
    folderHeading_.set_margin_top(3);
    folderHeading_.set_margin_bottom(6);
    header->append(folderHeading_);
    auto* kinds = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 0);
    kinds->add_css_class("kind-switch");
    kinds->set_homogeneous(true);
    for (auto* kindButton : {&imagesButton_, &videosButton_}) {
        kindButton->add_css_class("kind-button");
        kindButton->set_hexpand(true);
        kinds->append(*kindButton);
    }
    imagesButton_.signal_clicked().connect([this] { start([this] { switchKind(MediaKind::Image); }); });
    videosButton_.signal_clicked().connect([this] { start([this] { switchKind(MediaKind::Video); }); });
    // A single-kind product has nothing to switch to.
    kinds->set_visible(product_.bothKinds());
    header->append(*kinds);
    folderPanel_.append(*header);

    entryNames_ = Gtk::StringList::create({});
    entrySelection_ = Gtk::SingleSelection::create(entryNames_);
    entrySelection_->set_autoselect(false);
    entrySelection_->set_can_unselect(true);
    entrySelection_->signal_selection_changed().connect([this](guint, guint) {
        if (selecting_ || !folder_) return;
        const auto position = entrySelection_->get_selected();
        if (position >= folder_->entries.size()) return;
        const auto entry = folder_->entries[position];
        if (entry.directory) return;
        slideShow_ = false;
        start([this, entry] { openMedia(entry.path); });
    });
    auto factory = Gtk::SignalListItemFactory::create();
    factory->signal_setup().connect([](const Glib::RefPtr<Gtk::ListItem>& item) {
        auto* row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 9);
        row->add_css_class("folder-row");
        auto* icon = Gtk::make_managed<Gtk::Image>();
        icon->add_css_class("glyph");
        row->append(*icon);
        row->append(*label(""));
        item->set_child(*row);
    });
    factory->signal_bind().connect([this](const Glib::RefPtr<Gtk::ListItem>& item) {
        auto* row = item->get_child();
        const auto position = item->get_position();
        if (!row || !folder_ || position >= folder_->entries.size()) return;
        const auto& entry = folder_->entries[position];
        auto* icon = dynamic_cast<Gtk::Image*>(row->get_first_child());
        auto* text = dynamic_cast<Gtk::Label*>(icon ? icon->get_next_sibling() : nullptr);
        if (!icon || !text) return;
        icon->set_from_icon_name(entry.parent ? "xvista-go-up-symbolic" : entry.directory ? "xvista-folder-symbolic" :
                                 folder_->kind == MediaKind::Image ? "xvista-image-x-generic-symbolic" :
                                 "xvista-video-x-generic-symbolic");
        text->set_text(entry.name);
        row->set_tooltip_text(entry.path);
    });
    entries_.set_model(entrySelection_);
    entries_.set_factory(factory);
    entries_.add_css_class("folder-list");
    accessibleName(entries_, "Folder files");
    entries_.signal_activate().connect([this](guint position) {
        if (!folder_ || position >= folder_->entries.size()) return;
        if (!folder_->entries[position].directory) {
            // Double-clicking the video loaded paused on entering the folder (or a finished one) plays it.
            if (player_ && currentPath_ && *currentPath_ == folder_->entries[position].path && !isImage(currentPath_)) {
                const auto state = player_->state();
                if (state.loaded && (state.paused || state.ended)) start([this] { playPause(); });
            }
            return;
        }
        const auto path = folder_->entries[position].path;
        const std::optional<std::string> child = folder_->entries[position].parent ? std::optional<std::string>(folder_->path)
                                                                                   : std::nullopt;
        start([this, path, child] { browse(path, settings_.kind, true, {}, child); });
    });
    auto* scroll = Gtk::make_managed<Gtk::ScrolledWindow>();
    scroll->set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::AUTOMATIC);
    scroll->set_vexpand(true);
    scroll->set_child(entries_);
    folderPanel_.append(*scroll);
    auto* tabs = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 0);
    tabs->add_css_class("folder-tabs");
    tabs->set_homogeneous(true);
    for (int i = 0; i < FolderTabCount; ++i) {
        auto& tab = tabButtons_[static_cast<std::size_t>(i)];
        auto& text = tabLabels_[static_cast<std::size_t>(i)];
        text.set_ellipsize(Pango::EllipsizeMode::END);
        text.set_width_chars(1);
        auto* content = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 5);
        content->set_halign(Gtk::Align::CENTER);
        content->set_hexpand(false);
        auto* icon = Gtk::make_managed<Gtk::Image>();
        icon->set_from_icon_name("xvista-folder-symbolic");
        icon->add_css_class("tab-icon");
        content->append(*icon);
        content->append(text);
        tab.set_child(*content);
        tab.add_css_class("tab-button");
        if (i > 0) tab.set_group(tabButtons_[0]);
        tab.signal_toggled().connect([this, i] {
            if (updating_ || !tabButtons_[static_cast<std::size_t>(i)].get_active()) return;
            start([this, i] { switchTab(i); });
        });
        tabs->append(tab);
    }
    folderPanel_.append(*tabs);

    auto context = Gio::Menu::create();
    context->append("Show in _file manager", "win.show-file");
    entryMenu_.set_menu_model(context);
    entryMenu_.set_has_arrow(false);
    entryMenu_.set_halign(Gtk::Align::START);
    entryMenu_.set_parent(folderPanel_);
    entryMenuParented_ = true;
    auto rightClick = Gtk::GestureClick::create();
    rightClick->set_button(GDK_BUTTON_SECONDARY);
    rightClick->signal_pressed().connect([this](int, double x, double y) {
        if (auto* picked = entries_.pick(x, y)) {
            // Select the row under the pointer without opening it, like a WPF ListBox right-click selects.
            for (Gtk::Widget* widget = picked; widget && widget != &entries_; widget = widget->get_parent()) {
                if (!widget->has_css_class("folder-row")) continue;
                const auto tip = widget->get_tooltip_text();
                if (folder_) {
                    for (guint i = 0; i < folder_->entries.size(); ++i) {
                        if (folder_->entries[i].path != tip.raw()) continue;
                        selecting_ = true;
                        entrySelection_->set_selected(i);
                        selecting_ = false;
                    }
                }
                break;
            }
        }
        double pointX = 0;
        double pointY = 0;
        const bool point = pointIn(entries_, folderPanel_, x, y, pointX, pointY);
        entryMenu_.set_pointing_to(Gdk::Rectangle(point ? static_cast<int>(pointX) : 0,
                                                  point ? static_cast<int>(pointY) : 0, 1, 1));
        entryMenu_.popup();
    });
    entries_.add_controller(rightClick);
}

void Window::buildView()
{
    view_.add_css_class("view-panel");
    view_.set_vexpand(true);
    view_.set_hexpand(true);
    view_.set_overflow(Gtk::Overflow::HIDDEN);
    view_.set_child(viewport_);
    viewport_.set_vexpand(true);
    imageScroll_.set_child(photo_);
    imageScroll_.set_vexpand(true);
    imageScroll_.set_hexpand(true);
    imageScroll_.set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::NEVER);
    imageScroll_.set_visible(false);
    accessibleName(photo_, "Image view");
    // Zoom with Ctrl+wheel or a pinch, and move a large image by dragging it.
    auto motion = Gtk::EventControllerMotion::create();
    motion->signal_motion().connect([this](double x, double y) { pointer_ = {x, y}; });
    imageScroll_.add_controller(motion);
    auto wheel = Gtk::EventControllerScroll::create();
    wheel->set_flags(Gtk::EventControllerScroll::Flags::BOTH_AXES);
    wheel->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    wheel->signal_scroll().connect([this, wheel](double, double dy) {
        const auto state = wheel->get_current_event_state();
        if ((state & Gdk::ModifierType::CONTROL_MASK) != Gdk::ModifierType::CONTROL_MASK || !shownImage_ || dy == 0) return false;
        start([&] { zoomBy(std::pow(1.25, -dy), pointer_); });
        return true;
    }, false);
    imageScroll_.add_controller(wheel);
    auto pinch = Gtk::GestureZoom::create();
    pinch->signal_begin().connect([this](Gdk::EventSequence*) { pinchScale_ = 1; });
    pinch->signal_scale_changed().connect([this, pinch](double scale) {
        if (!shownImage_ || scale <= 0) return;
        double x = 0, y = 0;
        const auto anchor = pinch->get_bounding_box_center(x, y) ? std::optional(std::pair{x, y}) : std::nullopt;
        start([&] { zoomBy(scale / pinchScale_, anchor); });
        pinchScale_ = scale;
    });
    imageScroll_.add_controller(pinch);
    auto drag = Gtk::GestureDrag::create();
    drag->set_button(GDK_BUTTON_PRIMARY);
    drag->signal_drag_begin().connect([this, drag](double, double) {
        dragMoved_ = false;
        dragging_ = pannable();
        if (!dragging_) {
            drag->set_state(Gtk::EventSequenceState::DENIED);
            return;
        }
        dragScroll_ = {imageScroll_.get_hadjustment()->get_value(), imageScroll_.get_vadjustment()->get_value()};
    });
    drag->signal_drag_update().connect([this, drag](double dx, double dy) {
        if (!dragging_) return;
        // A press that barely moves is still a click.
        if (!dragMoved_ && std::hypot(dx, dy) < 4) return;
        if (!dragMoved_) drag->set_state(Gtk::EventSequenceState::CLAIMED);
        dragMoved_ = true;
        scrollImageTo(dragScroll_.first - dx, dragScroll_.second - dy);
    });
    drag->signal_drag_end().connect([this](double, double) { dragging_ = false; });
    imageScroll_.add_controller(drag);
    for (const auto& adjustment : {imageScroll_.get_hadjustment(), imageScroll_.get_vadjustment()})
        adjustment->signal_changed().connect([this] { applyPendingScroll(); });
    viewport_.append(imageScroll_);
    video_.add_css_class("video-surface");
    video_.set_vexpand(true);
    video_.set_hexpand(true);
    video_.set_can_shrink(true);
    video_.set_content_fit(Gtk::ContentFit::CONTAIN);
    video_.set_visible(false);
    accessibleName(video_, "Video view");
    viewport_.append(video_);
    message_.set_text(initialMessage(product_));
    message_.add_css_class("view-message");
    message_.add_css_class("dim-label");
    message_.set_wrap(true);
    message_.set_justify(Gtk::Justification::CENTER);
    message_.set_halign(Gtk::Align::CENTER);
    message_.set_valign(Gtk::Align::CENTER);
    message_.set_can_target(false);
    view_.add_overlay(message_);
    fullscreenControls_.set_valign(Gtk::Align::END);
    fullscreenControls_.add_css_class("fullscreen");
    fullscreenControls_.set_visible(false);
    view_.add_overlay(fullscreenControls_);

    // WVista Image_Click and the mpv mouse bindings: click pauses/resumes video (and shows images' fullscreen
    // controls), double-click toggles fullscreen, right-click pauses video. A double-click also delivers its
    // first click, so the second press toggles the pause back.
    auto click = Gtk::GestureClick::create();
    click->set_button(0);
    click->signal_released().connect([this, click](int presses, double, double) {
        const auto pressed = click->get_current_button();
        start([&] {
            if (pressed == GDK_BUTTON_SECONDARY) {
                if (video_.get_visible() && presses == 1) playPause();
                return;
            }
            if (pressed != GDK_BUTTON_PRIMARY || dragMoved_) return;
            if (video_.get_visible() && presses <= 2) clickVideo();
            if (presses == 2) toggleFullscreen();
            else if (!video_.get_visible()) toggleFullscreenControls();
        });
    });
    viewport_.add_controller(click);
}

void Window::buildControls()
{
    controlsDock_.set_margin_top(7);
    controls_.add_css_class("controls");
    auto* header = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 0);
    fileHeading_.set_text("No file open");
    fileHeading_.set_xalign(0);
    fileHeading_.set_hexpand(true);
    fileHeading_.set_ellipsize(Pango::EllipsizeMode::END);
    fileHeading_.add_css_class("semibold");
    header->append(fileHeading_);
    stateLabel_.set_text(playbackState_);
    stateLabel_.add_css_class("dim-label");
    stateLabel_.set_margin_start(12);
    stateLabel_.set_margin_end(8);
    header->append(stateLabel_);
    infoButton_.add_css_class("flat");
    infoButton_.signal_clicked().connect([this] { start([this] { toggleInfo(); }); });
    header->append(infoButton_);
    controls_.append(*header);

    infoLines_.set_margin_top(4);
    infoLines_.set_margin_bottom(4);
    for (auto* line : {&infoFormat_, &infoColor_, &infoAudio_, &infoPath_}) {
        line->set_xalign(0);
        line->set_ellipsize(Pango::EllipsizeMode::END);
        infoLines_.append(*line);
    }
    auto* metadata = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 0);
    metadataStatus_.set_text("Open a file to read its metadata.");
    metadataStatus_.set_xalign(0);
    metadataStatus_.set_wrap(true);
    metadataStatus_.add_css_class("dim-label");
    metadataStatus_.set_margin_top(4);
    metadataStatus_.set_margin_bottom(4);
    metadata->append(metadataStatus_);
    metadataGrid_.add_css_class("metadata-grid");
    accessibleName(metadataGrid_, "EXIF and media metadata");
    metadataScroll_.set_child(metadataGrid_);
    metadataScroll_.set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::AUTOMATIC);
    metadataScroll_.set_propagate_natural_height(true);
    metadataScroll_.set_max_content_height(180);
    metadataScroll_.add_css_class("panel");
    metadataScroll_.add_css_class("surface");
    metadataScroll_.set_visible(false);
    metadata->append(metadataScroll_);
    metadataExpander_.set_child(*metadata);
    metadataExpander_.set_margin_top(6);
    metadataExpander_.property_expanded().signal_changed().connect([this] { start([this] { ensureMetadata(); }); });
    infoLines_.append(metadataExpander_);
    controls_.append(infoLines_);

    auto* seekRow = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 0);
    position_.set_range(0, 1);
    position_.set_draw_value(false);
    position_.set_hexpand(true);
    position_.set_sensitive(false);
    accessibleName(position_, "Playback position");
    // A legacy controller sees the release even after the scale's own drag gesture claims the pointer.
    auto pointer = Gtk::EventControllerLegacy::create();
    pointer->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    pointer->signal_event().connect([this](const Glib::RefPtr<const Gdk::Event>& event) {
        const auto type = event->get_event_type();
        if (type == Gdk::Event::Type::BUTTON_PRESS || type == Gdk::Event::Type::TOUCH_BEGIN) {
            if (position_.get_sensitive()) seeking_ = true;
        } else if (seeking_ && (type == Gdk::Event::Type::BUTTON_RELEASE || type == Gdk::Event::Type::TOUCH_END ||
                                type == Gdk::Event::Type::TOUCH_CANCEL)) {
            // Let the scale apply the release position first.
            Glib::signal_idle().connect_once([this, alive = std::weak_ptr<int>(alive_)] {
                if (!alive.expired()) start([this] { finishSeek(); });
            });
        }
        return false;
    }, false);
    position_.add_controller(pointer);
    position_.signal_value_changed().connect([this] {
        if (updating_) return;
        if (seeking_) {
            if (player_) clock_.set_text(timeText(position_.get_value()) + " / " + timeText(player_->state().duration));
            return;
        }
        start([this] {
            if (player_ && player_->state().loaded) {
                eofHandled_ = false;
                player_->seek(position_.get_value(), true);
            }
        });
    });
    seekRow->append(position_);
    clock_.set_text("0:00 / 0:00");
    clock_.add_css_class("clock");
    clock_.set_width_chars(17);
    clock_.set_xalign(1);
    clock_.set_margin_start(10);
    seekRow->append(clock_);
    controls_.append(*seekRow);

    button(transportButtons_, "Previous file", "media-skip-backward-symbolic", [this] { start([this] { navigate(false); }); });
    button(transportButtons_, "Rewind", "media-seek-backward-symbolic", [this] { start([this] { seekBy(-5); }); },
           "Back five seconds");
    button(transportButtons_, "Stop", "media-playback-stop-symbolic", [this] { start([this] { stop(); }); });
    play_.add_css_class("flat");
    play_.signal_clicked().connect([this] { start([this] { playPause(); }); });
    transportButtons_.append(play_);
    setPlayIcon(false);
    button(transportButtons_, "Fast forward", "media-seek-forward-symbolic", [this] { start([this] { seekBy(5); }); },
           "Forward five seconds");
    button(transportButtons_, "Next file", "media-skip-forward-symbolic", [this] { start([this] { navigate(true); }); });
    for (auto* child = transportButtons_.get_first_child(); child; child = child->get_next_sibling())
        child->add_css_class("transport-accent");
    autoSizeButton_.set_tooltip_text("Images only: 1:1 while the image fits the view, otherwise fit it (Ctrl+Enter)");
    actualSizeButton_.set_tooltip_text("Images only: one image pixel per screen pixel (1)");
    fitButton_.set_tooltip_text("Images only: fit the entire image in the view, enlarging a small one (0)");
    for (auto [button, sizing] : {std::pair{&autoSizeButton_, ImageSizing::Auto}, std::pair{&actualSizeButton_, ImageSizing::Actual},
                                  std::pair{&fitButton_, ImageSizing::Fit}}) {
        button->add_css_class("sizing-button");
        button->signal_clicked().connect([this, sizing] {
            if (!updating_) start([this, sizing] { setSizing(sizing); });
        });
    }
    zoomLabel_.add_css_class("dim-label");
    zoomLabel_.add_css_class("zoom-text");
    zoomLabel_.set_tooltip_text("Image scale. Ctrl+wheel or Ctrl+Plus / Minus zooms; drag the image or press W, A, S, D to move it");
    subtitlesButton_.set_sensitive(false);
    subtitlesButton_.set_tooltip_text("No subtitles available");
    accessibleName(subtitlesButton_, "Toggle subtitles");
    subtitlesButton_.signal_clicked().connect([this] {
        start([this] {
            updateSubtitleControls();
            setSubtitlesVisible(!subtitlesShown_);
            play_.grab_focus();
        });
    });
    for (Gtk::Button* text : {static_cast<Gtk::Button*>(&autoSizeButton_), static_cast<Gtk::Button*>(&actualSizeButton_),
                              static_cast<Gtk::Button*>(&fitButton_), &subtitlesButton_}) {
        text->add_css_class("text-control");
        text->set_margin_start(2);
        transportButtons_.append(*text);
        if (text == &fitButton_) transportButtons_.append(zoomLabel_);
    }
    subtitleTracksButton_.set_icon_name("xvista-pan-down-symbolic");
    subtitleTracksButton_.add_css_class("flat");
    subtitleTracksButton_.add_css_class("icon-control");
    subtitleTracksButton_.set_sensitive(false);
    subtitleTracksButton_.set_tooltip_text("Select subtitle track");
    accessibleName(subtitleTracksButton_, "Select subtitle track");
    subtitleTracksButton_.set_create_popup_func([this] { showSubtitleTracks(); });
    transportButtons_.append(subtitleTracksButton_);

    mute_.add_css_class("flat");
    mute_.signal_clicked().connect([this] { start([this] { toggleMute(); }); });
    playbackOptions_.append(mute_);
    volume_.set_range(0, MaxVolume);
    volume_.set_increments(1, 5);
    volume_.set_round_digits(0);
    volume_.set_draw_value(false);
    volume_.set_size_request(120, -1);
    volume_.set_valign(Gtk::Align::CENTER);
    volume_.set_tooltip_text("Volume");
    accessibleName(volume_, "Volume");
    volume_.signal_value_changed().connect([this] {
        volumeText_.set_text(std::to_string(static_cast<int>(std::lround(volume_.get_value()))) + "%");
        if (updating_) return;
        settings_.volume = std::round(volume_.get_value());
        if (player_) player_->setVolume(settings_.volume);
    });
    playbackOptions_.append(volume_);
    volumeText_.set_width_chars(4);
    volumeText_.set_xalign(1);
    playbackOptions_.append(volumeText_);
    mode_.set_model(Gtk::StringList::create(std::vector<Glib::ustring>(std::begin(ModeLabels), std::end(ModeLabels))));
    mode_.set_size_request(125, -1);
    mode_.set_margin_start(6);
    mode_.set_margin_end(6);
    mode_.set_valign(Gtk::Align::CENTER);
    mode_.set_tooltip_text("Folder playback order");
    accessibleName(mode_, "Playback mode");
    mode_.property_selected().signal_changed().connect([this] {
        if (!updating_ && mode_.get_selected() < std::size(ModeLabels)) settings_.mode = static_cast<PlaybackMode>(mode_.get_selected());
    });
    playbackOptions_.append(mode_);
    button(playbackOptions_, "Fullscreen", "view-fullscreen-symbolic", [this] { start([this] { toggleFullscreen(); }); },
           "Fullscreen (F11); Esc returns to the main window");
    for (auto* child = playbackOptions_.get_first_child(); child; child = child->get_next_sibling())
        if (dynamic_cast<Gtk::Button*>(child)) child->add_css_class("transport-accent");

    // WVista TransportLayout: the playback options move to a second row when both groups do not fit.
    transportRow_.set_margin_top(4);
    transportRow_.append(transportButtons_);
    auto* spacer = Gtk::make_managed<Gtk::Box>();
    spacer->set_hexpand(true);
    transportRow_.append(*spacer);
    transportRow_.append(playbackOptions_);
    controls_.append(transportRow_);
    transportWrap_.set_halign(Gtk::Align::END);
    transportWrap_.set_visible(false);
    controls_.append(transportWrap_);
    controlsDock_.append(controls_);
}

void Window::buildStatusBar()
{
    statusBar_.add_css_class("status-bar");
    status_.set_text("Ready");
    status_.set_xalign(0);
    status_.set_ellipsize(Pango::EllipsizeMode::END);
    status_.set_hexpand(true);
    statusBar_.append(status_);
    statusBar_.append(*Gtk::make_managed<Gtk::Separator>(Gtk::Orientation::VERTICAL));
    statusBar_.append(folderSummary_);
    root_.append(statusBar_);
}

bool Window::isDark() const
{
    return settings_.theme == AppTheme::Dark || (settings_.theme == AppTheme::System && systemDark_);
}

void Window::applyAppearance()
{
    const bool dark = isDark();
    // A "-dark" system theme ignores prefer-dark, so forced Light/Dark also picks the matching theme variant.
    auto themeName = systemTheme_;
    if (settings_.theme != AppTheme::System && !themeName.empty()) {
        const auto variant = lowerText(themeName).find("-dark");
        auto base = themeName;
        if (variant != std::string::npos) base.erase(variant, 5);
        const auto installed = [](const std::string& name) {
            if (name == "Adwaita" || name == "Default") return true;
            for (const auto& dir : {std::filesystem::path(Glib::get_user_data_dir()) / "themes",
                                    std::filesystem::path(Glib::get_home_dir()) / ".themes",
                                    std::filesystem::path("/usr/share/themes"), std::filesystem::path("/usr/local/share/themes")}) {
                std::error_code ignored;
                if (std::filesystem::is_directory(dir / name / "gtk-4.0", ignored)) return true;
            }
            return false;
        };
        if (dark && variant == std::string::npos && installed(base + "-dark")) themeName = base + "-dark";
        else if (!dark && variant != std::string::npos) themeName = installed(base) ? base : "Adwaita";
    }
    g_object_set(gtk_settings_get_default(), "gtk-theme-name", themeName.empty() ? nullptr : themeName.c_str(),
                 "gtk-application-prefer-dark-theme", dark, nullptr);
    const auto* accent = AccentColors[std::clamp(static_cast<int>(settings_.accent), 0, 4)];
    // The dark palette matches XPlayer's, a little darker than WVista's.
    const std::string window = dark ? "#121519" : "#F3F4F6";
    const std::string surface = dark ? "#1A1D23" : "#FFFFFF";
    const std::string header = dark ? "#20242C" : "#F5F6F8";
    const std::string hover = dark ? "#2C323D" : "#E9EDF3";
    const std::string border = dark ? "#3A414D" : "#D5D9DF";
    const std::string grid = dark ? "#282D36" : "#EEF0F3";
    const std::string text = dark ? "#F0F3F8" : "#202A36";
    const std::string muted = dark ? "#B5BFCE" : "#586575";
    const std::string selection = dark ? accent[4] : accent[3];
    const std::string accentText = dark ? accent[5] : accent[0];
    std::ostringstream css;
    css << "window.xvista, window.xvista > box { background-color: " << window << "; color: " << text << "; }\n"
        << ".xvista .surface, .xvista .surface listview, .xvista .surface viewport { background-color: " << surface
        << "; color: " << text << "; }\n"
        << ".xvista .panel, .xvista .controls, .xvista .view-panel { border-color: " << border << "; }\n"
        << ".xvista .view-panel { background-color: " << window << "; border: 1px solid " << border << "; }\n"
        << "window.xvista.fullscreen-mode .view-panel { border-width: 0; }\n"
        << ".xvista .panel-header, .xvista .controls, .xvista .status-bar, .xvista popovermenubar { background-color: "
        << header << "; border-color: " << border << "; }\n"
        << ".xvista listview row:hover { background-color: " << hover << "; }\n"
        << ".xvista listview row:selected { background-color: " << selection << "; color: " << text << "; }\n"
        << ".xvista .glyph, .xvista .accent-text, .xvista .transport-accent { color: " << accentText << "; }\n"
        << ".xvista .about-title { color: " << accentText << "; font-size: 16pt; font-weight: bold; }\n"
        << ".xvista .kind-switch { background-color: " << (dark ? "#14171C" : grid) << "; }\n"
        << ".xvista .kind-switch .kind-button { color: " << muted << "; }\n"
        << ".xvista .kind-switch .kind-button:hover { background-color: " << hover << "; color: " << text << "; }\n"
        << ".xvista .kind-switch .kind-button.kind-active { background-color: " << (dark ? "#333A47" : surface) << "; color: "
        << accentText << "; }\n"
        << ".xvista .folder-tabs { background-color: " << header << "; border-color: " << border << "; }\n"
        << ".xvista .folder-tabs .tab-button { color: " << muted << "; }\n"
        << ".xvista .folder-tabs .tab-button:hover { background-color: " << hover << "; color: " << text << "; }\n"
        << ".xvista .folder-tabs .tab-button:checked { background-color: " << surface << "; color: " << text
        << "; border-top-color: " << accentText << "; }\n"
        << ".xvista .folder-tabs .tab-button:checked .tab-icon { color: " << accentText << "; }\n"
        << ".xvista .sizing-button:checked { background-color: " << selection << "; color: " << accentText
        << "; box-shadow: inset 0 0 0 1px " << accentText << "; }\n"
        << ".xvista .dim-label { color: " << muted << "; opacity: 1; }\n"
        << ".xvista .subtitles-off:not(:disabled) { color: " << muted << "; }\n"
        << ".xvista .subtitles-on:not(:disabled) { color: " << accentText << "; }\n"
        << ".xvista .metadata-grid .metadata-header { background-color: " << header << "; }\n"
        << ".xvista .metadata-grid .metadata-cell { border-color: " << grid << "; }\n"
        << ".xvista scale > trough { min-height: 4px; border: none; border-radius: 2px; background-color: " << border << "; }\n"
        // GTK adds .fine-tune while dragging; Yaru's -3px trough margin would make the 4px trough negative.
        << ".xvista scale.fine-tune > trough { margin: 0; border-radius: 2px; }\n"
        << ".xvista scale.fine-tune > trough > highlight { border-radius: 2px; }\n"
        << ".xvista scale > trough > highlight, .xvista scale > trough > highlight:disabled { margin: 0; border: none; "
           "border-radius: 2px; background-color: " << accentText << "; }\n"
        << ".xvista scale:disabled > trough > highlight { background-color: " << border << "; }\n"
        << ".xvista scale > trough > slider { min-width: 14px; min-height: 14px; margin: -6px; border: 1px solid " << border
        << "; border-radius: 50%; box-shadow: none; background-color: " << surface << "; background-image: radial-gradient(circle, "
        << accentText << " 3px, " << surface << " 4px); }\n"
        << ".xvista scale > trough > slider:hover { background-image: radial-gradient(circle, " << accentText << " 4px, "
        << surface << " 5px); }\n"
        << ".xvista scale:focus-visible > trough { outline-color: " << accent[0] << "; }\n"
        << ".xvista scale:disabled > trough > slider { background-image: none; }\n"
        << ".xvista dropdown:focus-within > button { outline-color: " << accent[0] << "; }\n";
    appearance_->load_from_data(css.str());
}

void Window::start(const std::function<void()>& operation)
{
    try { operation(); }
    catch (const Cancelled&) {}
    catch (const std::exception& error) { showError(error.what()); }
}

void Window::setStatus(const std::string& text)
{
    status_.set_text(text);
    status_.set_tooltip_text(text);
}

void Window::setMessage(const std::string& text)
{
    message_.set_text(text);
    message_.set_visible(true);
}

void Window::setPlaybackState(const std::string& text)
{
    playbackState_ = text;
    stateLabel_.set_text(text);
}

void Window::setPlayIcon(bool playing)
{
    buttonIcon(play_, "Play or pause", playing ? "media-playback-pause-symbolic" : "media-playback-start-symbolic",
               "Play / pause video or image slideshow");
}

bool Window::isVideo(const std::optional<std::string>& path) const
{
    return path && knownMediaKind(*path) == MediaKind::Video;
}

bool Window::isImage(const std::optional<std::string>& path) const
{
    return path && knownMediaKind(*path) == MediaKind::Image;
}

void Window::showError(const std::string& message)
{
    if (closing_) return;
    console() << message << '\n';
    setStatus(message);
    slideShow_ = false;
    video_.set_visible(false);
    imageScroll_.set_visible(false);
    setMessage(message);
    if (fullscreen_) exitFullscreen();
    setPlaybackState("Error");
    mediaFailed_ = true;
    mediaCancel_->cancel();
    prefetchCancel_->cancel();
    prefetchKey_.clear();
    position_.set_sensitive(false);
    setPlayIcon(false);
    if (player_ && !player_->state().path.empty()) player_->stop();
}

void Window::openPath(const std::string& rawPath, bool restore)
{
    const auto path = std::filesystem::absolute(rawPath).lexically_normal().string();
    if (std::filesystem::is_directory(path)) {
        browse(path, settings_.kind);
        return;
    }
    if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("The selected file no longer exists.");
    const auto refusal = product_.refusal(path);
    if (!refusal.empty()) {
        // A dialog rather than showError, so whatever is on screen keeps playing;
        // a refused start-up file still opens its folder in this product's kind.
        showNotice(refusal);
        if (!folder_) browse(std::filesystem::path(path).parent_path().string(), settings_.kind);
        return;
    }
    const auto kind = mediaKind(path);
    if (!kind) throw std::runtime_error("This file extension is not supported.");
    const auto open = [this, path, restore, kind] {
        openMedia(path, restore && kind == MediaKind::Video, restore ? settings_.position : 0);
    };
    const auto parent = std::filesystem::path(path).parent_path().string();
    if (!folder_ || folder_->path != parent || folder_->kind != *kind) browse(parent, *kind, false, open);
    else open();
}

void Window::browse(const std::string& rawPath, MediaKind kind, bool autoSelect, Completion then,
                    std::optional<std::string> fromChild)
{
    const auto path = std::filesystem::absolute(rawPath).lexically_normal().string();
    folderCancel_->cancel();
    folderCancel_ = std::make_shared<CancelToken>();
    const auto cancel = folderCancel_;
    pendingTab_.reset();
    rememberCurrent();
    // Going up keeps the file on screen; the parent's list shows the folder that was left selected.
    const bool keep = fromChild && currentPath_ && folder_ && folder_->kind == kind;
    if (!keep) {
        mediaCancel_->cancel();
        prefetchCancel_->cancel();
        prefetchKey_.clear();
        slideShow_ = false;
        if (player_) player_->stop();
        currentPath_.reset();
        resetMetadata();
        mediaFailed_ = false;
        currentImage_.reset();
    shownImage_.reset();
    zoom_.reset();
        photo_.setTexture(nullptr);
        video_.set_visible(false);
        imageScroll_.set_visible(false);
        setMessage("Reading folder...");
    }
    setStatus("Opening " + path);
    background([this, path, kind, autoSelect, keep, fromChild, cancel, then = std::move(then)]() -> Completion {
        std::shared_ptr<FolderView> result;
        try { result = std::make_shared<FolderView>(readFolder(path, kind, cancel.get())); }
        catch (const Cancelled&) { return {}; }
        catch (const std::exception& error) {
            return [this, cancel, message = std::string(error.what())] {
                if (cancel->cancelled() || closing_) return;
                pendingTab_.reset();
                updateTabs();
                showError(message);
            };
        }
        return [this, result, kind, autoSelect, keep, fromChild, cancel, then] {
            if (cancel->cancelled() || closing_) return;
            start([&] {
                if (windowKind_ != kind) {
                    rememberPlacement();
                    windowKind_ = kind;
                    restorePlacement();
                }
                folder_ = std::move(*result);
                order_.reset();
                settings_.kind = kind;
                settings_.lastFolder = folder_->path;
                if (pendingTab_ && pendingTab_->first == kind) activeTab(settings_, kind) = pendingTab_->second;
                pendingTab_.reset();
                folderTabs(settings_, kind)[static_cast<std::size_t>(activeTab(settings_, kind))] = folder_->path;
                rebuildEntries();
                refreshBindings();
                updateTabs();
                (kind == MediaKind::Image ? imagesButton_ : videosButton_).add_css_class("kind-active");
                (kind == MediaKind::Image ? videosButton_ : imagesButton_).remove_css_class("kind-active");
                setStatus(folder_->path);
                if (keep) {
                    if (currentPath_) order_.select(*currentPath_);
                } else {
                    setPlaybackState("Stopped");
                    setInfo(infoFormat_, "");
                    setInfo(infoColor_, "");
                    setInfo(infoAudio_, "");
                    position_.set_sensitive(false);
                    setMessage(folder_->files.empty()
                        ? std::string("No ") + (kind == MediaKind::Image ? "image" : "video") + " files in this folder."
                        : "Select a file to view.");
                }
                if (fromChild) {
                    for (guint i = 0; i < folder_->entries.size(); ++i) {
                        if (folder_->entries[i].directory && folder_->entries[i].path == *fromChild) {
                            selecting_ = true;
                            entrySelection_->set_selected(i);
                            selecting_ = false;
                            scrollToRow(entries_, i, true);
                            break;
                        }
                    }
                }
                if (autoSelect && !then && !keep && !currentPath_) resumeFolder();
                if (then) then();
            });
        };
    });
}

void Window::resumeFolder()
{
    if (!folder_) return;
    const auto* memory = recallFolder(settings_, folder_->kind, folder_->path);
    const auto target = resumeTarget(folder_->files, memory ? std::optional<std::string>(memory->file) : std::nullopt);
    if (!target) {
        // No media here: select the first subfolder instead of "..".
        for (guint i = 0; i < folder_->entries.size(); ++i) {
            if (folder_->entries[i].directory && !folder_->entries[i].parent) {
                selecting_ = true;
                entrySelection_->set_selected(i);
                selecting_ = false;
                scrollToRow(entries_, i, true);
                break;
            }
        }
        return;
    }
    const bool exact = memory && *target == memory->file;
    const bool video = folder_->kind == MediaKind::Video;
    // Videos are loaded paused so entering a folder or switching tabs never starts sound by itself.
    openMedia(*target, video, exact && video ? memory->position : 0);
    if (memory && !exact) setStatus("The last viewed file is no longer available: " + memory->file);
}

void Window::rememberCurrent()
{
    if (!currentPath_) return;
    const auto kind = knownMediaKind(*currentPath_);
    if (!kind) return;
    double position = 0;
    if (*kind == MediaKind::Video && player_) {
        const auto state = player_->state();
        if (state.loaded && state.path == *currentPath_ && !state.ended) position = state.position;
    }
    rememberFile(settings_, *kind, *currentPath_, position);
}

void Window::switchTab(int index)
{
    const auto kind = settings_.kind;
    if (index == activeTab(settings_, kind) && folder_ && folder_->kind == kind) {
        updateTabs();
        return;
    }
    browse(tabFolder(settings_, kind, index), kind);
    pendingTab_ = std::make_pair(kind, index);
}

void Window::switchKind(MediaKind kind)
{
    if (folder_ && folder_->kind == kind) return;
    browse(tabFolder(settings_, kind, activeTab(settings_, kind)), kind);
}

void Window::updateTabs()
{
    const auto kind = folder_ ? folder_->kind : settings_.kind;
    const int active = activeTab(settings_, kind);
    const bool wasUpdating = updating_;
    updating_ = true;
    for (int i = 0; i < FolderTabCount; ++i) {
        const auto folder = tabFolder(settings_, kind, i);
        auto name = std::filesystem::path(folder).filename().string();
        if (folder == g_get_home_dir()) name = "Home";
        if (name.empty()) name = folder;
        tabLabels_[static_cast<std::size_t>(i)].set_text(name);
        tabButtons_[static_cast<std::size_t>(i)].set_tooltip_text(folder);
        tabButtons_[static_cast<std::size_t>(i)].set_active(i == active);
    }
    updating_ = wasUpdating;
}

void Window::openMedia(const std::string& path, bool paused, double position)
{
    cancelSeek();
    folderCancel_->cancel();
    if (pendingTab_) {
        pendingTab_.reset();
        updateTabs();
    }
    mediaCancel_->cancel();
    mediaCancel_ = std::make_shared<CancelToken>();
    const auto cancel = mediaCancel_;
    currentPath_ = path;
    resetMetadata(path);
    mediaFailed_ = false;
    currentImage_.reset();
    shownImage_.reset();
    zoom_.reset();
    eofHandled_ = false;
    setInfo(infoFormat_, "");
    setInfo(infoColor_, "");
    setInfo(infoAudio_, "");
    setPlaybackState("Loading");
    setMessage("Opening " + fileName(path) + "...");
    setStatus(path);
    selectEntry(path);
    order_.select(path);
    refreshBindings();
    if (isImage(path)) {
        if (player_) player_->stop();
        video_.set_visible(false);
        imageScroll_.set_visible(true);
        const auto size = previewSize();
        const bool actual = settings_.sizing == ImageSizing::Actual;
        background([this, path, size, actual, cancel]() -> Completion {
            std::shared_ptr<const ImageFrame> frame;
            try { frame = images_.load(path, size.first, size.second, actual, cancel.get()); }
            catch (const Cancelled&) { return {}; }
            catch (const std::exception& error) {
                return [this, cancel, message = std::string(error.what())] {
                    if (!cancel->cancelled() && !closing_) showError(message);
                };
            }
            return [this, frame, path, size, cancel] {
                if (cancel->cancelled() || closing_) return;
                start([&] {
                    loadedSize_ = size;
                    showImage(frame, path);
                    queuePrefetch(path, size);
                    ensureMetadata();
                });
            };
        });
    } else {
        photo_.setTexture(nullptr);
        imageScroll_.set_visible(false);
        video_.set_visible(true);
        ensurePlayer();
        player_->setVolume(settings_.volume);
        player_->setMuted(settings_.muted);
        player_->open(path, paused, position);
    }
}

void Window::showImage(const std::shared_ptr<const ImageFrame>& frame, const std::string& path)
{
    currentImage_ = frame;
    shownImage_ = frame;
    zoom_.reset();
    pendingScroll_.reset();
    detailKey_.clear();
    photo_.setTexture(frame->texture.get());
    setImageSizing();
    scrollImageTo(0, 0);
    message_.set_visible(false);
    setInfo(infoFormat_, frame->format + " | " + std::to_string(frame->width) + " x " + std::to_string(frame->height) + " | " +
            std::to_string(frame->depth) + "-bit | " + grouped(std::llround(static_cast<double>(frame->fileSize) / 1024)) + " KB");
    setInfo(infoColor_, frame->colorDescription);
    setInfo(infoAudio_, frame->format == "Heic" || frame->format == "Heif"
        ? (frame->toneMapped ? "HDR primary image rendered to SDR; auxiliary gain maps are not applied."
                             : "Primary SDR rendition; auxiliary HDR gain maps are not applied on SDR.")
        : frame->format == "Gif" || frame->format == "Tiff" ? "First image/frame; animation and multi-page navigation are not enabled."
        : "Image");
    setPlaybackState(slideShow_ ? "Slideshow" : "Image");
    setPlayIcon(slideShow_);
    std::size_t index = 0;
    if (folder_) index = std::find(folder_->files.begin(), folder_->files.end(), path) - folder_->files.begin();
    clock_.set_text(std::to_string(folder_ && index < folder_->files.size() ? index + 1 : 0) + " / " +
                    std::to_string(folder_ ? folder_->files.size() : 0));
    position_.set_sensitive(false);
    setStatus(frame->toneMapped ? "HDR image tone-mapped to SDR sRGB" : "SDR sRGB image");
}

std::pair<int, int> Window::previewSize() const
{
    double scale = get_scale_factor();
    if (const auto* native = get_native()) {
        if (const auto surface = native->get_surface()) scale = gdk_surface_get_scale(const_cast<GdkSurface*>(surface->gobj()));
    }
    const auto side = [scale](int logical) {
        return static_cast<int>(std::clamp(std::ceil(logical * scale / 128) * 128, 256.0, 4096.0));
    };
    return {side(view_.get_width()), side(view_.get_height())};
}

void Window::queuePrefetch(const std::string& path, std::pair<int, int> size)
{
    if (!folder_) return;
    const auto& files = folder_->files;
    const auto found = std::find(files.begin(), files.end(), path);
    if (found == files.end() || found + 1 == files.end()) return;
    const auto next = *(found + 1);
    const bool actual = settings_.sizing == ImageSizing::Actual;
    const auto key = next + "|" + std::to_string(size.first) + "x" + std::to_string(size.second) + "|" + (actual ? "1" : "0");
    if (key == prefetchKey_) return;
    prefetchCancel_->cancel();
    prefetchCancel_ = std::make_shared<CancelToken>();
    prefetchKey_ = key;
    background([this, next, size, actual, cancel = prefetchCancel_]() -> Completion {
        try { images_.load(next, size.first, size.second, actual, cancel.get()); }
        catch (const Cancelled&) {}
        catch (const std::exception& error) { console() << "could not prefetch " << next << ": " << error.what() << '\n'; }
        return {};
    });
}

void Window::ensurePlayer()
{
    if (player_) return;
    player_ = std::make_unique<VideoPlayer>(settings_.hardwareDecoding);
    player_->setSubtitlesVisible(subtitlesShown_);
    if (GdkPaintable* paintable = player_->paintable()) gtk_picture_set_paintable(video_.gobj(), paintable);
    else
        player_->onFrame = [this](GdkTexture* texture) {
            gtk_picture_set_paintable(video_.gobj(), texture ? GDK_PAINTABLE(texture) : nullptr);
        };
    player_->onError = [this](const std::string& message) {
        const auto failedPath = player_->state().path;
        // WVista Dispatcher.BeginInvoke: never stop the player from inside its own bus callback.
        Glib::signal_idle().connect_once([this, message, failedPath, alive = std::weak_ptr<int>(alive_)] {
            if (alive.expired()) return;
            if (isVideo(currentPath_) && (failedPath.empty() || failedPath == *currentPath_)) showError(message);
        });
    };
}

double Window::surfaceScale() const
{
    double scale = get_scale_factor();
    if (const auto* native = get_native()) {
        if (const auto surface = native->get_surface()) scale = gdk_surface_get_scale(const_cast<GdkSurface*>(surface->gobj()));
    }
    return scale > 0 ? scale : 1;
}

double Window::fitScale() const
{
    if (!shownImage_ || shownImage_->width <= 0 || shownImage_->height <= 0) return 1;
    const double scale = surfaceScale();
    return std::max(1e-6, std::min(imageScroll_.get_width() * scale / shownImage_->width,
                                   imageScroll_.get_height() * scale / shownImage_->height));
}

double Window::displayScale() const
{
    if (!shownImage_ || shownImage_->width <= 0 || shownImage_->height <= 0) return 1;
    if (zoom_) return *zoom_;
    switch (settings_.sizing) {
    case ImageSizing::Actual: return static_cast<double>(shownImage_->pixelWidth) / shownImage_->width;
    case ImageSizing::Fit: return fitScale();
    default: return std::min(fitScale(), 1.0);
    }
}

// Fit, and Auto for an image larger than the view, scale the picture to the view; the others size it explicitly.
bool Window::scrolling() const
{
    if (!shownImage_) return false;
    return zoom_ || settings_.sizing == ImageSizing::Actual || (settings_.sizing == ImageSizing::Auto && fitScale() >= 1);
}

bool Window::pannable() const
{
    if (!scrolling() || !imageScroll_.get_visible()) return false;
    const double scale = surfaceScale(), shown = displayScale() / scale;
    return shownImage_->width * shown > imageScroll_.get_width() + 0.5 || shownImage_->height * shown > imageScroll_.get_height() + 0.5;
}

void Window::setImageSizing()
{
    if (!shownImage_) {
        updateSizingControls();
        return;
    }
    if (scrolling()) {
        // A shrinkable picture requests only its size request, so 1:1 is one image pixel per device pixel.
        const double logical = displayScale() / surfaceScale();
        photo_.setDisplaySize(std::max(1, static_cast<int>(std::lround(shownImage_->width * logical))),
                              std::max(1, static_cast<int>(std::lround(shownImage_->height * logical))));
        photo_.set_halign(Gtk::Align::CENTER);
        photo_.set_valign(Gtk::Align::CENTER);
        imageScroll_.set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::AUTOMATIC);
    } else {
        photo_.clearDisplaySize();
        photo_.set_halign(Gtk::Align::FILL);
        photo_.set_valign(Gtk::Align::FILL);
        imageScroll_.set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::NEVER);
    }
    gtk_widget_set_cursor_from_name(GTK_WIDGET(photo_.gobj()), pannable() ? "grab" : nullptr);
    updateSizingControls();
}

/*
 * Zooms between a quarter of the smaller of Fit and 1:1 and 3200 %, stopping at 100 % and at the fitted size on
 * the way through so both are easy to land on. The image point under the anchor stays under it.
 */
void Window::zoomBy(double factor, std::optional<std::pair<double, double>> anchor)
{
    if (!shownImage_ || !imageScroll_.get_visible() || shownImage_->width <= 0 || shownImage_->height <= 0) return;
    const double before = displayScale(), fit = fitScale();
    double after = std::clamp(before * factor, std::min(fit, 1.0) / 4, std::max(32.0, fit));
    double nearest = after;
    for (const double stop : {1.0, fit}) {
        const bool crossed = (before < stop && after > stop) || (before > stop && after < stop);
        if (crossed && std::abs(std::log(stop / before)) < std::abs(std::log(nearest / before))) nearest = stop;
    }
    after = nearest;
    if (std::abs(after - before) < before * 1e-9) return;
    const double scale = surfaceScale();
    const double viewWidth = imageScroll_.get_width(), viewHeight = imageScroll_.get_height();
    const auto [x, y] = anchor.value_or(std::pair{viewWidth / 2, viewHeight / 2});
    // In logical pixels: the image is centred along a direction it fits in, otherwise scrolled.
    const auto origin = [](double shown, double view, double scrolled) { return shown <= view ? (view - shown) / 2 : -scrolled; };
    const double width = shownImage_->width * before / scale, height = shownImage_->height * before / scale;
    const double u = (x - origin(width, viewWidth, imageScroll_.get_hadjustment()->get_value())) / before;
    const double v = (y - origin(height, viewHeight, imageScroll_.get_vadjustment()->get_value())) / before;
    zoom_ = after;
    setImageSizing();
    scrollImageTo(u * after - x, v * after - y);
    loadDetail();
}

void Window::pan(int dx, int dy)
{
    const auto h = imageScroll_.get_hadjustment(), v = imageScroll_.get_vadjustment();
    const double stepX = std::max(48.0, imageScroll_.get_width() / 10.0), stepY = std::max(48.0, imageScroll_.get_height() / 10.0);
    scrollImageTo(h->get_value() + dx * stepX, v->get_value() + dy * stepY);
}

// The picture is resized on the next layout, so a scroll position beyond the current range waits for it.
void Window::scrollImageTo(double x, double y)
{
    pendingScroll_ = std::pair{x, y};
    applyPendingScroll();
}

void Window::applyPendingScroll()
{
    if (!pendingScroll_ || !shownImage_) return;
    const auto h = imageScroll_.get_hadjustment(), v = imageScroll_.get_vadjustment();
    const double logical = scrolling() ? displayScale() / surfaceScale() : 0;
    const double width = std::lround(shownImage_->width * logical), height = std::lround(shownImage_->height * logical);
    const double maxX = std::max(0.0, width - imageScroll_.get_width()), maxY = std::max(0.0, height - imageScroll_.get_height());
    const auto [x, y] = *pendingScroll_;
    h->set_value(std::clamp(x, 0.0, maxX));
    v->set_value(std::clamp(y, 0.0, maxY));
    // Done once the adjustments cover the new picture size.
    if (h->get_upper() + 1 >= std::max(width, h->get_page_size()) && v->get_upper() + 1 >= std::max(height, v->get_page_size()))
        pendingScroll_.reset();
}

// Shows the sizing mode as a pressed button unless zoomed, and the scale beside it.
void Window::updateSizingControls()
{
    const bool image = shownImage_ && imageScroll_.get_visible() && isImage(currentPath_);
    updating_ = true;
    autoSizeButton_.set_active(image && !zoom_ && settings_.sizing == ImageSizing::Auto);
    actualSizeButton_.set_active(image && !zoom_ && settings_.sizing == ImageSizing::Actual);
    fitButton_.set_active(image && !zoom_ && settings_.sizing == ImageSizing::Fit);
    updating_ = false;
    zoomLabel_.set_text(image ? std::to_string(std::lround(displayScale() * 100)) + " %" : "");
}

// Zooming past the decoded resolution loads a sharper frame: the image at full size, or scaled to about
// 24 megapixels when larger, the 1:1 limit.
void Window::loadDetail()
{
    if (!currentPath_ || !shownImage_ || !zoom_ || shownImage_->width <= 0) return;
    if (*zoom_ <= static_cast<double>(shownImage_->pixelWidth) / shownImage_->width * 1.001) return;
    const double pixels = static_cast<double>(shownImage_->width) * shownImage_->height;
    const bool full = pixels <= 24e6;
    const double shrink = full ? 1.0 : std::sqrt(24e6 / pixels);
    const int width = static_cast<int>(std::ceil(shownImage_->width * shrink));
    const int height = static_cast<int>(std::ceil(shownImage_->height * shrink));
    const auto path = *currentPath_;
    const auto key = path + "|" + std::to_string(width) + "x" + std::to_string(height);
    if (key == detailKey_) return;
    detailKey_ = key;
    background([this, path, width, height, full, cancel = mediaCancel_]() -> Completion {
        std::shared_ptr<const ImageFrame> frame;
        try { frame = images_.load(path, width, height, full, cancel.get()); }
        catch (const Cancelled&) { return {}; }
        catch (const std::exception& error) {
            console() << "could not load detail for " << path << ": " << error.what() << '\n';
            return {};
        }
        return [this, frame, path, cancel] {
            if (cancel->cancelled() || closing_ || currentPath_ != path || !zoom_ || !frame) return;
            // The scale is kept per original pixel, so the view stays where it was.
            shownImage_ = frame;
            photo_.setTexture(frame->texture.get());
            setImageSizing();
        };
    });
}

void Window::refreshBindings()
{
    set_title(product_.title(currentPath_));
    fileHeading_.set_text(currentPath_ ? fileName(*currentPath_) : "No file open");
    fileHeading_.set_tooltip_text(currentPath_.value_or(""));
    setInfo(infoPath_, currentPath_.value_or(""));
    folderHeading_.set_text(folder_ ? std::filesystem::path(folder_->path).filename().string() : "Choose a folder");
    if (folder_ && folderHeading_.get_text().empty()) folderHeading_.set_text(folder_->path);
    folderHeading_.set_tooltip_text(folder_ ? folder_->path : "");
    folderSummary_.set_text(folder_ ? std::to_string(folder_->files.size()) +
                            (folder_->kind == MediaKind::Image ? " images" : " videos") : "");
}

void Window::rebuildEntries()
{
    std::vector<Glib::ustring> names;
    if (folder_) for (const auto& entry : folder_->entries) names.emplace_back(entry.name);
    selecting_ = true;
    entrySelection_->set_selected(GTK_INVALID_LIST_POSITION);
    entryNames_->splice(0, entryNames_->get_n_items(), names);
    entrySelection_->set_selected(GTK_INVALID_LIST_POSITION);
    selecting_ = false;
}

void Window::selectEntry(const std::string& path)
{
    guint position = GTK_INVALID_LIST_POSITION;
    if (folder_) {
        for (guint i = 0; i < folder_->entries.size(); ++i) {
            if (!folder_->entries[i].directory && folder_->entries[i].path == path) position = i;
        }
    }
    selecting_ = true;
    entrySelection_->set_selected(position);
    selecting_ = false;
    if (position != GTK_INVALID_LIST_POSITION) scrollToRow(entries_, position, false);
}

bool Window::poll()
{
    if (closing_) return false;
    reapWorkers();
    updateSubtitleControls();
    updateTransportLayout();
    clampSidebar();
    const auto now = std::chrono::steady_clock::now();
    if (view_.get_width() != viewWidth_ || view_.get_height() != viewHeight_) {
        viewWidth_ = view_.get_width();
        viewHeight_ = view_.get_height();
        resizeDue_ = now + std::chrono::milliseconds(250);
        // Auto switches between 1:1 and fitted as the view passes the image size, and the fitted scale changes.
        setImageSizing();
    }
    // WVista resizeTimer: Fit previews are decoded again for the new view size.
    if (resizeDue_ && now >= *resizeDue_) {
        resizeDue_.reset();
        if (currentPath_ && currentImage_ && settings_.sizing != ImageSizing::Actual && !zoom_ && previewSize() != loadedSize_) {
            const auto path = *currentPath_;
            start([&] { openMedia(path); });
        }
    }
    if (mediaFailed_) return true;
    if (slideShow_ && now >= slideDue_) {
        slideDue_ = now + std::chrono::seconds(3);
        start([this] { navigate(true, true); });
    }
    if (!isVideo(currentPath_) || !player_) return true;
    const auto state = player_->state();
    if (!state.loaded || state.path != *currentPath_) return true;
    start([this] { ensureMetadata(); });
    message_.set_visible(false);
    setPlaybackState(state.ended ? "Finished" : state.paused ? "Paused" : "Playing");
    setPlayIcon(!state.paused && !state.ended);
    if (!seeking_) {
        updating_ = true;
        position_.set_range(0, std::max(state.duration, 0.1));
        position_.set_value(std::clamp(state.position, 0.0, std::max(state.duration, 0.1)));
        updating_ = false;
    }
    position_.set_sensitive(state.duration > 0);
    clock_.set_text(timeText(seeking_ ? position_.get_value() : state.position) + " / " + timeText(state.duration));
    setInfo(infoFormat_, state.description);
    setInfo(infoColor_, state.color + " -> SDR sRGB");
    setInfo(infoAudio_, state.audio + " | Decoder: " + (state.hardware && !state.decoder.empty() ? state.decoder : "software"));
    if (state.ended && !eofHandled_) {
        eofHandled_ = true;
        start([this] { navigate(true, true); });
    }
    return true;
}

void Window::navigate(bool next, bool ended)
{
    if (!folder_ || closing_) return;
    if (currentPath_ && std::filesystem::path(*currentPath_).parent_path() != folder_->path) {
        // Kept on screen after going up: navigate the file's own folder, which the list returns to.
        browse(std::filesystem::path(*currentPath_).parent_path().string(), folder_->kind, false,
               [this, next, ended] { navigate(next, ended); }, *currentPath_);
        return;
    }
    const auto current = currentPath_.value_or("");
    const auto target = next ? order_.next(folder_->files, current, settings_.mode, ended)
                             : order_.previous(folder_->files, current, settings_.mode);
    if (!target) {
        slideShow_ = false;
        setPlaybackState(currentImage_ ? "Image" : "Finished");
        setPlayIcon(false);
        setStatus("End of folder.");
        return;
    }
    openMedia(*target);
}

void Window::seekBy(double seconds)
{
    if (!player_ || !isVideo(currentPath_) || !player_->state().loaded) return;
    eofHandled_ = false;
    player_->seek(seconds);
}

void Window::playPause()
{
    if (!currentPath_) return;
    if (isImage(currentPath_)) {
        slideShow_ = !slideShow_;
        slideDue_ = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        setPlaybackState(slideShow_ ? "Slideshow" : "Image");
        setPlayIcon(slideShow_);
    } else if (player_ && player_->state().loaded && player_->state().path == *currentPath_) {
        if (player_->state().ended) {
            eofHandled_ = false;
            player_->seek(0, true);
            player_->play();
        } else player_->pause();
    } else openMedia(*currentPath_);
}

void Window::stop()
{
    cancelSeek();
    slideShow_ = false;
    mediaCancel_->cancel();
    if (player_) player_->stop();
    if (!currentImage_) {
        video_.set_visible(false);
        setMessage("Stopped");
    }
    setPlaybackState(currentImage_ ? "Image" : "Stopped");
    setPlayIcon(false);
    position_.set_sensitive(false);
    updating_ = true;
    position_.set_value(0);
    updating_ = false;
    if (!currentImage_) clock_.set_text("0:00 / 0:00");
}

void Window::stepFrame(bool backwards)
{
    if (player_ && player_->state().loaded && isVideo(currentPath_)) player_->frameStep(backwards);
}

void Window::moveVideo(bool backwards)
{
    if (player_ && player_->state().paused) stepFrame(backwards);
    else seekBy(backwards ? -5 : 5);
}

void Window::finishSeek()
{
    if (!seeking_) return;
    seeking_ = false;
    if (closing_) return;
    if (player_ && player_->state().loaded) {
        eofHandled_ = false;
        player_->seek(position_.get_value(), true);
    }
    play_.grab_focus();
}

void Window::cancelSeek() { seeking_ = false; }

void Window::toggleMute()
{
    settings_.muted = !settings_.muted;
    if (player_) player_->setMuted(settings_.muted);
    buttonIcon(mute_, "Mute", settings_.muted ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic",
               "Mute / restore volume");
}

// Choosing a mode, even the current one, also ends a zoom.
void Window::setSizing(ImageSizing sizing)
{
    if (!isImage(currentPath_)) return;
    settings_.sizing = sizing;
    zoom_.reset();
    updateSizingControls();
    openMedia(*currentPath_);
}

void Window::loadSubtitles()
{
    if (!player_ || !player_->state().loaded || !isVideo(currentPath_)) {
        setStatus("Open a video before loading subtitles.");
        return;
    }
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Load subtitles");
    auto filters = Gio::ListStore<Gtk::FileFilter>::create();
    auto subtitles = Gtk::FileFilter::create();
    subtitles->set_name("Subtitles (*.srt;*.ass)");
    subtitles->add_suffix("srt");
    subtitles->add_suffix("ass");
    filters->append(subtitles);
    dialog->set_filters(filters);
    dialog->set_initial_folder(Gio::File::create_for_path(std::filesystem::path(*currentPath_).parent_path().string()));
    const auto video = *currentPath_;
    dialog->open(*this, [this, dialog, video, alive = std::weak_ptr<int>(alive_)](const Glib::RefPtr<Gio::AsyncResult>& result) {
        if (alive.expired()) return;
        Glib::RefPtr<Gio::File> file;
        try { file = dialog->open_finish(result); }
        catch (const Glib::Error&) { return; }
        if (!file || currentPath_ != video || !player_ || !player_->state().loaded) return;
        player_->addSubtitle(file->get_path());
        subtitlesShown_ = true;
        setStatus("Loading subtitles: " + fileName(file->get_path()));
    });
}

void Window::updateSubtitleControls()
{
    const bool image = isImage(currentPath_);
    for (Gtk::Widget* button : {&autoSizeButton_, &actualSizeButton_, &fitButton_}) button->set_sensitive(image);
    for (const auto& action : {autoAction_, fitAction_, actualAction_, zoomInAction_, zoomOutAction_}) action->set_enabled(image);
    bool loaded = false;
    if (!mediaFailed_ && !image && player_ && currentPath_) {
        const auto state = player_->state();
        loaded = state.loaded && state.path == *currentPath_;
    }
    const std::optional<std::string> path = loaded ? currentPath_ : std::nullopt;
    const int count = loaded ? player_->subtitleCount() : -1;
    if (path != subtitlePath_ || count != subtitleTrackCount_) {
        subtitlePath_ = path;
        subtitleTrackCount_ = count;
        subtitleTracks_ = loaded ? player_->subtitleTracks() : std::vector<SubtitleTrack>{};
        subtitleTracksButton_.popdown();
    }
    const bool available = loaded && !subtitleTracks_.empty();
    subtitlesButton_.set_sensitive(available);
    subtitleTracksButton_.set_sensitive(available);
    subtitlesAction_->set_enabled(available);
    const bool visible = available && player_->subtitlesVisible();
    if (loaded) subtitlesShown_ = visible;
    bool checked = false;
    subtitlesAction_->get_state(checked);
    if (checked != subtitlesShown_) subtitlesAction_->change_state(subtitlesShown_);
    subtitlesButton_.set_tooltip_text(!available ? "No subtitles available" : visible ? "Turn subtitles off" : "Turn subtitles on");
    subtitlesButton_.add_css_class(visible ? "subtitles-on" : "subtitles-off");
    subtitlesButton_.remove_css_class(visible ? "subtitles-off" : "subtitles-on");
}

void Window::setSubtitlesVisible(bool visible)
{
    updateSubtitleControls();
    if (!subtitlesButton_.get_sensitive() || !player_) {
        if (!player_ || !player_->state().loaded) {
            subtitlesShown_ = visible;
            if (player_) player_->setSubtitlesVisible(visible);
            subtitlesAction_->change_state(visible);
        }
        return;
    }
    player_->setSubtitlesVisible(visible);
    if (visible && !player_->subtitlesVisible()) player_->selectSubtitle(subtitleTracks_.front().id);
    subtitlesShown_ = visible;
    subtitlesAction_->change_state(visible);
    updateSubtitleControls();
}

void Window::showSubtitleTracks()
{
    updateSubtitleControls();
    auto menu = Gio::Menu::create();
    if (!subtitleTracksButton_.get_sensitive() || !player_) {
        subtitleTracksButton_.set_menu_model(menu);
        return;
    }
    int selected = -1;
    for (const auto& track : player_->subtitleTracks()) {
        auto title = track.title.empty() ? "Subtitle " + std::to_string(track.id + 1) : track.title;
        if (!track.language.empty()) title += " (" + track.language + ")";
        if (track.external) title += " [external]";
        auto item = Gio::MenuItem::create(title, "");
        item->set_action_and_target("win.subtitle-track", Glib::Variant<int>::create(track.id));
        menu->append_item(item);
        if (track.selected && subtitlesShown_) selected = track.id;
    }
    trackAction_->change_state(selected);
    subtitleTracksButton_.set_menu_model(menu);
}

void Window::updateTransportLayout()
{
    int minimum = 0, buttons = 0, options = 0, baseline = 0, naturalBaseline = 0;
    transportButtons_.measure(Gtk::Orientation::HORIZONTAL, -1, minimum, buttons, baseline, naturalBaseline);
    playbackOptions_.measure(Gtk::Orientation::HORIZONTAL, -1, minimum, options, baseline, naturalBaseline);
    const int available = controls_.get_width() - 22;
    if (available <= 0) return;
    const bool wrap = available < buttons + options + 8;
    const bool wrapped = playbackOptions_.get_parent() == &transportWrap_;
    if (wrap == wrapped) return;
    playbackOptions_.reference();
    playbackOptions_.get_parent() == &transportRow_ ? transportRow_.remove(playbackOptions_) : transportWrap_.remove(playbackOptions_);
    (wrap ? transportWrap_ : transportRow_).append(playbackOptions_);
    playbackOptions_.unreference();
    transportWrap_.set_visible(wrap);
}

void Window::resetMetadata(const std::optional<std::string>& path)
{
    std::optional<std::string> identity;
    if (path) {
        identity = metadataIdentity(*path);
        if (identity == metadataIdentity_) return;
    }
    metadataCancel_->cancel();
    metadataCancel_ = std::make_shared<CancelToken>();
    metadataIdentity_ = identity;
    metadataPath_.reset();
    while (auto* child = metadataGrid_.get_first_child()) metadataGrid_.remove(*child);
    metadataScroll_.set_visible(false);
    metadataStatus_.set_text("Open a file to read its metadata.");
}

void Window::ensureMetadata()
{
    if (!metadataExpander_.get_expanded() || !currentPath_ || metadataPath_ == currentPath_ || closing_) return;
    if (isVideo(currentPath_) && !(player_ && player_->state().loaded)) {
        metadataStatus_.set_text("Metadata is available after the video has loaded.");
        return;
    }
    metadataPath_ = currentPath_;
    const auto path = *currentPath_;
    const auto cancel = metadataCancel_;
    metadataStatus_.set_text("Reading metadata...");
    if (isImage(currentPath_)) {
        background([this, path, cancel]() -> Completion {
            try {
                auto details = readImageMetadata(path, cancel.get());
                return [this, path, cancel, details = std::move(details)] {
                    if (!cancel->cancelled() && !closing_ && currentPath_ == path) showMetadata(path, details);
                };
            } catch (const Cancelled&) { return {}; }
            catch (const std::exception& error) {
                return [this, path, cancel, message = std::string(error.what())] {
                    if (!cancel->cancelled() && !closing_ && currentPath_ == path) metadataStatus_.set_text("Could not read metadata: " + message);
                };
            }
        });
    } else {
        try { showMetadata(path, player_->readMetadata()); }
        catch (const std::exception& error) { metadataStatus_.set_text(std::string("Could not read metadata: ") + error.what()); }
    }
}

void Window::showMetadata(const std::string& path, const std::vector<MediaDetail>& details)
{
    while (auto* child = metadataGrid_.get_first_child()) metadataGrid_.remove(*child);
    auto rows = fileDetails(path);
    rows.insert(rows.end(), details.begin(), details.end());
    int column = 0;
    for (const auto* heading : {"Field", "Value"}) {
        auto* header = label(heading, "metadata-header");
        if (column == 0) {
            header->set_size_request(190, -1);
            header->set_max_width_chars(1);
        } else header->set_hexpand(true);
        metadataGrid_.attach(*header, column++, 0);
    }
    int row = 1;
    for (const auto& detail : rows) {
        auto* name = label(detail.name, "metadata-cell");
        // Fixed 190 px column as in WVista; long names are ellipsized with the full name in the tooltip.
        name->set_size_request(190, -1);
        name->set_max_width_chars(1);
        name->set_tooltip_text(detail.name);
        name->set_valign(Gtk::Align::FILL);
        name->set_yalign(0);
        metadataGrid_.attach(*name, 0, row);
        auto* value = Gtk::make_managed<Gtk::Label>(detail.value);
        value->set_xalign(0);
        value->set_yalign(0);
        value->set_wrap(true);
        value->set_wrap_mode(Pango::WrapMode::WORD_CHAR);
        value->set_selectable(true);
        value->set_hexpand(true);
        value->add_css_class("metadata-cell");
        metadataGrid_.attach(*value, 1, row++);
    }
    metadataScroll_.set_visible(true);
    metadataStatus_.set_text(grouped(static_cast<long long>(details.size())) + " metadata fields. Values can be selected and copied.");
}

void Window::rememberPlacement()
{
    WindowPlacement placement;
    int width = 0, height = 0;
    get_default_size(width, height);
    if (width > 0) placement.width = width;
    if (height > 0) placement.height = height;
    placement.maximized = fullscreen_ ? pendingMaximized_ : is_maximized();
    (windowKind_ == MediaKind::Image ? settings_.imageWindow : settings_.videoWindow) = placement;
    changedWindows_.insert(windowKind_);
}

void Window::restorePlacement()
{
    const auto& stored = windowKind_ == MediaKind::Image ? settings_.imageWindow : settings_.videoWindow;
    const WindowPlacement placement = stored && stored->valid() ? *stored : WindowPlacement{};
    set_default_size(static_cast<int>(std::lround(placement.width)), static_cast<int>(std::lround(placement.height)));
    if (fullscreen_) {
        pendingMaximized_ = placement.maximized;
        return;
    }
    placement.maximized ? maximize() : unmaximize();
}

void Window::enterFullscreen()
{
    if (fullscreen_) return;
    pendingMaximized_ = is_maximized();
    fullscreen_ = true;
    menuBar_->set_visible(false);
    statusBar_.set_visible(false);
    folderPanel_.set_visible(false);
    add_css_class("fullscreen-mode");
    controlsDock_.remove(controls_);
    fullscreenControls_.append(controls_);
    fullscreenControls_.set_visible(false);
    fullscreen();
    view_.grab_focus();
}

void Window::exitFullscreen()
{
    if (!fullscreen_) return;
    fullscreen_ = false;
    fullscreenControls_.set_visible(false);
    fullscreenControls_.remove(controls_);
    controlsDock_.append(controls_);
    remove_css_class("fullscreen-mode");
    menuBar_->set_visible(true);
    statusBar_.set_visible(true);
    folderPanel_.set_visible(true);
    unfullscreen();
    pendingMaximized_ ? maximize() : unmaximize();
    play_.grab_focus();
}

void Window::toggleFullscreen() { fullscreen_ ? exitFullscreen() : enterFullscreen(); }

// In fullscreen the control overlay follows a click's pause state: shown when the click pauses, hidden when it resumes.
void Window::clickVideo()
{
    const bool pausing = player_ && currentPath_ && [&] {
        const VideoState state = player_->state();
        return state.loaded && state.path == *currentPath_ && !state.paused && !state.ended;
    }();
    playPause();
    if (fullscreen_) fullscreenControls_.set_visible(pausing);
}

void Window::toggleFullscreenControls()
{
    if (fullscreen_) fullscreenControls_.set_visible(!fullscreenControls_.get_visible());
}

void Window::toggleInfo()
{
    settings_.infoExpanded = !settings_.infoExpanded;
    updateInfoVisibility();
}

void Window::updateInfoVisibility()
{
    infoLines_.set_visible(settings_.infoExpanded);
    buttonIcon(infoButton_, "File information", settings_.infoExpanded ? "pan-down-symbolic" : "pan-up-symbolic",
               settings_.infoExpanded ? "Hide file information (I)" : "Show file information (I)");
    if (settings_.infoExpanded) start([this] { ensureMetadata(); });
}

void Window::clampSidebar()
{
    if (fullscreen_ || !folderPanel_.get_visible() || panels_.get_width() <= 1) return;
    const int maximum = std::clamp(panels_.get_width() - 617, 170, 480);
    const int position = panels_.get_position();
    if (position > maximum) panels_.set_position(maximum);
    else if (position < 170) panels_.set_position(170);
}

bool Window::closeRequested()
{
    if (closing_) return false;
    closing_ = true;
    cancelSeek();
    timer_.disconnect();
    fullscreenControls_.set_visible(false);
    slideShow_ = false;
    rememberCurrent();
    settings_.lastFile = currentPath_;
    settings_.lastFolder = folder_ ? std::optional<std::string>(folder_->path) : settings_.lastFolder;
    if (!fullscreen_) settings_.sidebarWidth = panels_.get_position();
    settings_.position = 0;
    if (player_ && currentPath_ && isVideo(currentPath_)) {
        const auto state = player_->state();
        if (state.loaded && state.path == *currentPath_ && !state.ended) settings_.position = state.position;
    }
    for (const auto& cancel : {folderCancel_, mediaCancel_, prefetchCancel_, metadataCancel_}) cancel->cancel();
    rememberPlacement();
    try { store_.save(settings_, &changedWindows_); }
    catch (const std::exception& error) { console() << "could not save settings: " << error.what() << '\n'; }
    player_.reset();
    images_.clear();
    return false;
}

bool Window::onKey(guint key, Gdk::ModifierType state)
{
    if (key == GDK_KEY_Escape && fullscreen_) {
        exitFullscreen();
        return true;
    }
    if (key == GDK_KEY_F11) {
        toggleFullscreen();
        return true;
    }
    if (key == GDK_KEY_F1) {
        helpTopics();
        return true;
    }
    // Alt+X exits, as in xsap.
    if ((state & (Gdk::ModifierType::ALT_MASK | Gdk::ModifierType::CONTROL_MASK)) == Gdk::ModifierType::ALT_MASK &&
        gdk_keyval_to_lower(key) == GDK_KEY_x) {
        close();
        return true;
    }
    auto* focus = get_focus();
    if (focus && keyboardBusy(focus->gobj())) return false;
    const bool control = (state & Gdk::ModifierType::CONTROL_MASK) == Gdk::ModifierType::CONTROL_MASK;
    const bool shift = (state & Gdk::ModifierType::SHIFT_MASK) == Gdk::ModifierType::SHIFT_MASK;
    const bool arrow = key == GDK_KEY_Left || key == GDK_KEY_Right || key == GDK_KEY_Up || key == GDK_KEY_Down;
    if (!control && arrow && (within(focus, position_) || within(focus, volume_))) return false;
    if ((state & Gdk::ModifierType::ALT_MASK) == Gdk::ModifierType::ALT_MASK) return false;
    const bool images = settings_.kind == MediaKind::Image;
    if (control && (key == GDK_KEY_o || key == GDK_KEY_O)) shift ? openFolderDialog() : openFileDialog();
    else if (control && (key == GDK_KEY_n || key == GDK_KEY_N)) newWindow();
    else if (control && images && arrow) {
        // Like A/D/W/S; plain Left/Right already change the picture.
        if (pannable()) pan(key == GDK_KEY_Left ? -1 : key == GDK_KEY_Right ? 1 : 0, key == GDK_KEY_Up ? -1 : key == GDK_KEY_Down ? 1 : 0);
    }
    else if (key == GDK_KEY_Right) start([&] { control || images ? navigate(true) : moveVideo(false); });
    else if (key == GDK_KEY_Left) start([&] { control || images ? navigate(false) : moveVideo(true); });
    else if (control && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter || key == GDK_KEY_0 || key == GDK_KEY_KP_0)) start([this] { setSizing(ImageSizing::Auto); });
    else if (control && (key == GDK_KEY_plus || key == GDK_KEY_equal || key == GDK_KEY_KP_Add)) start([this] { zoomBy(1.25); });
    else if (control && (key == GDK_KEY_minus || key == GDK_KEY_KP_Subtract)) start([this] { zoomBy(1 / 1.25); });
    else if (control) return false;
    else if (key == GDK_KEY_space) start([this] { playPause(); });
    else if (key == GDK_KEY_i || key == GDK_KEY_I) toggleInfo();
    else if (key == GDK_KEY_0 || key == GDK_KEY_KP_0) start([this] { setSizing(ImageSizing::Fit); });
    else if (key == GDK_KEY_1 || key == GDK_KEY_KP_1) start([this] { setSizing(ImageSizing::Actual); });
    else if (key == GDK_KEY_a || key == GDK_KEY_A || key == GDK_KEY_d || key == GDK_KEY_D || key == GDK_KEY_w || key == GDK_KEY_W ||
             key == GDK_KEY_s || key == GDK_KEY_S) {
        if (!pannable()) return false;
        const guint lower = gdk_keyval_to_lower(key);
        pan(lower == GDK_KEY_a ? -1 : lower == GDK_KEY_d ? 1 : 0, lower == GDK_KEY_w ? -1 : lower == GDK_KEY_s ? 1 : 0);
    }
    else if (key == GDK_KEY_period) stepFrame(false);
    else if (key == GDK_KEY_comma) stepFrame(true);
    else if (key == GDK_KEY_F5) activate_action("win.refresh");
    else if (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter) {
        const auto position = entrySelection_->get_selected();
        if (!folder_ || position >= folder_->entries.size() || !folder_->entries[position].directory) return false;
        const auto path = folder_->entries[position].path;
        const std::optional<std::string> child = folder_->entries[position].parent ? std::optional<std::string>(folder_->path)
                                                                                   : std::nullopt;
        start([this, path, child] { browse(path, settings_.kind, true, {}, child); });
    } else return false;
    return true;
}

void Window::openFileDialog()
{
    auto dialog = Gtk::FileDialog::create();
    const bool both = product_.bothKinds();
    dialog->set_title(both ? "Open image or video" : product_.images ? "Open image" : "Open video");
    auto filters = Gio::ListStore<Gtk::FileFilter>::create();
    auto media = Gtk::FileFilter::create();
    media->set_name(both ? "Images and videos" : product_.images ? "Images" : "Videos");
    for (const auto& extension : product_.extensions()) media->add_suffix(extension.substr(1));
    filters->append(media);
    auto all = Gtk::FileFilter::create();
    all->set_name("All files");
    all->add_pattern("*");
    filters->append(all);
    dialog->set_filters(filters);
    dialog->set_default_filter(media);
    if (folder_) dialog->set_initial_folder(Gio::File::create_for_path(folder_->path));
    dialog->open(*this, [this, dialog, alive = std::weak_ptr<int>(alive_)](const Glib::RefPtr<Gio::AsyncResult>& result) {
        if (alive.expired() || closing_) return;
        Glib::RefPtr<Gio::File> file;
        try { file = dialog->open_finish(result); }
        catch (const Glib::Error&) { return; }
        if (file && !file->get_path().empty()) start([this, path = file->get_path()] { openPath(path); });
    });
}

void Window::openFolderDialog()
{
    auto dialog = Gtk::FileDialog::create();
    dialog->set_title("Open media folder");
    if (folder_) dialog->set_initial_folder(Gio::File::create_for_path(folder_->path));
    dialog->select_folder(*this, [this, dialog, alive = std::weak_ptr<int>(alive_)](const Glib::RefPtr<Gio::AsyncResult>& result) {
        if (alive.expired() || closing_) return;
        Glib::RefPtr<Gio::File> folder;
        try { folder = dialog->select_folder_finish(result); }
        catch (const Glib::Error&) { return; }
        if (folder && !folder->get_path().empty()) start([this, path = folder->get_path()] { browse(path, settings_.kind); });
    });
}

void Window::newWindow()
{
    try {
        Glib::spawn_async("", std::vector<std::string>{executable_.string(), "--settings-dir", store_.directory().string()},
                          Glib::SpawnFlags::DEFAULT);
    } catch (const Glib::Error& error) {
        setStatus("Could not open a new window: " + std::string(error.what()));
    }
}

void Window::showInFileManager()
{
    std::string path;
    const auto position = entrySelection_->get_selected();
    if (folder_ && position < folder_->entries.size() && !folder_->entries[position].parent) path = folder_->entries[position].path;
    else if (currentPath_) path = *currentPath_;
    else if (folder_) path = folder_->path;
    if (path.empty()) return;
    const auto uri = Gio::File::create_for_path(path)->get_uri();
    GError* error = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    GVariant* reply = nullptr;
    if (bus) {
        const gchar* uris[] = {uri.c_str(), nullptr};
        reply = g_dbus_connection_call_sync(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
            "org.freedesktop.FileManager1", "ShowItems", g_variant_new("(^ass)", uris, ""), nullptr,
            G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &error);
        g_object_unref(bus);
    }
    if (error) g_error_free(error);
    if (reply) {
        g_variant_unref(reply);
        return;
    }
    // No file manager service: open the containing folder instead.
    try {
        const auto folder = std::filesystem::is_directory(path) ? path : std::filesystem::path(path).parent_path().string();
        Gio::AppInfo::launch_default_for_uri(Gio::File::create_for_path(folder)->get_uri());
    } catch (const Glib::Error& failure) {
        setStatus("Could not open the file manager: " + std::string(failure.what()));
    }
}

void Window::registerAssociations()
{
    const std::string name = product_.name;
    const char* kinds = product_.bothKinds() ? "images and videos" : product_.images ? "images" : "videos";
    auto window = dialog("Register " + name, 460);
    window->set_resizable(false);
    auto* content = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 0);
    content->set_margin(20);
    window->set_child(*content);
    content->append(*wrapped("Register " + name + " in Open with for supported " + kinds +
                             "?\n\nThis does not change your default apps."));
    auto* buttons = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
    buttons->set_halign(Gtk::Align::END);
    buttons->set_margin_top(18);
    auto* yes = Gtk::make_managed<Gtk::Button>("Yes");
    auto* no = Gtk::make_managed<Gtk::Button>("No");
    yes->set_size_request(85, -1);
    no->set_size_request(85, -1);
    buttons->append(*yes);
    buttons->append(*no);
    content->append(*buttons);
    no->signal_clicked().connect([raw = window.get()] { raw->close(); });
    yes->signal_clicked().connect([this, name, raw = window.get()] {
        raw->close();
        try {
            const char* dataHome = g_get_user_data_dir();
            const std::filesystem::path data = dataHome ? dataHome : std::filesystem::path(g_get_home_dir()) / ".local/share";
            const auto applications = data / "applications";
            const auto icons = data / "icons/hicolor/scalable/apps";
            std::filesystem::create_directories(applications);
            std::filesystem::create_directories(icons);
            const std::string identity = product_.applicationId;
            const auto icon = Gio::Resource::lookup_data_global("/org/tianwang/xvista/icons/scalable/apps/" + identity + ".svg");
            gsize size = 0;
            const auto* bytes = static_cast<const char*>(icon->get_data(size));
            std::ofstream(icons / (identity + ".svg"), std::ios::binary).write(bytes, static_cast<std::streamsize>(size));
            std::string exec = executable_.string();
            if (exec.find_first_of(" \t\"\\$`") != std::string::npos) {
                std::string quoted = "\"";
                for (const char c : exec) {
                    if (c == '"' || c == '\\' || c == '$' || c == '`') quoted += "\\\\";
                    quoted += c;
                }
                exec = quoted + "\"";
            }
            const auto file = applications / (identity + ".desktop");
            std::ofstream desktop(file);
            desktop << "[Desktop Entry]\nType=Application\nName=" << name << "\nGenericName=" << product_.genericName << "\n"
                       "Comment=" << product_.description << "\nExec=" << exec << " %f\n"
                       "Icon=" << identity << "\nTerminal=false\nCategories=" << product_.categories << "\n"
                       "MimeType=" << joined(product_.mimeTypes()) << "\n"
                       "StartupNotify=true\nStartupWMClass=" << identity << "\n";
            desktop.close();
            if (!desktop) throw std::runtime_error("could not write " + file.string());
            try {
                int status = 0;
                Glib::spawn_sync("", std::vector<std::string>{"update-desktop-database", applications.string()},
                                 Glib::SpawnFlags::SEARCH_PATH | Glib::SpawnFlags::STDOUT_TO_DEV_NULL | Glib::SpawnFlags::STDERR_TO_DEV_NULL,
                                 {}, nullptr, nullptr, &status);
            } catch (const Glib::Error&) {}
            setStatus(name + " registered in Open with. Choose it from a file's Open With menu.");
        } catch (const Glib::Error& error) {
            setStatus("Could not register associations: " + std::string(error.what()));
        } catch (const std::exception& error) {
            setStatus("Could not register associations: " + std::string(error.what()));
        }
    });
    window->set_default_widget(*yes);
    window->present();
    yes->grab_focus();
}

void Window::helpTopics()
{
    const bool images = product_.images, videos = product_.videos;
    const std::string name = product_.name;
    const std::string kinds = images && videos ? "pictures and videos" : images ? "pictures" : "videos";
    std::string text = "# " + name + " Help\n" + name + " shows the " + kinds +
        " of a folder one at a time. Pick a file on the left, or step through the folder with the arrow keys.\n";

    text +=
        "## Folders and tabs\n"
        "- The list on the left shows the current folder's subfolders and " + kinds + ", folders first, in natural "
        "name order. Double-click a folder, or select it and press Enter, to open it; **..** goes up.\n";
    if (images && videos)
        text += "- The **Images / Videos** switch chooses what is shown. Each has its own three folder tabs below "
                "the list, starting in Pictures and Videos.\n";
    else
        text += std::string("- The three folder tabs below the list each keep their own folder, starting in ") +
            (images ? "Pictures" : "Videos") + ".\n";
    text +=
        "- Each folder remembers its selected file (the last 200 folders)" +
        std::string(videos ? ", and videos remember where they were paused" : "") + ".\n"
        "- Open a file or folder with **File > Open**, or drag and drop it onto the window.\n"
        "The caret at the top right folds the file information; expand **EXIF / media metadata** there for "
        "the full details.\n";

    if (images)
        text +=
            "## Picture size and zoom\n"
            "The three buttons beside the zoom percentage choose how a picture fits; the pressed one is in use:\n"
            "Auto\tActual size when the picture fits, otherwise fit it to the window (the default)\n"
            "1:1\tOne picture pixel on one screen pixel\n"
            "Fit\tScale the whole picture to the window, small pictures too\n"
            "Ctrl+wheel or a touchpad pinch zooms around the pointer, from a quarter of the fitted size up to "
            "3200%. While zoomed, no button is pressed; click one to go back.\n"
            "When a picture is larger than the window, drag it with the left mouse button, scroll with the wheel, "
            "or use W, A, S, D or Ctrl+arrow keys.\n"
            "**Space** starts and stops a slideshow, three seconds a picture.\n";

    if (videos)
        text +=
            "## Playing videos\n"
            "The toolbar has play and pause, stop, previous and next file, the position bar, volume (up to 125%), "
            "the playing order and fullscreen. Click a video to pause or resume it, double-click for fullscreen.\n"
            "- Left and Right seek five seconds while playing, and step one frame while paused.\n"
            "- Subtitles with the video's name (.srt or .ass) load by themselves. **Playback > Load subtitles** "
            "picks another file, and the **CC** button and its arrow turn subtitles on and off and choose a "
            "track.\n"
            "- **Options > Hardware decoding** can be turned off if a video shows wrongly.\n";

    text +=
        "## Playing order\n"
        "The mode button decides what follows the current " + std::string(videos ? "video" : "picture") +
        ":\n"
        "One file only\tStop after this file\n"
        "In order\tThe next file; stop at the end of the folder\n"
        "List loop\tThe next file; start again at the end\n"
        "Shuffle\tEvery file once per cycle, then reshuffle\n"
        "Random\tA fresh random choice each time\n"
        "One file loop\tRepeat this file\n";

    text += "## Shortcut keys\n### Files and window\n"
            "Ctrl+O\tOpen a file\n"
            "Ctrl+Shift+O\tOpen a folder\n"
            "Ctrl+N\tAnother window\n"
            "Enter\tOpen the selected folder\n"
            "F5\tRefresh the folder\n"
            "I\tFold or unfold the file information\n"
            "F11\tFullscreen\n"
            "Escape\tLeave fullscreen\n"
            "F10\tMenu bar\n"
            "F1\tHelp Topics\n"
            "Esc\tClose the Help Topics window\n"
            "Alt+X\tExit\n";
    if (images)
        text += "### Pictures\n"
                "Left / Right\tPrevious or next picture\n"
                "Space\tStart or stop the slideshow\n"
                "Ctrl+Enter or Ctrl+0\tAuto size\n"
                "0\tFit\n"
                "1\tActual size (1:1)\n"
                "Ctrl+Plus / Ctrl+Minus\tZoom in or out\n"
                "Ctrl+wheel\tZoom around the pointer\n"
                "W A S D or Ctrl+arrows\tMove a large picture\n";
    if (videos)
        text += "### Videos\n"
                "Space\tPlay or pause\n"
                "Left / Right\tSeek five seconds, or one frame while paused\n"
                "Ctrl+Left / Ctrl+Right\tPrevious or next video\n"
                "Period / Comma\tNext or previous frame\n"
                "Right-click\tPause or resume\n";

    text += "## Settings and file types\n"
            "Settings, folder tabs and remembered files are saved in " + store_.directory().string() +
        "/settings.json. **File > Register Open with associations** adds " + name +
        " to the file manager's **Open With** list without changing your defaults. **Options > Appearance** chooses "
        "Light, Dark or Follow system, and the accent colour.\n";

    const auto accent = AccentColors[std::clamp(static_cast<int>(settings_.accent), 0, 4)];
    const bool dark = isDark();
    const auto color = [](const char* css) { return wavedsp::HelpColor(css); };
    const wavedsp::HelpTheme theme{color(dark ? "#1A1D23" : "#FFFFFF"), color(dark ? "#F0F3F8" : "#202A36"),
                                   color(dark ? accent[5] : accent[0]),  color(dark ? accent[5] : accent[0]),
                                   color(dark ? "#B5BFCE" : "#586575"),  color(dark ? "#282D36" : "#EEF0F3"), dark};
    wavedsp::ShowHelp(*this, name + " Help Topics", text, theme, product_.applicationId);
}

/*
 * The About box shared with WinMDV, WPlayer, WVista and xmdv: icon, name in the accent colour, subtitle, version,
 * copyright and author, with OK centred below. Esc or Enter closes it; keys and modes are in Help Topics.
 */
void Window::about()
{
    const std::string product = product_.name;
    auto window = dialog("About " + product, -1);
    window->set_resizable(false);
    auto* outer = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 18);
    outer->set_margin(22);
    auto* row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 22);
    auto* icon = Gtk::make_managed<Gtk::Image>();
    icon->set_from_icon_name(product_.applicationId);
    icon->set_pixel_size(64);
    icon->set_valign(Gtk::Align::START);
    accessibleName(*icon, product + " icon");
    row->append(*icon);
    auto* text = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 6);
    const auto addLine = [text](const std::string& value) {
        auto* line = Gtk::make_managed<Gtk::Label>(value);
        line->set_xalign(0);
        text->append(*line);
        return line;
    };
    addLine(product)->add_css_class("about-title");
    addLine(product_.description);
    addLine("Version " XVISTA_VERSION);
    addLine("Copyright 2026 Tian Wang");
    addLine("Tian Wang @ Bellevue WA, USA")->set_margin_top(10);
    row->append(*text);
    outer->append(*row);
    auto* ok = Gtk::make_managed<Gtk::Button>("OK");
    ok->set_size_request(90, 30);
    ok->set_halign(Gtk::Align::CENTER);
    ok->signal_clicked().connect([raw = window.get()] { raw->close(); });
    outer->append(*ok);
    window->set_child(*outer);
    window->set_default_widget(*ok);
    window->present();
    ok->grab_focus();
}

void Window::detectFormats()
{
    settings_.formatCapabilities = probeFormats(XVISTA_VERSION, product_.images, product_.videos);
    applyFormatCapabilities(*settings_.formatCapabilities);
    try { store_.save(settings_, &changedWindows_); }
    catch (const std::exception& error) { console() << "could not save settings: " << error.what() << '\n'; }
    std::string message = "Supported formats detected.";
    const auto add = [&](const char* name, const std::optional<std::vector<std::string>>& list) {
        if (!list) return;
        message += "\n\n" + std::string(name) + " (" + std::to_string(list->size()) + "):";
        for (const auto& extension : *list) message += " " + extension;
    };
    add("Images", settings_.formatCapabilities->imageExtensions);
    add("Videos", settings_.formatCapabilities->videoExtensions);
    showNotice(message);
    if (folder_) {
        const auto file = currentPath_;
        const bool listed = file && mediaKind(*file) && std::filesystem::is_regular_file(*file);
        browse(folder_->path, settings_.kind, true, listed ? Completion([this, file] { openMedia(*file); }) : Completion());
    }
}

void Window::showNotice(const std::string& message)
{
    setStatus(message);
    auto window = dialog(product_.name, 420);
    window->set_resizable(false);
    auto* content = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, 0);
    content->set_margin(20);
    window->set_child(*content);
    content->append(*wrapped(message));
    auto* ok = Gtk::make_managed<Gtk::Button>("OK");
    ok->set_size_request(85, -1);
    ok->set_halign(Gtk::Align::END);
    ok->set_margin_top(18);
    ok->signal_clicked().connect([raw = window.get()] { raw->close(); });
    content->append(*ok);
    window->set_default_widget(*ok);
    window->present();
    ok->grab_focus();
}

std::shared_ptr<Gtk::Window> Window::dialog(const std::string& title, int width, int height)
{
    auto window = std::make_shared<Gtk::Window>();
    window->set_title(title);
    window->set_transient_for(*this);
    window->set_modal(true);
    window->set_hide_on_close(true);
    window->set_default_size(width, height);
    window->add_css_class("xvista");
    auto keys = Gtk::EventControllerKey::create();
    keys->signal_key_pressed().connect([raw = window.get()](guint key, guint, Gdk::ModifierType) {
        if (key != GDK_KEY_Escape) return false;
        raw->close();
        return true;
    }, false);
    window->add_controller(keys);
    // Closed dialogs are released on the next poll.
    dialogs_.erase(std::remove_if(dialogs_.begin(), dialogs_.end(), [](const auto& item) { return !item->get_visible(); }), dialogs_.end());
    dialogs_.push_back(window);
    return window;
}

void Window::background(std::function<Completion()> work)
{
    reapWorkers();
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::weak_ptr<int> alive = alive_;
    std::thread thread([work = std::move(work), done, alive]() mutable {
        Completion finish;
        try { finish = work(); }
        catch (const std::exception& error) { console() << error.what() << '\n'; }
        // The work closure may hold shared state; it is released with the completion on the UI thread.
        postMain(alive, [work = std::move(work), finish = std::move(finish)] { if (finish) finish(); });
        done->store(true);
    });
    workers_.push_back({std::move(thread), done});
}

void Window::reapWorkers()
{
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (it->done->load()) {
            if (it->thread.joinable()) it->thread.join();
            it = workers_.erase(it);
        } else ++it;
    }
}

} // namespace xvista
