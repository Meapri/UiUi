#include "GalleryView.h"
#include "LensStage.h"
#include "Scene/GradientLayer.h"
#include "Scene/ImageContent.h"
#include "UiUi/Images/Image.h"
#include "UiUi/Text/StringLayout/StringLayout.h"
#include "UiUi/Views/Button/Button.h"
#include "UiUi/Views/ImageView/ImageView.h"
#include "UiUi/Views/Label/Label.h"
#include "UiUi/Views/PageControl/PageControl.h"
#include "UiUi/Views/SegmentedControl/SegmentedControl.h"
#include "UiUi/Views/Slider/Slider.h"
#include "UiUi/Views/Stepper/Stepper.h"
#include "UiUi/Views/Switch/Switch.h"
#include "UiUi/Views/TabBar/TabBar.h"
#include "UiUi/Views/VisualEffectView/VisualEffectView.h"
#include <algorithm>
#include <array>
#include <cmath>

using namespace uiui;

namespace {
constexpr double kLeft = 32;
constexpr double kRight = 512;
constexpr double kColumn = 456;

std::shared_ptr<const Image>
symbol(const char *name, double size, ImageSymbolWeight weight = ImageSymbolWeight::Medium) {
    return Image::systemNamed(name, ImageSymbolConfiguration::withPointSize(size, weight));
}

std::shared_ptr<Label> label(const std::string &text, double size, FontWeight weight, Color color) {
    auto result = std::make_shared<Label>();
    result->setText(text);
    result->setFont(Font::systemFont(size, weight));
    result->setTextColor(std::move(color));
    return result;
}

// ---- Wallpaper ----

// Soft light on a fine grid, so the glass has something to bend.
class Wallpaper final : public View {
    public:
    static std::shared_ptr<Wallpaper> create() {
        auto view = std::make_shared<Wallpaper>();
        view->setUserInteractionEnabled(false);
        view->base_->setStartPoint({0, 0.1});
        view->base_->setEndPoint({1, 0.9});
        view->glow_->setType(ipr::GradientType::Radial);
        view->glow_->setStartPoint({0.5, 0.5});
        view->glow_->setEndPoint({1, 1});
        view->layer()->addSublayer(view->base_);
        view->layer()->addSublayer(view->glow_);
        view->updateColors();
        return view;
    }

    protected:
    void layoutSubviews() override {
        constexpr double pitch = 56;
        const auto size = bounds().size;
        base_->setFrame(bounds());
        glow_->setFrame({size.width * 0.35, -size.height * 0.45, size.width * 0.8, size.height * 1.1});
        const auto columns = static_cast<size_t>(std::ceil(size.width / pitch));
        const auto rows = static_cast<size_t>(std::ceil(size.height / pitch));
        while (lines_.size() < columns + rows) {
            lines_.push_back(std::make_shared<View>());
            lines_.back()->setBackgroundColor(Color::dynamic([](const TraitCollection &traits) {
                return traits.userInterfaceStyle == UserInterfaceStyle::Dark ? Color(0.72f, 0.82f, 1, 0.09f)
                                                                             : Color(0.30f, 0.38f, 0.48f, 0.15f);
            }));
            addSubview(lines_.back());
        }
        for (size_t index = 0; index < lines_.size(); ++index) {
            auto &line = *lines_[index];
            line.setHidden(index >= columns + rows);
            if (index < columns) {
                line.setFrame({20 + double(index) * pitch, 0, 1, size.height});
            } else {
                line.setFrame({0, 24 + double(index - columns) * pitch, size.width, 1});
            }
        }
    }

    void traitCollectionDidChange(const TraitCollection &previous) override {
        View::traitCollectionDidChange(previous);
        updateColors();
    }

    private:
    void updateColors() {
        if (traitCollection().userInterfaceStyle == UserInterfaceStyle::Dark) {
            base_->setColors({{0.055f, 0.065f, 0.095f, 1}, {0.085f, 0.125f, 0.19f, 1}, {0.04f, 0.05f, 0.075f, 1}});
            glow_->setColors({{0.25f, 0.45f, 0.75f, 0.34f}, {0.25f, 0.45f, 0.75f, 0}});
        } else {
            base_->setColors({{0.90f, 0.91f, 0.94f, 1}, {0.83f, 0.88f, 0.92f, 1}, {0.72f, 0.78f, 0.83f, 1}});
            glow_->setColors({{0.76f, 0.89f, 0.97f, 0.75f}, {0.76f, 0.89f, 0.97f, 0}});
        }
    }

