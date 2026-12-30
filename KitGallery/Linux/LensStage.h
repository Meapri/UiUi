#pragma once

#include "UiUi/Views/View/View.h"
#include <memory>

// Icons and text under a lens that is always lifted: drag it, or press anywhere to bring it there.
class LensStage final : public uiui::View {
    public:
    static std::shared_ptr<LensStage> create();

    void touchesBegan(const uiui::Touches &touches, const uiui::Event &event) override;
    void touchesMoved(const uiui::Touches &touches, const uiui::Event &event) override;

    protected:
    void layoutSubviews() override;

    private:
    class Lens;

    void moveLens(ipr::Point center);

    std::shared_ptr<uiui::View> content_;
    std::shared_ptr<Lens> lens_;
    // The lens's center, and where in the lens the pointer holds it.
    ipr::Point center_{228, 100};
    ipr::Point grip_;
};
