#pragma once

#include "UiUi/Views/View/View.h"
#include "UiUiLinux/LinuxTextField.h"
#include <functional>
#include <memory>

// The whole gallery, for a window of 1000 x 720 points; a larger one centers it on the wallpaper.
class GalleryView final : public uiui::View {
    public:
    static constexpr ipr::Size preferredSize{1000, 720};

    // `setsDark` changes the appearance of the window.
    static std::shared_ptr<GalleryView> create(bool dark, std::function<void(bool)> setsDark);

    const std::shared_ptr<uiui::LinuxTextField> &textField() const {
        return field_;
    }

    protected:
    void layoutSubviews() override;

    private:
    void buildHeader(bool dark, std::function<void(bool)> setsDark);
    void buildGlass();
    void buildBars();
    void buildControls();
    void buildText();
    void buildSymbols();

    void addCaption(const char *text, double x, double y);
    template <typename V> std::shared_ptr<V> add(std::shared_ptr<V> view, ipr::Rect frame);

    std::shared_ptr<uiui::View> wallpaper_;
    std::shared_ptr<uiui::View> content_;
    std::shared_ptr<uiui::LinuxTextField> field_;
};