    std::shared_ptr<ipr::GradientLayer> base_ = std::make_shared<ipr::GradientLayer>();
    std::shared_ptr<ipr::GradientLayer> glow_ = std::make_shared<ipr::GradientLayer>();
    std::vector<std::shared_ptr<View>> lines_;
};

// ---- Tab items ----

// A tab bar takes an item as one drawing: the symbol over its title.
class TabItemSource final : public ipr::ImageSource {
    public:
    static constexpr double scale = 3;
    static constexpr ipr::Size size{94, 54};

    TabItemSource(const char *symbolName, const std::string &title, bool selected) {
        icon_ = Image::systemNamed(
                    symbolName,
                    ImageSymbolConfiguration::withPointSize(18, ImageSymbolWeight::Medium, ImageSymbolScale::Large)
        );
        icon_ = icon_ ? icon_->withTintColor(Color::white()) : nullptr;
        TextAttributes attributes;
        attributes.font = Font::systemFont(10, selected ? FontWeight::Semibold : FontWeight::Medium);
        attributes.foregroundColor = Color::white();
        const auto layout = StringLayout::create(AttributedString(title, attributes), {});
        if (layout) {
            const auto text = layout->size();
            title_ = layout->image({std::ceil(text.width), std::ceil(text.height)}, scale);
        }
    }

    ipr::Size pixelSize() const override {
        return {size.width * scale, size.height * scale};
    }

    bool rasterizesOnOwningThread() const override {
        return true;
    }

    bool rasterize(
        size_t width, size_t height, ipr::Size contentSize, std::vector<uint8_t> &pixels
    ) const override {
        if (contentSize != pixelSize() || width < size_t(contentSize.width) || height < size_t(contentSize.height)) {
            return false;
        }
        pixels.assign(width * height * 4, 0);
        return draw(icon_, 20, width, height, pixels) && draw(title_, 41, width, height, pixels);
    }

    private:
    // Centered across the item, around `middle`.
    static bool draw(
        const std::shared_ptr<const Image> &image,
        double middle,
        size_t width,
        size_t height,
        std::vector<uint8_t> &pixels
    ) {
        if (!image) {
            return true;
        }
        const auto drawn = image->pixelSize();
        std::vector<uint8_t> source;
        if (!image->source()->rasterize(size_t(drawn.width), size_t(drawn.height), drawn, source)) {
            return false;
        }
        const auto left = std::lround((size.width * scale - drawn.width) / 2);
        const auto top = std::lround(middle * scale - drawn.height / 2);
        for (long y = 0; y < long(drawn.height); ++y) {
            for (long x = 0; x < long(drawn.width); ++x) {
                const long column = left + x;
                const long row = top + y;
                if (column >= 0 && row >= 0 && column < long(width) && row < long(height)) {
                    // The icon and the title do not overlap.
                    const auto *from = &source[size_t(y * long(drawn.width) + x) * 4];
                    std::copy_n(from, 4, &pixels[(size_t(row) * width + size_t(column)) * 4]);
                }
            }
        }
        return true;
    }

