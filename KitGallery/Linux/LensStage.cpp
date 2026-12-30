#include "LensStage.h"
#include "UiUi/Images/Image.h"
#include "UiUi/Views/ImageView/ImageView.h"
#include "UiUi/Views/Label/Label.h"
#include "UiUi/Views/LiquidLens/LiquidLensView.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

using namespace uiui;

namespace {
constexpr ipr::Size kLens{136, 96};
constexpr ipr::Size kStage{456, 200};
} // namespace

// A lens that is lifted for as long as it is on screen. A LiquidLensView asks for frames all the time
// it is lifted, because controls only lift one under a finger; this one stops once it is still.
class LensStage::Lens final : public LiquidLensView {
    public:
    Lens() : LiquidLensView(LiquidLensStyle::Large) {}

    void moveTo(ipr::Point center) {
        if (window()) {
            flexInteraction()->activateIfPermitted();
        }
        setLensGeometry(center, kLens, kLens);
        moved_ = true;
        setNeedsAnimationUpdate();
    }

    protected:
    void didMoveToWindow() override {
        // Lowers the lens: it belongs to a new window now.
        LiquidLensView::didMoveToWindow();
        if (window()) {
            setLifted(true, false);
            moved_ = true;
        }
    }

    bool advanceAnimations(double timestamp) override {
        const bool pending = LiquidLensView::advanceAnimations(timestamp);
        if (std::exchange(moved_, false)) {
            stillSince_ = timestamp;
        }
        const auto flex = flexOutput();
        const auto near = [](double value, double target) { return std::abs(value - target) < 0.001; };
        const bool settled = timestamp - stillSince_ > 0.25 && near(liftProgress(), 1) &&
                             near(expansionProgress(), 1) && near(flex.scale.x, 1) && near(flex.scale.y, 1) &&
                             near(flex.translation.x, 0) && near(flex.translation.y, 0);
        if (settled) {
            // An active flex samples the lens's movement on every frame.
            flexInteraction()->deactivate();
        }
        return pending && !settled;
    }

    private:
    bool moved_ = false;
    double stillSince_ = 0;
};

std::shared_ptr<LensStage> LensStage::create() {
    auto stage = std::make_shared<LensStage>();
    stage->content_ = std::make_shared<View>();
    stage->content_->setUserInteractionEnabled(false);
    stage->addSubview(stage->content_);

    struct Icon {
        const char *name;
        Color color;
    };

    const std::array icons{
        Icon{"house.fill", Color::label()},
        Icon{"heart.fill", Color::systemPink()},
        Icon{"magnifyingglass", Color::systemBlue()},
        Icon{"star.fill", Color::systemOrange()},
        Icon{"person.crop.circle", Color::label()},
    };
    const auto configuration =
        ImageSymbolConfiguration::withPointSize(38, ImageSymbolWeight::Medium, ImageSymbolScale::Medium);
    const double step = kStage.width / double(icons.size());
    for (size_t index = 0; index < icons.size(); ++index) {
        auto icon = std::make_shared<ImageView>(Image::systemNamed(icons[index].name, configuration));
        icon->setTintColor(icons[index].color);
        const auto size = icon->sizeThatFits({});
        const double middle = step * (double(index) + 0.5);
        icon->setFrame({middle - size.width / 2, 74 - size.height / 2, size.width, size.height});
        stage->content_->addSubview(icon);
    }
    auto title = std::make_shared<Label>();
    title->setText("Liquid Glass · 리퀴드 글래스");
    title->setFont(Font::systemFont(26, FontWeight::Bold));
    title->setTextAlignment(TextAlignment::Center);
    title->setFrame({0, 124, kStage.width, 36});
    stage->content_->addSubview(title);

    stage->lens_ = std::make_shared<Lens>();
    stage->lens_->setLiftedContainerView(stage);
    stage->addSubview(stage->lens_);
    return stage;
}

void LensStage::layoutSubviews() {
    content_->setFrame(bounds());
    lens_->setFrame(bounds());
    moveLens(center_);
}

void LensStage::moveLens(ipr::Point center) {
    const auto size = bounds().size;
    // A little over the edges, where the rim bends the grid.
    center_.x = std::clamp(center.x, kLens.width / 2 - 24, size.width - kLens.width / 2 + 24);
    center_.y = std::clamp(center.y, kLens.height / 2 - 12, size.height - kLens.height / 2 + 12);
    lens_->moveTo(center_);
}

void LensStage::touchesBegan(const Touches &touches, const Event &) {
    const auto location = touches.front()->locationInView(shared_from_this());
    if (!location) {
        return;
    }
    grip_ = {location->x - center_.x, location->y - center_.y};
    if (std::abs(grip_.x) > kLens.width / 2 || std::abs(grip_.y) > kLens.height / 2) {
        grip_ = {};
        moveLens(*location);
    }
}

void LensStage::touchesMoved(const Touches &touches, const Event &) {
    if (const auto location = touches.front()->locationInView(shared_from_this())) {
        moveLens({location->x - grip_.x, location->y - grip_.y});
    }
}
