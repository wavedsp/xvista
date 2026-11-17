#pragma once
#include <gtkmm.h>

namespace xvista {
/*
 * The image view. Gtk::Picture cannot be used: its natural size is the texture's pixel size, so with only a size
 * request a parent may allocate a box of another shape (a 1:1 image on a 150 % display), which ContentFit::FILL then
 * stretches, and GtkPicture is a final type whose measuring cannot be overridden.
 *
 * With a display size the widget measures exactly that size and fills it with the texture; without one it scales the
 * texture to fit inside its allocation, keeping the aspect ratio, and centres it.
 */
class ImagePicture : public Gtk::Widget {
public:
    ImagePicture();
    ~ImagePicture() override;
    void setTexture(GdkTexture* texture);
    void setDisplaySize(int width, int height);
    void clearDisplaySize();

protected:
    Gtk::SizeRequestMode get_request_mode_vfunc() const override;
    void measure_vfunc(Gtk::Orientation orientation, int forSize, int& minimum, int& natural, int& minimumBaseline,
                       int& naturalBaseline) const override;
    void snapshot_vfunc(const Glib::RefPtr<Gtk::Snapshot>& snapshot) override;

private:
    GdkTexture* texture_ = nullptr;
    int width_ = -1, height_ = -1;
};
} // namespace xvista