    std::shared_ptr<const Image> icon_;
    std::shared_ptr<const Image> title_;
};

TabBarItem tabItem(const char *symbolName, const char *title) {
    const auto content = [&](bool selected) {
        auto result = std::make_shared<ipr::ImageContent>(
            std::make_shared<TabItemSource>(symbolName, title, selected)
        );
        result->setScale(TabItemSource::scale);
        return result;
    };
    return {symbolName, title, content(false), true, content(true)};
}

// ---- Glass ----

std::shared_ptr<VisualEffectView>
glass(GlassEffectStyle style, double radius, std::optional<Color> tint = std::nullopt, bool interactive = true) {
    // GlassEffect keeps its tint color but the glass is not drawn with it, so the content view is filled.
    auto effect = GlassEffect::effectWithStyle(style);
    effect->setInteractive(interactive);
    effect->setTintColor(tint);
    auto view = std::make_shared<VisualEffectView>(effect);
    view->setContinuousCornerRadius(radius);
    if (tint) {
        view->contentView()->setBackgroundColor(tint->withAlphaComponent(0.85));
        view->contentView()->layer()->setCornerRadius(radius);
        view->contentView()->layer()->setCornerCurve(ipr::CornerCurve::Continuous);
    }
    return view;
}

std::shared_ptr<Button> iconButton(const char *name, double size) {
    auto button = std::make_shared<Button>(ButtonType::System);
    button->setImage(symbol(name, size));
    button->setTintColor(Color::label());
    return button;
}

// One glass capsule with a button per symbol, as in a navigation bar.
std::shared_ptr<VisualEffectView> iconCapsule(std::initializer_list<const char *> names, double height) {
    auto capsule = glass(GlassEffectStyle::Regular, height / 2);
    const double width = names.size() == 1 ? height : 54;
    double x = names.size() == 1 ? 0 : 6;
    for (const auto *name : names) {
        auto button = iconButton(name, 20);
        button->setFrame({x, 0, width, height});
        capsule->contentView()->addSubview(button);
        x += width;
    }
    return capsule;
}
} // namespace

std::shared_ptr<GalleryView> GalleryView::create(bool dark, std::function<void(bool)> setsDark) {
    auto view = std::make_shared<GalleryView>();
    view->wallpaper_ = Wallpaper::create();
    view->content_ = std::make_shared<View>();
    view->addSubview(view->wallpaper_);
    view->addSubview(view->content_);
    view->buildHeader(dark, std::move(setsDark));
    view->buildGlass();
    view->buildBars();
    view->buildControls();
    view->buildText();
    view->buildSymbols();
    return view;
}

void GalleryView::layoutSubviews() {
    const auto size = bounds().size;
    wallpaper_->setFrame(bounds());
    content_->setFrame(
        {std::max(0.0, std::round((size.width - preferredSize.width) / 2)),
         std::max(0.0, std::round((size.height - preferredSize.height) / 2)),
         preferredSize.width,
         preferredSize.height}
    );
}

template <typename V> std::shared_ptr<V> GalleryView::add(std::shared_ptr<V> view, ipr::Rect frame) {
    view->setFrame(frame);
    content_->addSubview(view);
    return view;
}

void GalleryView::addCaption(const char *text, double x, double y) {
    add(label(text, 12, FontWeight::Semibold, Color::secondaryLabel()), {x + 4, y, kColumn - 8, 16})
        ->setUserInteractionEnabled(false);
}

void GalleryView::buildHeader(bool dark, std::function<void(bool)> setsDark) {
    add(label("UiUi", 30, FontWeight::Bold, Color::label()), {kLeft + 4, 20, 90, 38});
    add(label("리눅스 네이티브 갤러리 · Wayland · Vulkan", 14, FontWeight::Medium, Color::secondaryLabel()),
        {kLeft + 92, 32, 400, 20});
    auto control = std::make_shared<SegmentedControl>();
    const auto image = [](const char *name) { return symbol(name, 15, ImageSymbolWeight::Semibold); };
    control->setSegments({{"", image("sun.max.fill")}, {"", image("moon.fill")}});
    control->setSelectedSegmentIndex(dark ? 1 : 0);
    control->addAction(
        [setsDark = std::move(setsDark)](const std::shared_ptr<Control> &sender) {
            setsDark(std::static_pointer_cast<SegmentedControl>(sender)->selectedSegmentIndex() == 1u);
        },
        ControlEvent::ValueChanged
    );
    add(control, {1000 - kLeft - 128, 24, 128, 32});
}

