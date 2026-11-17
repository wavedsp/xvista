/************************************************************************
 *
 *  XVista - Product Descriptors
 *
 *  FILE:      Product.h
 *
 *  PURPOSE:   One code base builds three applications, as WVista does on
 *             Windows: XVista (images and videos), XIPV (images only) and
 *             XVMP (videos only). Everything that tells them apart - names,
 *             executable, application ID, settings directory, desktop entry
 *             and the media kinds they accept - lives in a Product
 *             descriptor. Each executable links one definition of
 *             Product::current() (CurrentProduct.cpp, compiled with its
 *             XVISTA_PRODUCT); the tests use Product::forId.
 *
 *  Update:    2026.11 XIPV and XVMP products
 *
 ************************************************************************/

#pragma once
#include "Media.h"
#include "Settings.h"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace xvista {
// The values of XVISTA_PRODUCT, one per executable (see CMakeLists.txt).
enum class ProductId { XVista = 0, XIPV = 1, XVMP = 2 };

struct Product {
    ProductId id;
    const char* name;              // window titles, dialogs, Open With
    const char* description;       // About dialog subtitle and desktop entry Comment
    const char* genericName;       // desktop entry GenericName
    const char* executable;        // installed program name; prefix of console messages
    const char* applicationId;     // GApplication ID, icon name, desktop file and WM class
    const char* settingsFolder;    // below $XDG_DATA_HOME
    const char* categories;        // desktop entry Categories
    const char* otherKindMessage;  // why a file of the unsupported kind is refused
    bool images;
    bool videos;

    static const Product& forId(ProductId id);
    // The product this executable was built as.
    static const Product& current();

    bool supports(MediaKind kind) const;
    // Only XVista shows the Images / Videos switch.
    bool bothKinds() const { return images && videos; }
    MediaKind defaultKind() const { return images ? MediaKind::Image : MediaKind::Video; }
    // kind when this product shows it, otherwise its default kind.
    MediaKind accept(MediaKind kind) const;
    // The extensions offered by the Open dialog: the detected ones (supportedExtensions).
    std::vector<std::string> extensions() const;
    // The MIME types listed in the desktop entry, so Open With offers only this product's kind. Static, like the
    // static extension lists, whatever detection finds.
    std::vector<std::string> mimeTypes() const;
    std::filesystem::path settingsDirectory() const;
    // "photo.jpg - XIPV", or the product name without a file.
    std::string title(const std::optional<std::string>& file) const;
    // Empty when path may be opened; otherwise the message to show. Folders and
    // unknown extensions are left to the normal checks.
    std::string refusal(const std::string& path) const;
    // Settings edited by hand, or copied from another product, may name the other kind.
    void normalize(ViewerSettings& settings) const;
};
} // namespace xvista
