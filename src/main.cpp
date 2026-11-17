#include "Product.h"
#include "Window.h"
#include <cstdlib>
#include <iostream>

int main(int argc, char** argv)
{
    const xvista::Product& product = xvista::Product::current();
    try {
        auto settingsDirectory = product.settingsDirectory();
        std::optional<std::string> path;
        bool positional = false;
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (!positional && argument == "--help") {
                const char* media = product.bothKinds() ? "image-video-or-folder" : product.images ? "image-or-folder" : "video-or-folder";
                std::cout << "Usage: " << product.executable << " [--settings-dir DIRECTORY] [--] [" << media << "]\n"
                             "Opens a file or folder; without one, the last file or folder is restored.\n";
                return 0;
            }
            if (!positional && argument == "--version") {
                std::cout << product.name << ' ' << XVISTA_VERSION << '\n';
                return 0;
            }
            if (!positional && argument == "--") { positional = true; continue; }
            if (!positional && argument == "--settings-dir") {
                if (++i >= argc) throw std::runtime_error("--settings-dir requires a directory.");
                settingsDirectory = std::filesystem::absolute(argv[i]);
                continue;
            }
            if (!positional && !argument.empty() && argument[0] == '-') throw std::runtime_error("Unknown option: " + argument);
            if (path) throw std::runtime_error("Only one file or folder can be opened.");
            path = std::filesystem::absolute(argument).lexically_normal().string();
        }
        if (std::getenv("WSL_DISTRO_NAME") || std::getenv("WSL_INTEROP")) {
            if (!std::getenv("GDK_BACKEND")) g_setenv("GDK_BACKEND", "x11", FALSE);
            if (!std::getenv("GSK_RENDERER")) g_setenv("GSK_RENDERER", "cairo", FALSE);
        }
        // Distinct IDs keep the products apart in the shell (WM class, desktop file, icon) and on the session bus.
        g_set_prgname(product.applicationId);
        // Every window is its own process, as WVista instances are.
        auto application = Gtk::Application::create(product.applicationId, Gio::Application::Flags::NON_UNIQUE);
        std::unique_ptr<xvista::Window> window;
        std::string startupError;
        application->signal_activate().connect([&] {
            try {
                if (!window) {
                    xvista::SettingsStore store(settingsDirectory);
                    xvista::ViewerSettings settings;
                    bool loaded = false;
                    try {
                        settings = store.load();
                        loaded = true;
                    } catch (const std::exception& error) {
                        std::cerr << product.executable << ": " << error.what() << " Using defaults.\n";
                    }
                    product.normalize(settings);
                    // First run, upgrade or a new probe version: detect the openable formats and keep the result.
                    if (xvista::prepareFormatCapabilities(settings.formatCapabilities, XVISTA_VERSION, product.images,
                                                          product.videos) && loaded) {
                        const std::set<xvista::MediaKind> noWindows;
                        try { store.save(settings, &noWindows); }
                        catch (const std::exception& error) {
                            std::cerr << product.executable << ": could not save settings: " << error.what() << '\n';
                        }
                    }
                    window = std::make_unique<xvista::Window>(application, std::move(store), std::move(settings), path,
                                                              std::filesystem::canonical("/proc/self/exe"));
                }
                window->present();
            } catch (const std::exception& error) {
                startupError = error.what();
                application->quit();
            }
        });
        char* arguments[] = {argv[0], nullptr};
        const int result = application->run(1, arguments);
        window.reset();
        if (!startupError.empty()) throw std::runtime_error(startupError);
        return result;
    } catch (const std::exception& error) {
        std::cerr << product.executable << ": " << error.what() << '\n';
        return 1;
    }
}