void GalleryView::buildGlass() {
    addCaption("LiquidLensView — 렌즈를 끌어 보세요", kLeft, 76);
    add(LensStage::create(), {kLeft, 96, kColumn, 200});

    addCaption("Button · GlassEffect — Regular, Clear, Prominent", kRight, 76);

    struct Style {
        const char *title;
        const char *symbol;
        GlassEffectStyle style;
        std::optional<Color> tint;
    };

    const std::array styles{
        Style{"Regular", "sparkles", GlassEffectStyle::Regular, std::nullopt},
        Style{"Clear", "drop", GlassEffectStyle::Clear, std::nullopt},
        Style{"Prominent", "checkmark", GlassEffectStyle::Regular, Color::systemBlue()},
    };
    for (size_t index = 0; index < styles.size(); ++index) {
        const auto &style = styles[index];
        auto platter = add(glass(style.style, 26, style.tint), {kRight + double(index) * 156, 104, 144, 52});
        auto button = std::make_shared<Button>(ButtonType::System);
        const auto color = style.tint ? Color::white() : Color::label();
        button->setTitle(style.title);
        button->setTitleFontSize(17);
        button->setTitleFontWeight(FontWeight::Semibold);
        button->setTitleColor(color);
        button->setTintColor(color);
        button->setImage(symbol(style.symbol, 16, ImageSymbolWeight::Semibold));
        button->setImageEdgeInsets({0, 0, 0, 6});
        button->setTitleEdgeInsets({0, 6, 0, 0});
        button->setFrame({0, 0, 144, 52});
        platter->contentView()->addSubview(button);
    }

    addCaption("GlassContainerEffect — +를 누르면 한 방울로 모입니다", kRight, 180);
    auto container = add(
        std::make_shared<VisualEffectView>(GlassContainerEffect::effectWithSpacing(20)), {kRight, 200, kColumn, 88}
    );
    constexpr double diameter = 60;
    const std::array names{"plus", "photo", "waveform", "square.and.arrow.up", "bookmark"};
    // Apart, they are drops of their own; closer than the container's spacing they run together.
    const auto frame = [](size_t index, bool gathered) {
        return ipr::Rect{4 + double(index) * (gathered ? 48 : 96), 14, diameter, diameter};
    };
    std::vector<std::weak_ptr<View>> drops;
    std::shared_ptr<Button> toggle;
    for (size_t index = 0; index < names.size(); ++index) {
        auto drop = glass(GlassEffectStyle::Regular, diameter / 2);
        drop->setFrame(frame(index, false));
        auto button = iconButton(names[index], 22);
        button->setFrame({0, 0, diameter, diameter});
        drop->contentView()->addSubview(button);
        container->contentView()->addSubview(drop);
        drops.push_back(drop);
        toggle = index == 0 ? button : toggle;
    }
    toggle->addAction(
        // Shared, because the control calls a copy of its handler.
        [drops, frame, gathered = std::make_shared<bool>(false)](const std::shared_ptr<Control> &) {
            *gathered = !*gathered;
            View::animateSpring(0.55, 0.25, 0, 0, {}, [&] {
                for (size_t index = 0; index < drops.size(); ++index) {
                    if (const auto drop = drops[index].lock()) {
                        drop->setFrame(frame(index, *gathered));
                    }
                }
            });
        },
        ControlEvent::TouchUpInside
    );
}

void GalleryView::buildBars() {
    addCaption("TabBar — 누르거나 밀어서 선택", kLeft, 314);
    auto bar = std::make_shared<TabBar>();
    bar->setItems(
        {tabItem("house.fill", "Home"), tabItem("magnifyingglass", "Search"), tabItem("person.crop.circle", "Profile")}
    );
    bar->setSelectedIndex(1);
    add(bar, {kLeft, 334, 274, 62});
    add(iconCapsule({"heart", "ellipsis"}, 48), {kLeft + 290, 341, 120, 48});

    addCaption("SegmentedControl · PageControl", kRight, 314);
    auto segments = std::make_shared<SegmentedControl>();
    segments->setSegments({{"일", nullptr}, {"주", nullptr}, {"월", nullptr}, {"년", nullptr}});
    segments->setSelectedSegmentIndex(1);
    add(segments, {kRight, 349, 288, 32});
    auto pages = std::make_shared<PageControl>();
    pages->setNumberOfPages(6);
    pages->setCurrentPage(2);
    pages->setBackgroundStyle(PageControlBackgroundStyle::Prominent);
    const auto fitted = pages->sizeThatFits({kColumn, 32});
    add(pages, {kRight + kColumn - fitted.width, 365 - fitted.height / 2, fitted.width, fitted.height});
}

