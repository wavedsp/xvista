#include "ImagePicture.h"
#include <algorithm>

namespace xvista {
// A custom type name makes gtkmm route the vfuncs below to this class.
ImagePicture::ImagePicture() : Glib::ObjectBase("XvistaImagePicture")
{
    set_overflow(Gtk::Overflow::HIDDEN);
}

ImagePicture::~ImagePicture()
{
    if (texture_) g_object_unref(texture_);
}

void ImagePicture::setTexture(GdkTexture* texture)
{
    if (texture == texture_) return;
    if (texture) g_object_ref(texture);
    if (texture_) g_object_unref(texture_);
    texture_ = texture;
    if (width_ > 0) queue_draw();
    else queue_resize();
}

void ImagePicture::setDisplaySize(int width, int height)
{
    if (width == width_ && height == height_) return;
    width_ = width;
    height_ = height;
    queue_resize();
}

void ImagePicture::clearDisplaySize()
{
    setDisplaySize(-1, -1);
}

Gtk::SizeRequestMode ImagePicture::get_request_mode_vfunc() const
{
    return Gtk::SizeRequestMode::CONSTANT_SIZE;
}

void ImagePicture::measure_vfunc(Gtk::Orientation orientation, int, int& minimum, int& natural, int& minimumBaseline,
                                 int& naturalBaseline) const
{
    const bool horizontal = orientation == Gtk::Orientation::HORIZONTAL;
    minimumBaseline = naturalBaseline = -1;
    if (width_ > 0 && height_ > 0) {
        minimum = natural = horizontal ? width_ : height_;
        return;
    }
    // Fitted: any size will do, so the view never grows the window.
    minimum = 0;
    natural = texture_ ? (horizontal ? gdk_texture_get_width(texture_) : gdk_texture_get_height(texture_)) : 0;
}

void ImagePicture::snapshot_vfunc(const Glib::RefPtr<Gtk::Snapshot>& snapshot)
{
    const double width = get_width(), height = get_height();
    if (!texture_ || width <= 0 || height <= 0) return;
    const double textureWidth = gdk_texture_get_width(texture_), textureHeight = gdk_texture_get_height(texture_);
    graphene_rect_t bounds;
    if (width_ > 0 && height_ > 0) graphene_rect_init(&bounds, 0, 0, static_cast<float>(width), static_cast<float>(height));
    else {
        const double scale = std::min(width / textureWidth, height / textureHeight);
        const double shownWidth = textureWidth * scale, shownHeight = textureHeight * scale;
        graphene_rect_init(&bounds, static_cast<float>((width - shownWidth) / 2), static_cast<float>((height - shownHeight) / 2),
                           static_cast<float>(shownWidth), static_cast<float>(shownHeight));
    }
    // Mipmaps keep a reduced image from aliasing, as GtkPicture's texture drawing does.
    double scale = 1;
    if (const auto* native = get_native())
        if (const auto surface = native->get_surface()) scale = gdk_surface_get_scale(const_cast<GdkSurface*>(surface->gobj()));
    const bool reduced = bounds.size.width * scale < textureWidth;
    gtk_snapshot_append_scaled_texture(snapshot->gobj(), texture_, reduced ? GSK_SCALING_FILTER_TRILINEAR : GSK_SCALING_FILTER_LINEAR,
                                       &bounds);
}
} // namespace xvista