void GalleryView::buildControls() {
    addCaption("Switch · Stepper", kLeft, 420);
    for (int index = 0; index < 3; ++index) {
        auto toggle = std::make_shared<Switch>();
        toggle->setOn(index != 1);
        if (index == 2) {
            toggle->setOnTintColor(Color::systemOrange());
        }
        add(toggle, {kLeft + 4 + index * 96, 446, 63, 28});
    }
    auto stepper = std::make_shared<Stepper>();
    const auto fitted = stepper->sizeThatFits({kColumn, 60});
    add(stepper, {kLeft + 4 + 3 * 96, 460 - fitted.height / 2, fitted.width, fitted.height});

    addCaption("Slider", kRight, 420);
    auto percent = add(label("50%", 12, FontWeight::Semibold, Color::secondaryLabel()), {kRight + kColumn - 64, 420, 60, 16});
    percent->setTextAlignment(TextAlignment::Right);
    auto slider = std::make_shared<Slider>();
    slider->setMinimumValueImage(symbol("sun.min", 20));
    slider->setMaximumValueImage(symbol("sun.max.fill", 20));
    slider->setValue(0.5f);
    slider->addAction(
        [percent](const std::shared_ptr<Control> &sender) {
            const auto value = std::static_pointer_cast<Slider>(sender)->value();
            percent->setText(std::to_string(std::lround(value * 100)) + "%");
        },
        ControlEvent::ValueChanged
    );
    add(slider, {kRight + 4, 440, kColumn - 8, 40});
}

void GalleryView::buildText() {
    addCaption("LinuxTextField — 오른쪽 Alt로 한/영 전환", kLeft, 508);
    constexpr double height = 52;
    auto platter = add(glass(GlassEffectStyle::Regular, height / 2, std::nullopt, false), {kLeft, 528, kColumn, height});
    field_ = std::make_shared<LinuxTextField>();
    field_->setPlaceholder("여기에 한글 입력 테스트...");
    field_->setLeadingImage(symbol("keyboard", 18));
    field_->setContentInsets({0, 20, 0, 20});
    field_->setFrame({0, 0, kColumn, height});
    platter->contentView()->addSubview(field_);

    const std::string hint = "Enter로 확정, Esc로 지우기";
    auto echo = add(label(hint, 14, FontWeight::Medium, Color::secondaryLabel()), {kLeft + 20, 594, kColumn - 40, 20});
    echo->setLineBreakMode(LineBreakMode::TruncatingHead);
    field_->setOnChange([echo, hint](LinuxTextField &field) {
        const auto text = field.displayText();
        echo->setText(text.empty() ? hint : "입력 중: " + text);
    });
    field_->setOnSubmit([echo](LinuxTextField &field) { echo->setText("확정: " + field.text()); });
    field_->setOnCancel([echo, hint](LinuxTextField &field) {
        field.setText({});
        echo->setText(hint);
    });

    add(iconCapsule({"square.and.arrow.up", "plus"}, 48), {kLeft, 632, 120, 48});
    add(iconCapsule({"photo", "waveform"}, 48), {kLeft + 136, 632, 120, 48});
    add(iconCapsule({"bookmark"}, 48), {kLeft + 272, 632, 48, 48});
}

void GalleryView::buildSymbols() {
    addCaption("Image::systemNamed", kRight, 508);
    const std::array names{
        "wifi", "bluetooth", "speaker.wave.2.fill", "sun.max.fill", "moon.fill", "battery.75", "bell.fill",
        "camera.fill", "mic.fill", "lock.fill", "folder.fill", "doc.text", "trash", "gearshape.fill",
        "calendar", "message.fill", "envelope.fill", "music.note", "play.fill", "globe", "terminal",
        "keyboard", "cpu", "macwindow", "paperplane.fill", "cloud.fill", "bolt.fill", "leaf.fill"
    };
    constexpr size_t columns = 7;
    constexpr double step = kColumn / columns;
    for (size_t index = 0; index < names.size(); ++index) {
        auto icon = std::make_shared<ImageView>(symbol(names[index], 22));
        icon->setTintColor(Color::label());
        icon->setUserInteractionEnabled(false);
        const auto size = icon->sizeThatFits({});
        const double x = kRight + step * (double(index % columns) + 0.5);
        const double y = 550 + 42 * double(index / columns);
        add(icon, {std::round(x - size.width / 2), std::round(y - size.height / 2), size.width, size.height});
    }
}
